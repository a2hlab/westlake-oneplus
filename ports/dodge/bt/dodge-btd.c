/*
 * dodge-btd: OnePlus 13 (CPH2653 / SM8750) WCN7851 (FastConnect 7900 / Peach)
 * Bluetooth HCI bridge daemon.
 *
 * Runs inside the read-only Android chroot (/vendor/android/system) and loads
 * Qualcomm's stock android.hardware.bluetooth@1.0-impl-qti.so in-process
 * without Binder/HIDL daemons. Handles WCN7851 /dev/btpower sequencing,
 * Peri/TME-L/BT firmware + NVM download over /dev/ttyHS0, and Qualcomm IBS
 * sleep management transparently.
 *
 * Exposes /dev/dodge_bt.sock (Unix SOCK_STREAM, mode 0666). Each client
 * session (BT ON -> BT OFF) forks an isolated worker child so the Bluetooth
 * controller powers off cleanly on disconnect and static HAL state is always
 * pristine on the next toggle.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "dodge_bt_proto.h"

/* -------------------------------------------------------------------------
 * Minimal Linux/Bionic AArch64 ABI declarations (built without Android NDK)
 * ------------------------------------------------------------------------- */
typedef int64_t  ssize_t;
typedef int32_t  pid_t;
typedef uint32_t socklen_t;
typedef uint32_t mode_t;
typedef struct { char opaque[64]; } bionic_mutex_t;

struct sockaddr_un {
    uint16_t sun_family;
    char     sun_path[108];
};

#define AF_UNIX      1
#define SOCK_STREAM  1
#define MSG_NOSIGNAL 0x4000
#define SIGINT       2
#define SIGKILL      9
#define SIGPIPE      13
#define SIGTERM      15
#define SIG_IGN      ((void (*)(int))1)
#define O_RDONLY     0
#define O_WRONLY     1
#define EINTR        4
#define RTLD_NOW     2
#define WNOHANG      1

extern void __libc_init(void *raw_args, void (*onexit)(void),
                        int (*slingshot)(int, char **, char **),
                        const void *structors) __attribute__((noreturn));
extern void _exit(int status) __attribute__((noreturn));
extern int *__errno(void);
extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern const char *dlerror(void);
extern int open(const char *path, int flags, ...);
extern ssize_t read(int fd, void *buf, size_t n);
extern ssize_t write(int fd, const void *buf, size_t n);
extern int close(int fd);
extern int unlink(const char *path);
extern int mkdir(const char *path, mode_t mode);
extern int chmod(const char *path, mode_t mode);
extern int usleep(uint32_t usec);
extern pid_t fork(void);
extern pid_t waitpid(pid_t pid, int *status, int options);
extern int kill(pid_t pid, int sig);
extern int socket(int domain, int type, int protocol);
extern int bind(int fd, const void *addr, socklen_t len);
extern int listen(int fd, int backlog);
extern int accept(int fd, void *addr, socklen_t *len);
extern ssize_t recv(int fd, void *buf, size_t len, int flags);
extern ssize_t send(int fd, const void *buf, size_t len, int flags);
extern void (*signal(int sig, void (*handler)(int)))(int);
extern void *malloc(size_t n);
extern void free(void *p);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern int strcmp(const char *a, const char *b);
extern size_t strlen(const char *s);
extern char *strncpy(char *dst, const char *src, size_t n);
extern char *strstr(const char *haystack, const char *needle);
extern char *getenv(const char *name);
extern int snprintf(char *buf, size_t size, const char *fmt, ...);
extern int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
extern int pthread_mutex_init(bionic_mutex_t *m, const void *attr);
extern int pthread_mutex_lock(bionic_mutex_t *m);
extern int pthread_mutex_unlock(bionic_mutex_t *m);

__attribute__((used)) const void *const g_bionic_structors[4] = { 0, 0, 0, 0 };
int main(int argc, char **argv);

__asm__(
    ".text\n"
    ".globl _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "  mov x0, sp\n"
    "  mov x1, #0\n"
    "  adrp x2, main\n"
    "  add x2, x2, :lo12:main\n"
    "  adrp x3, g_bionic_structors\n"
    "  add x3, x3, :lo12:g_bionic_structors\n"
    "  bl __libc_init\n"
);

/* -------------------------------------------------------------------------
 * Logging & Android runtime shims (liblog, libcutils properties, libbinder_ndk)
 * ------------------------------------------------------------------------- */
static int g_verbose = 0;

static void dlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(buf) - 1) n = (int)(sizeof(buf) - 2);
        buf[n++] = '\n';
        (void)write(2, buf, (size_t)n);
        int kfd = open("/dev/kmsg", O_WRONLY);
        if (kfd >= 0) {
            (void)write(kfd, buf, (size_t)n);
            close(kfd);
        }
    }
}

static void vlog_bt(int prio, const char *tag, const char *msg) {
    if (!g_verbose && prio < 6) return;
    char line[640];
    int n = snprintf(line, sizeof(line), "[bt %d/%s] %s\n",
                     prio, tag ? tag : "?", msg ? msg : "");
    if (n > 0) {
        if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);
        (void)write(2, line, (size_t)n);
    }
}

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    if (!g_verbose && prio < 6) return 0;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    va_end(ap);
    vlog_bt(prio, tag, msg);
    return 0;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    if (!g_verbose && prio < 6) return 0;
    char msg[512];
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    vlog_bt(prio, tag, msg);
    return 0;
}

int __android_log_buf_print(int buf_id, int prio, const char *tag, const char *fmt, ...) {
    (void)buf_id;
    if (!g_verbose && prio < 6) return 0;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    va_end(ap);
    vlog_bt(prio, tag, msg);
    return 0;
}

int __android_log_write(int prio, const char *tag, const char *text) {
    vlog_bt(prio, tag, text);
    return 0;
}

/*
 * In-memory Android system property table.
 * Keeping persist.vendor.qcom.bluetooth.soc initially unset lets Qualcomm's
 * libsoc_helper.so (setVendorPropertiesDefault) auto-detect qcom,peach-bt from
 * /dev/btpower and set persist.vendor.qcom.bluetooth.soc = ganges.
 */
#define MAX_PROPS 64
struct kv_prop {
    char key[96];
    char val[96];
};
static struct kv_prop g_props[MAX_PROPS];
static int g_prop_cnt = 0;

static void set_prop_internal(const char *key, const char *value) {
    if (!key || !value) return;
    for (int i = 0; i < g_prop_cnt; i++) {
        if (strcmp(g_props[i].key, key) == 0) {
            strncpy(g_props[i].val, value, sizeof(g_props[i].val) - 1);
            g_props[i].val[sizeof(g_props[i].val) - 1] = '\0';
            return;
        }
    }
    if (g_prop_cnt < MAX_PROPS) {
        strncpy(g_props[g_prop_cnt].key, key, sizeof(g_props[0].key) - 1);
        g_props[g_prop_cnt].key[sizeof(g_props[0].key) - 1] = '\0';
        strncpy(g_props[g_prop_cnt].val, value, sizeof(g_props[0].val) - 1);
        g_props[g_prop_cnt].val[sizeof(g_props[0].val) - 1] = '\0';
        g_prop_cnt++;
    }
}

static const char *lookup_prop(const char *key) {
    if (!key) return NULL;
    for (int i = 0; i < g_prop_cnt; i++) {
        if (strcmp(g_props[i].key, key) == 0) return g_props[i].val;
    }
    if (strcmp(key, "ro.vendor.qti.va_aosp.support") == 0) return "false";
    if (strcmp(key, "persist.vendor.qcom.bluetooth.enable.splita2dp") == 0) return "false";
    if (strcmp(key, "persist.vendor.qcom.bluetooth.enable.swb") == 0) return "false";
    if (strcmp(key, "persist.vendor.service.bdroid.btoffdelay") == 0) return "false";
    if (strcmp(key, "persist.vendor.service.bdroid.ssrlvl") == 0) return "3";
    if (strcmp(key, "persist.bluetooth.soc.alwayson") == 0) return "false";
    return NULL;
}

int __system_property_get(const char *name, char *value) {
    const char *v = lookup_prop(name);
    if (v && value) {
        size_t len = strlen(v);
        if (len > 91) len = 91;
        memcpy(value, v, len);
        value[len] = '\0';
        return (int)len;
    }
    if (value) value[0] = '\0';
    return 0;
}

int property_get(const char *key, char *value, const char *default_value) {
    const char *v = lookup_prop(key);
    if (!v) v = default_value;
    if (v && value) {
        size_t len = strlen(v);
        if (len > 91) len = 91;
        memcpy(value, v, len);
        value[len] = '\0';
        return (int)len;
    }
    if (value) value[0] = '\0';
    return 0;
}

int property_set(const char *key, const char *value) {
    set_prop_internal(key, value);
    return 0;
}

/* Stub Binder NDK ServiceManager lookups (no servicemanager in chroot) */
void *stub_AServiceManager_getService(const char *instance) {
    (void)instance;
    return NULL;
}

void *stub_AServiceManager_waitForService(const char *instance) {
    (void)instance;
    return NULL;
}

__asm__(".symver stub_AServiceManager_getService,AServiceManager_getService@@LIBBINDER_NDK");
__asm__(".symver stub_AServiceManager_waitForService,AServiceManager_waitForService@@LIBBINDER_NDK31");

/*
 * Intercept BT_CMD_KERNEL_PANIC (0xBFC1) sent by Qualcomm's PowerManager::Panic
 * to /dev/btpower so userspace BT errors can never trigger a kernel panic.
 */
#define BT_CMD_KERNEL_PANIC 0xBFC1u
#define EPERM               1

int ioctl(int fd, int req, ...) {
    va_list ap;
    va_start(ap, req);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);

    if ((uint32_t)req == BT_CMD_KERNEL_PANIC) {
        dlog("dodge-btd: blocked BT_CMD_KERNEL_PANIC ioctl (fd=%d)", fd);
        *__errno() = EPERM;
        return -1;
    }

    register long x0 __asm__("x0") = (long)fd;
    register long x1 __asm__("x1") = (long)(uint32_t)req;
    register long x2 __asm__("x2") = (long)arg;
    register long x8 __asm__("x8") = 29; /* __NR_ioctl on aarch64 */
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    if (x0 < 0 && x0 >= -4095) {
        *__errno() = (int)(-x0);
        return -1;
    }
    return (int)x0;
}

/* -------------------------------------------------------------------------
 * Deterministic locally-administered BD_ADDR derived from device serial
 * ------------------------------------------------------------------------- */
static int read_text_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

static void derive_bdaddr(uint8_t out[6]) {
    char cmdline[4096];
    char sn[64];
    sn[0] = '\0';

    if (read_text_file("/proc/cmdline", cmdline, sizeof(cmdline)) > 0) {
        static const char *const keys[] = { "androidboot.serialno=", "ohos.boot.sn=", NULL };
        for (int k = 0; keys[k] && !sn[0]; k++) {
            const char *p = strstr(cmdline, keys[k]);
            if (!p) continue;
            p += strlen(keys[k]);
            size_t n = 0;
            while (p[n] && p[n] != ' ' && p[n] != '\n' && p[n] != '\t' && n + 1 < sizeof(sn)) {
                sn[n] = p[n];
                n++;
            }
            sn[n] = '\0';
        }
    }
    if (!sn[0] && read_text_file("/sys/devices/soc0/serial_number", sn, sizeof(sn)) > 0) {
        for (size_t i = 0; sn[i]; i++) {
            if (sn[i] == '\n' || sn[i] == '\r' || sn[i] == ' ') {
                sn[i] = '\0';
                break;
            }
        }
    }
    if (!sn[0]) strncpy(sn, "dodge-default", sizeof(sn) - 1);

    /* FNV-1a 64-bit hash -> locally administered, unicast 48-bit MAC */
    uint64_t h = 0xcbf29ce484222325ull;
    const char *parts[2] = { "dodge-bluetooth:", sn };
    for (int p = 0; p < 2; p++) {
        for (const char *c = parts[p]; *c; c++) {
            h ^= (uint8_t)*c;
            h *= 0x100000001b3ull;
        }
    }
    h ^= h >> 29;
    for (int i = 0; i < 6; i++) {
        out[i] = (uint8_t)(h >> (8 * (5 - i)));
    }
    out[0] = (uint8_t)((out[0] & 0xfcu) | 0x02u);
}

static void configure_bdaddr_prop(const uint8_t bd_msb[6]) {
    /*
     * Qualcomm BluetoothAddress::GetLocalAddress reads
     * persist.vendor.service.bdroid.bdaddr in LSB-first order (the exact
     * byte order returned by HCI_Read_BD_ADDR).
     */
    char s[32];
    snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x",
             bd_msb[5], bd_msb[4], bd_msb[3], bd_msb[2], bd_msb[1], bd_msb[0]);
    set_prop_internal("persist.vendor.service.bdroid.bdaddr", s);
}

/* -------------------------------------------------------------------------
 * Socket I/O helpers
 * ------------------------------------------------------------------------- */
static int recv_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t r = recv(fd, p, len, 0);
        if (r < 0) {
            if (*__errno() == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

static int send_full(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w < 0) {
            if (*__errno() == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Qualcomm DataHandler ABI (android.hardware.bluetooth@1.0-impl-qti.so)
 * ------------------------------------------------------------------------- */
struct hidl_vec_u8 {
    uint8_t *mBuffer;
    uint32_t mSize;
    uint8_t  mOwnsBuffer;
};

struct cpp_func_base {
    const void **vtable;
    uint64_t     cap[3];
};

struct cpp_function {
    struct cpp_func_base  buf;
    struct cpp_func_base *f;
    uint64_t              pad;
};

typedef uint8_t (*dh_init_fn)(int32_t proto, struct cpp_function *init_cb,
                              struct cpp_function *rx_cb);
typedef void   *(*dh_get_fn)(void);
typedef size_t  (*dh_send_fn)(void *self, int32_t proto, int32_t pkt_type,
                              const uint8_t *data, size_t len);
typedef void    (*dh_cleanup_fn)(int32_t proto);

static int             g_client_fd = -1;
static volatile int    g_init_done = 0;
static volatile int    g_init_ok = 0;
static volatile int    g_stream_ready = 0;
static volatile int    g_child_stop = 0;
static bionic_mutex_t  g_tx_mu;

static void fn_dtor(struct cpp_func_base *self) { (void)self; }
static void fn_dtor_del(struct cpp_func_base *self) { free(self); }
static struct cpp_func_base *fn_clone(const struct cpp_func_base *self) {
    struct cpp_func_base *c = (struct cpp_func_base *)malloc(sizeof(*c));
    if (c) memcpy(c, self, sizeof(*c));
    return c;
}
static void fn_clone_into(const struct cpp_func_base *self, struct cpp_func_base *dst) {
    memcpy(dst, self, sizeof(*dst));
}
static void fn_destroy(struct cpp_func_base *self) { (void)self; }
static void fn_destroy_del(struct cpp_func_base *self) { free(self); }

static void init_cb_call(struct cpp_func_base *self, const uint8_t *ok) {
    (void)self;
    g_init_ok = ok ? (int)(*ok) : 0;
    __atomic_store_n(&g_init_done, 1, __ATOMIC_SEQ_CST);
}

static void rx_cb_call(struct cpp_func_base *self, const int32_t *pkt_type,
                       const struct hidl_vec_u8 *const *vec_ptr) {
    (void)self;
    if (!__atomic_load_n(&g_stream_ready, __ATOMIC_SEQ_CST)) return;
    if (!pkt_type || !vec_ptr || !*vec_ptr) return;

    const struct hidl_vec_u8 *v = *vec_ptr;
    uint32_t sz = v->mSize;
    if (sz == 0 || sz > 65536u || !v->mBuffer) return;

    uint8_t stack_buf[512];
    uint8_t *frame = stack_buf;
    if (sz + 1u > sizeof(stack_buf)) {
        frame = (uint8_t *)malloc(sz + 1u);
        if (!frame) return;
    }
    frame[0] = (uint8_t)(*pkt_type);
    memcpy(frame + 1, v->mBuffer, sz);

    pthread_mutex_lock(&g_tx_mu);
    if (g_client_fd >= 0) {
        (void)send_full(g_client_fd, frame, sz + 1u);
    }
    pthread_mutex_unlock(&g_tx_mu);

    if (frame != stack_buf) free(frame);
}

static const void *g_init_vtable[7] = {
    (const void *)fn_dtor,
    (const void *)fn_dtor_del,
    (const void *)fn_clone,
    (const void *)fn_clone_into,
    (const void *)fn_destroy,
    (const void *)fn_destroy_del,
    (const void *)init_cb_call,
};

static const void *g_rx_vtable[7] = {
    (const void *)fn_dtor,
    (const void *)fn_dtor_del,
    (const void *)fn_clone,
    (const void *)fn_clone_into,
    (const void *)fn_destroy,
    (const void *)fn_destroy_del,
    (const void *)rx_cb_call,
};

static void on_child_sig(int sig) {
    (void)sig;
    g_child_stop = 1;
}

static int run_session(int cfd) {
    signal(SIGTERM, on_child_sig);
    signal(SIGINT, on_child_sig);
    signal(SIGPIPE, SIG_IGN);
    pthread_mutex_init(&g_tx_mu, NULL);
    g_client_fd = cfd;

    struct dodge_bt_open_req req;
    struct dodge_bt_open_rsp rsp;
    rsp.status = -1;

    if (recv_full(cfd, &req, sizeof(req)) != 0 || req.magic != DODGE_BT_MAGIC) {
        dlog("dodge-btd: bad handshake");
        close(cfd);
        return 1;
    }

    uint8_t bdaddr[6];
    if (req.has_bdaddr) {
        memcpy(bdaddr, req.bdaddr, 6);
    } else {
        derive_bdaddr(bdaddr);
    }
    configure_bdaddr_prop(bdaddr);

    void *h = dlopen("/vendor/lib64/hw/android.hardware.bluetooth@1.0-impl-qti.so", RTLD_NOW);
    if (!h) {
        dlog("dodge-btd: dlopen failed: %s", dlerror());
        (void)send_full(cfd, &rsp, sizeof(rsp));
        close(cfd);
        return 1;
    }

    dh_init_fn dh_init = (dh_init_fn)dlsym(h,
        "_ZN7android8hardware9bluetooth4V1_014implementation11DataHandler4InitE12ProtocolTypeNSt3__18functionIFvbEEENS7_IFv13HciPacketTypePKNS0_8hidl_vecIhEEEEE");
    dh_get_fn dh_get = (dh_get_fn)dlsym(h,
        "_ZN7android8hardware9bluetooth4V1_014implementation11DataHandler3GetEv");
    dh_send_fn dh_send = (dh_send_fn)dlsym(h,
        "_ZN7android8hardware9bluetooth4V1_014implementation11DataHandler8SendDataE12ProtocolType13HciPacketTypePKhm");
    dh_cleanup_fn dh_cleanup = (dh_cleanup_fn)dlsym(h,
        "_ZN7android8hardware9bluetooth4V1_014implementation11DataHandler7CleanUpE12ProtocolType");

    if (!dh_init || !dh_get || !dh_send || !dh_cleanup) {
        dlog("dodge-btd: missing DataHandler symbols");
        (void)send_full(cfd, &rsp, sizeof(rsp));
        close(cfd);
        return 1;
    }

    struct cpp_function init_fn, rx_fn;
    memset(&init_fn, 0, sizeof(init_fn));
    memset(&rx_fn, 0, sizeof(rx_fn));
    init_fn.buf.vtable = g_init_vtable;
    init_fn.f = &init_fn.buf;
    rx_fn.buf.vtable = g_rx_vtable;
    rx_fn.f = &rx_fn.buf;

    dlog("dodge-btd: powering on WCN7851 Bluetooth");
    (void)dh_init(0, &init_fn, &rx_fn);

    for (int i = 0; i < 150 && !__atomic_load_n(&g_init_done, __ATOMIC_SEQ_CST) && !g_child_stop; i++) {
        usleep(100000);
    }

    void *dh = g_init_ok ? dh_get() : NULL;
    if (!g_init_ok || !dh) {
        dlog("dodge-btd: WCN7851 init failed (done=%d ok=%d)", g_init_done, g_init_ok);
        (void)send_full(cfd, &rsp, sizeof(rsp));
        dh_cleanup(0);
        close(cfd);
        return 1;
    }

    rsp.status = 0;
    if (send_full(cfd, &rsp, sizeof(rsp)) != 0) {
        dh_cleanup(0);
        close(cfd);
        return 1;
    }
    __atomic_store_n(&g_stream_ready, 1, __ATOMIC_SEQ_CST);
    dlog("dodge-btd: WCN7851 HCI ready");

    /* H4 Host -> Controller relay loop */
    uint8_t *pkt = (uint8_t *)malloc(65544u);
    if (pkt) {
        while (!g_child_stop) {
            uint8_t ptype = 0;
            if (recv_full(cfd, &ptype, 1) != 0) break;

            size_t hdr_len = 0;
            if (ptype == 1 || ptype == 3) {
                hdr_len = 3; /* CMD or SCO */
            } else if (ptype == 2 || ptype == 5) {
                hdr_len = 4; /* ACL or ISO */
            } else {
                dlog("dodge-btd: unexpected H4 TX packet type 0x%02x", ptype);
                break;
            }

            if (recv_full(cfd, pkt, hdr_len) != 0) break;

            size_t pay_len = 0;
            if (ptype == 1 || ptype == 3) {
                pay_len = pkt[2];
            } else if (ptype == 2) {
                pay_len = (size_t)pkt[2] | ((size_t)pkt[3] << 8);
            } else {
                pay_len = (size_t)pkt[2] | (((size_t)pkt[3] & 0x3fu) << 8);
            }

            if (hdr_len + pay_len > 65544u) {
                dlog("dodge-btd: oversized H4 TX packet (%zu)", pay_len);
                break;
            }
            if (pay_len > 0 && recv_full(cfd, pkt + hdr_len, pay_len) != 0) break;

            size_t sent = dh_send(dh, 0, (int32_t)ptype, pkt, hdr_len + pay_len);
            if (sent == 0) {
                dlog("dodge-btd: DataHandler::SendData(type=%u, len=%zu) returned 0",
                     ptype, hdr_len + pay_len);
            }
        }
        free(pkt);
    }

    __atomic_store_n(&g_stream_ready, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_lock(&g_tx_mu);
    g_client_fd = -1;
    pthread_mutex_unlock(&g_tx_mu);
    close(cfd);

    dlog("dodge-btd: powering off WCN7851 Bluetooth");
    dh_cleanup(0);
    dlog("dodge-btd: WCN7851 off");
    return 0;
}

static volatile int g_parent_stop = 0;
static pid_t g_active_child = -1;

static void on_parent_sig(int sig) {
    (void)sig;
    g_parent_stop = 1;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *v = getenv("DODGE_BTD_VERBOSE");
    if (v && v[0] == '1') g_verbose = 1;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_parent_sig);
    signal(SIGINT, on_parent_sig);

    /* Ensure Qualcomm BT calibration & dump dirs exist in chroot tmpfs /data */
    (void)mkdir("/data/vendor", 0775);
    (void)mkdir("/data/vendor/bluetooth", 0775);
    (void)mkdir("/data/vendor/bluetooth/fw", 0775);
    (void)mkdir("/data/vendor/ssrdump", 0775);

    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sfd < 0) {
        dlog("dodge-btd: socket() failed errno=%d", *__errno());
        return 1;
    }

    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, DODGE_BT_SOCK_PATH, sizeof(sa.sun_path) - 1);
    unlink(DODGE_BT_SOCK_PATH);

    if (bind(sfd, &sa, (socklen_t)sizeof(sa)) != 0) {
        dlog("dodge-btd: bind(%s) failed errno=%d", DODGE_BT_SOCK_PATH, *__errno());
        close(sfd);
        return 1;
    }
    chmod(DODGE_BT_SOCK_PATH, 0666);

    if (listen(sfd, 4) != 0) {
        dlog("dodge-btd: listen() failed errno=%d", *__errno());
        unlink(DODGE_BT_SOCK_PATH);
        close(sfd);
        return 1;
    }

    dlog("dodge-btd: listening on %s", DODGE_BT_SOCK_PATH);

    while (!g_parent_stop) {
        if (g_active_child > 0) {
            int st = 0;
            if (waitpid(g_active_child, &st, WNOHANG) == g_active_child) {
                g_active_child = -1;
            }
        }

        int cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) {
            if (*__errno() == EINTR) continue;
            break;
        }

        /* Ensure any prior BT session has finished powering off WCN7851 */
        if (g_active_child > 0) {
            int st = 0;
            if (waitpid(g_active_child, &st, WNOHANG) == 0) {
                dlog("dodge-btd: waiting for prior session pid=%d to exit", (int)g_active_child);
                for (int i = 0; i < 30; i++) {
                    if (waitpid(g_active_child, &st, WNOHANG) == g_active_child) {
                        g_active_child = -1;
                        break;
                    }
                    usleep(100000);
                }
                if (g_active_child > 0) {
                    kill(g_active_child, SIGTERM);
                    waitpid(g_active_child, &st, 0);
                    g_active_child = -1;
                }
            } else {
                g_active_child = -1;
            }
        }

        pid_t pid = fork();
        if (pid < 0) {
            dlog("dodge-btd: fork() failed");
            close(cfd);
            continue;
        }
        if (pid == 0) {
            close(sfd);
            int rc = run_session(cfd);
            _exit(rc);
        }
        close(cfd);
        g_active_child = pid;
    }

    if (g_active_child > 0) {
        int st = 0;
        kill(g_active_child, SIGTERM);
        waitpid(g_active_child, &st, 0);
    }
    close(sfd);
    unlink(DODGE_BT_SOCK_PATH);
    return 0;
}
