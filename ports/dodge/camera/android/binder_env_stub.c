/*
 * Preloadable Android 15 environment shim for OnePlus 13 (dodge) camera chroot.
 *
 * Provides three lightweight services inside dodge-camd's isolated mount/binderfs
 * namespace without running Android init or modifying any partition:
 *   1. Read-only system property lookup loaded once from /system/build.prop,
 *      /vendor/build.prop, and /odm/build.prop (plus servicemanager.ready=true)
 *      covering __system_property_get, __system_property_find,
 *      __system_property_read_callback, property_get, property_get_bool,
 *      property_get_int32, and property_get_int64. This gives Qualcomm's
 *      SnapAlloc / QtiMapper5 (vendor.gralloc.enable_snapalloc=1) and CamX
 *      (ro.board.platform=sun, oplus/vendor camera props) their stock values.
 *   2. Non-blocking android::base::WaitForProperty (returns true immediately).
 *   3. Permissive selinux_check_access / is_selinux_enabled for our isolated
 *      private /system/bin/servicemanager whose binderfs is unreachable outside
 *      dodge-camd's mount namespace.
 */
#include <stddef.h>
#include <stdint.h>

typedef int64_t ssize_t;
typedef int64_t off_t;

extern int open(const char *path, int flags, ...);
extern ssize_t read(int fd, void *buf, size_t count);
extern int close(int fd);
extern unsigned int sleep(unsigned int seconds);
extern char *getenv(const char *name);
extern void *dlopen(const char *path, int flag);
extern void *dlsym(void *handle, const char *sym);
extern void *malloc(size_t sz);
extern void *memcpy(void *dst, const void *src, size_t n);
extern int strcmp(const char *a, const char *b);
extern size_t strlen(const char *s);
extern long long strtoll(const char *nptr, char **endptr, int base);

#define MAX_PROPS 2048

struct prop_kv {
    const char *key;
    const char *val;
    uint32_t    serial;
};

static struct prop_kv g_props[MAX_PROPS];
static int g_nprops = 0;
static int g_loaded = 0;

static void add_prop(const char *key, const char *val)
{
    if (!key || !*key || !val) return;
    for (int i = 0; i < g_nprops; i++) {
        if (strcmp(g_props[i].key, key) == 0) {
            g_props[i].val = val;
            return;
        }
    }
    if (g_nprops < MAX_PROPS) {
        g_props[g_nprops].key = key;
        g_props[g_nprops].val = val;
        g_props[g_nprops].serial = (uint32_t)(g_nprops + 1);
        g_nprops++;
    }
}

static void load_prop_file(const char *path)
{
    int fd = open(path, 0 /* O_RDONLY */);
    if (fd < 0) return;
    size_t cap = 262144;
    char *buf = (char *)malloc(cap);
    if (!buf) { close(fd); return; }
    size_t len = 0;
    while (len + 1 < cap) {
        ssize_t n = read(fd, buf + len, cap - 1 - len);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';

    char *p = buf;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        while (*p == '\n' || *p == '\r') *p++ = '\0';
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '\0' || *line == '#') continue;
        char *eq = line;
        while (*eq && *eq != '=') eq++;
        if (*eq != '=') continue;
        *eq = '\0';
        add_prop(line, eq + 1);
    }
}

static void ensure_loaded(void)
{
    if (g_loaded) return;
    g_loaded = 1;
    load_prop_file("/system/build.prop");
    load_prop_file("/vendor/build.prop");
    load_prop_file("/odm/build.prop");
    add_prop("servicemanager.ready", "true");
    add_prop("sys.boot_completed", "1");
    add_prop("ro.property_service.version", "2");
}

static const struct prop_kv *find_prop(const char *name)
{
    ensure_loaded();
    if (!name) return NULL;
    for (int i = 0; i < g_nprops; i++) {
        if (strcmp(g_props[i].key, name) == 0) {
            return &g_props[i];
        }
    }
    return NULL;
}

__attribute__((constructor))
static void dodge_binder_env_init(void)
{
    ensure_loaded();
    if (getenv("DODGE_STDERR_LOG")) {
        void *lib = dlopen("liblog.so", 2);
        if (lib) {
            void (*set_logger)(void *) = (void (*)(void *))dlsym(lib, "__android_log_set_logger");
            void *to_stderr = dlsym(lib, "__android_log_stderr_logger");
            if (set_logger && to_stderr) set_logger(to_stderr);
        }
    }
}

__attribute__((visibility("default")))
int __system_property_get(const char *name, char *value)
{
    if (!value) return 0;
    const struct prop_kv *kv = find_prop(name);
    if (!kv) {
        value[0] = '\0';
        return 0;
    }
    size_t len = strlen(kv->val);
    if (len > 91) len = 91;
    memcpy(value, kv->val, len);
    value[len] = '\0';
    return (int)len;
}

__attribute__((visibility("default")))
const void *__system_property_find(const char *name)
{
    return (const void *)find_prop(name);
}

__attribute__((visibility("default")))
void __system_property_read_callback(
    const void *pi,
    void (*callback)(void *cookie, const char *name, const char *value, uint32_t serial),
    void *cookie)
{
    const struct prop_kv *kv = (const struct prop_kv *)pi;
    if (kv && callback) {
        callback(cookie, kv->key, kv->val, kv->serial);
    }
}

__attribute__((visibility("default")))
int property_get(const char *key, char *value, const char *default_value)
{
    int len = __system_property_get(key, value);
    if (len > 0) return len;
    if (default_value) {
        size_t dl = strlen(default_value);
        if (dl > 91) dl = 91;
        memcpy(value, default_value, dl);
        value[dl] = '\0';
        return (int)dl;
    }
    value[0] = '\0';
    return 0;
}

__attribute__((visibility("default")))
int8_t property_get_bool(const char *key, int8_t default_value)
{
    const struct prop_kv *kv = find_prop(key);
    if (!kv || !kv->val[0]) return default_value;
    const char *v = kv->val;
    if (strcmp(v, "1") == 0 || strcmp(v, "y") == 0 || strcmp(v, "yes") == 0 ||
        strcmp(v, "on") == 0 || strcmp(v, "true") == 0) {
        return 1;
    }
    if (strcmp(v, "0") == 0 || strcmp(v, "n") == 0 || strcmp(v, "no") == 0 ||
        strcmp(v, "off") == 0 || strcmp(v, "false") == 0) {
        return 0;
    }
    return default_value;
}

__attribute__((visibility("default")))
int64_t property_get_int64(const char *key, int64_t default_value)
{
    const struct prop_kv *kv = find_prop(key);
    if (!kv || !kv->val[0]) return default_value;
    char *end = NULL;
    long long v = strtoll(kv->val, &end, 0);
    if (end == kv->val || *end != '\0') return default_value;
    return (int64_t)v;
}

__attribute__((visibility("default")))
int32_t property_get_int32(const char *key, int32_t default_value)
{
    return (int32_t)property_get_int64(key, (int64_t)default_value);
}

__attribute__((visibility("default")))
int _ZN7android4base15WaitForPropertyERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_NS1_6chrono8durationIxNS1_5ratioILl1ELl1000EEEEE(
    const void *key, const void *expected, int64_t timeout_ms)
{
    (void)key; (void)expected; (void)timeout_ms;
    return 1;
}

__attribute__((visibility("default")))
int selinux_check_access(const char *scon, const char *tcon,
                         const char *tclass, const char *perm, void *aux)
{
    (void)scon; (void)tcon; (void)tclass; (void)perm; (void)aux;
    return 0;
}

__attribute__((visibility("default")))
int is_selinux_enabled(void)
{
    return 0;
}

__attribute__((visibility("default")))
int _ZN7android8internal9Stability24requiresVintfDeclarationERKNS_2spINS_7IBinderEEE(const void *b)
{
    (void)b;
    return 0;
}

__attribute__((visibility("default")))
int _ZNK7android5vintf11HalManifest15hasAidlInstanceERKNSt3__112basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEESA_SA_(
    const void *self, const void *pkg, const void *iface, const void *inst)
{
    (void)self; (void)pkg; (void)iface; (void)inst;
    return 1;
}

/* OPLUS oemlayer's PopulateShakingData background thread calls OLooper::pollOnce
 * on a NULL OLooper when Android's sensorservice is absent. Keep it safely idle. */
__attribute__((visibility("default")))
int _ZN8OemLayer7OLooper8pollOnceEiPiS1_PPv(void *self, int timeout, int *outFd, int *outEvents, void **outData)
{
    (void)self; (void)timeout; (void)outFd; (void)outEvents; (void)outData;
    for (;;) sleep(3600);
    return -4;
}
