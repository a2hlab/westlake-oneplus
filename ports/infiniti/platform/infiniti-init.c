/* OnePlus 15 (infiniti / SM8850) first-stage PID 1 init for OpenHarmony 7.
 *
 * Loads first-stage GKI vendor_boot kernel modules (/lib/modules/modules.load.recovery
 * with modules.dep / modules.softdep / modules.blocklist resolution so UFS
 * storage and dwc3 USB come up), parses Android LP v10.2 super metadata
 * (slot _a or _b, verified by SHA-256), maps multi-extent logical volumes via
 * Linux Device-Mapper linear targets (/dev/mapper/control, CONFIG_BLK_DEV_DM=y),
 * mounts binderfs, and transfers PID 1 to OpenHarmony /bin/init_early.
 *
 * Host inspection modes (no device writes):
 *   inspect-infiniti --inspect <super-head.img> [--slot 0|1] [--capacity <bytes>]
 *   inspect-infiniti --inspect-modules <modules-dir>
 */
#define _GNU_SOURCE
#include "metadata_format.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <linux/reboot.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#endif

#define INFINITI_MAX_EXTENTS 64
#define INFINITI_SUPER_DEFAULT_CAPACITY 18907922432ULL

/* ---------- Minimal self-contained SHA-256 (FIPS 180-4) ---------- */

static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t h[8], const uint8_t blk[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + sha256_k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void sha256_bytes(const void *data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    const uint8_t *p = (const uint8_t *)data;
    size_t rem = len;
    while (rem >= 64) {
        sha256_block(h, p);
        p += 64;
        rem -= 64;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    if (rem) memcpy(tail, p, rem);
    tail[rem] = 0x80;
    size_t total = (rem < 56) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++)
        tail[total - 1 - i] = (uint8_t)(bits >> (i * 8));
    sha256_block(h, tail);
    if (total == 128) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; i++) {
        out[i * 4 + 0] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(h[i]);
    }
}

/* ---------- Logical volume definitions ---------- */

struct extent_run {
    uint64_t logical_sector;
    uint64_t physical_sector;
    uint64_t num_sectors;
};

struct volume {
    const char *base_name;   /* logical partition prefix before slot suffix */
    const char *dm_name;     /* /dev/block/mapper/<dm_name> */
    bool writable;
    bool required;           /* abort boot if missing */
    uint32_t num_extents;
    uint64_t total_sectors;
    struct extent_run extents[INFINITI_MAX_EXTENTS];
};

static struct volume volumes[] = {
    /* OpenHarmony partitions placed inside super (slot-suffixed). */
    {"ohroot",      "ohroot",      false, true,  0, 0, {{0}}},
    {"ohvendor",    "ohvendor",    false, true,  0, 0, {{0}}},
    {"ohdata",      "ohdata",      true,  false, 0, 0, {{0}}},
    /* Stock Android system/vendor/dlkm partitions (read-only, multi-extent EROFS/ext4). */
    {"system",      "android_system",      false, false, 0, 0, {{0}}},
    {"vendor",      "android_vendor",      false, false, 0, 0, {{0}}},
    {"odm",         "android_odm",         false, false, 0, 0, {{0}}},
    {"system_dlkm", "android_system_dlkm", false, false, 0, 0, {{0}}},
    {"vendor_dlkm", "android_vendor_dlkm", false, false, 0, 0, {{0}}},
};

static _Noreturn void stop(const char *message)
{
    dprintf(2, "<3>infiniti-oh: %s (errno=%d)\n", message, errno);
#ifdef __linux__
    if (getpid() == 1) {
        sleep(4);
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "bootloader");
        for (;;) pause();
    }
#endif
    exit(1);
}

static void read_at(int fd, void *dst, size_t size, off_t offset)
{
    if (pread(fd, dst, size, offset) != (ssize_t)size)
        stop("short read");
}

static void check_digest(const void *buf, size_t len, const uint8_t expected[32])
{
    uint8_t actual[32];
    sha256_bytes(buf, len, actual);
    if (memcmp(actual, expected, sizeof(actual)) != 0)
        stop("super metadata SHA-256 mismatch");
}

static void check_table(LpMetadataTableDescriptor t, size_t entry_size, uint32_t table_size)
{
    if (t.entry_size != entry_size || t.offset > table_size ||
        t.num_entries > (table_size - t.offset) / entry_size)
        stop("invalid LP table descriptor");
}

static void parse_super_slot(int fd, uint64_t capacity, uint32_t slot_index, bool inspect_only)
{
    LpMetadataGeometry g;
    read_at(fd, &g, sizeof(g), LP_PARTITION_RESERVED_BYTES);
    uint8_t saved[32];
    memcpy(saved, g.checksum, sizeof(saved));
    memset(g.checksum, 0, sizeof(saved));
    if (g.magic != LP_METADATA_GEOMETRY_MAGIC || g.struct_size != sizeof(g) ||
        g.metadata_max_size == 0 || g.metadata_max_size > 262144 ||
        slot_index >= g.metadata_slot_count)
        stop("unexpected super LP geometry");
    check_digest(&g, sizeof(g), saved);

    uint8_t *buf = malloc(g.metadata_max_size);
    if (!buf) stop("oom");
    off_t meta_off = (off_t)LP_PARTITION_RESERVED_BYTES +
                     2 * (off_t)LP_METADATA_GEOMETRY_SIZE +
                     (off_t)slot_index * (off_t)g.metadata_max_size;
    read_at(fd, buf, g.metadata_max_size, meta_off);

    LpMetadataHeader *h = (LpMetadataHeader *)buf;
    if (h->magic != LP_METADATA_HEADER_MAGIC ||
        h->major_version != LP_METADATA_MAJOR_VERSION ||
        h->minor_version > LP_METADATA_MINOR_VERSION_MAX ||
        h->header_size < 128 || h->header_size > g.metadata_max_size ||
        h->tables_size > g.metadata_max_size - h->header_size)
        stop("unexpected super LP header");
    memcpy(saved, h->header_checksum, sizeof(saved));
    memset(h->header_checksum, 0, sizeof(saved));
    check_digest(h, h->header_size, saved);

    uint8_t *tables = buf + h->header_size;
    check_digest(tables, h->tables_size, h->tables_checksum);
    check_table(h->partitions, sizeof(LpMetadataPartition), h->tables_size);
    check_table(h->extents, sizeof(LpMetadataExtent), h->tables_size);
    check_table(h->block_devices, sizeof(LpMetadataBlockDevice), h->tables_size);

    LpMetadataBlockDevice *dev = (LpMetadataBlockDevice *)(tables + h->block_devices.offset);
    if (h->block_devices.num_entries != 1 ||
        memcmp(dev->partition_name, "super", 6) != 0 ||
        dev->size != capacity)
        stop("super block device size/name mismatch");

    LpMetadataPartition *parts = (LpMetadataPartition *)(tables + h->partitions.offset);
    LpMetadataExtent *exts = (LpMetadataExtent *)(tables + h->extents.offset);

    /* Validate all physical linear extents are in bounds and non-overlapping. */
    uint64_t cap_sectors = capacity / LP_SECTOR_SIZE;
    for (uint32_t i = 0; i < h->extents.num_entries; i++) {
        LpMetadataExtent e = exts[i];
        if (e.target_type != LP_TARGET_TYPE_LINEAR) continue;
        if (e.target_source != 0 || e.num_sectors == 0 ||
            e.target_data < dev->first_logical_sector ||
            e.target_data > cap_sectors ||
            e.num_sectors > cap_sectors - e.target_data)
            stop("invalid physical extent");
        for (uint32_t j = 0; j < i; j++) {
            if (exts[j].target_type != LP_TARGET_TYPE_LINEAR) continue;
            if (e.target_data < exts[j].target_data + exts[j].num_sectors &&
                exts[j].target_data < e.target_data + e.num_sectors)
                stop("overlapping physical extents");
        }
    }

    const char *suffix = (slot_index == 0) ? "_a" : "_b";
    for (uint32_t i = 0; i < h->partitions.num_entries; i++) {
        LpMetadataPartition *p = &parts[i];
        if (p->first_extent_index > h->extents.num_entries ||
            p->num_extents > h->extents.num_entries - p->first_extent_index)
            stop("bad partition extent bounds");

        char pname[sizeof(p->name) + 1];
        memcpy(pname, p->name, sizeof(p->name));
        pname[sizeof(p->name)] = '\0';

        for (size_t j = 0; j < sizeof(volumes) / sizeof(volumes[0]); j++) {
            struct volume *v = &volumes[j];
            char want[64];
            snprintf(want, sizeof(want), "%s%s", v->base_name, suffix);
            if (strcmp(pname, want) != 0) continue;
            if (p->num_extents == 0 || p->num_extents > INFINITI_MAX_EXTENTS)
                stop("volume extent count out of range");

            uint64_t logical = 0;
            v->num_extents = p->num_extents;
            for (uint32_t k = 0; k < p->num_extents; k++) {
                LpMetadataExtent e = exts[p->first_extent_index + k];
                if (e.target_type != LP_TARGET_TYPE_LINEAR)
                    stop("unsupported non-linear extent");
                v->extents[k].logical_sector = logical;
                v->extents[k].physical_sector = e.target_data;
                v->extents[k].num_sectors = e.num_sectors;
                logical += e.num_sectors;
            }
            v->total_sectors = logical;
        }
    }

    for (size_t j = 0; j < sizeof(volumes) / sizeof(volumes[0]); j++) {
        struct volume *v = &volumes[j];
        if (v->num_extents == 0) {
            if (v->required && !inspect_only)
                stop(v->base_name);
            continue;
        }
        dprintf(inspect_only ? 1 : 2,
                "%sinfiniti-oh: %s (%s%s) extents=%u sectors=%llu (%llu bytes)\n",
                inspect_only ? "" : "<6>",
                v->dm_name, v->base_name, suffix,
                v->num_extents,
                (unsigned long long)v->total_sectors,
                (unsigned long long)(v->total_sectors * LP_SECTOR_SIZE));
    }
    free(buf);
}

/* ---------- First-stage GKI vendor_boot kernel module loader ---------- */

#define MOD_MAX_COUNT 1024
#define MOD_MAX_DEPS  64
#define MOD_NAME_LEN  96

struct mod_entry {
    char key[MOD_NAME_LEN];      /* normalized: basename without .ko, '-' -> '_' */
    char file[MOD_NAME_LEN];     /* filename under mod_dir, e.g. ufs_qcom.ko */
    char deps[MOD_MAX_DEPS][MOD_NAME_LEN];
    size_t num_deps;
    bool blocklisted;
    uint8_t state;               /* 0=unvisited, 1=visiting, 2=done */
};

static struct mod_entry mod_table[MOD_MAX_COUNT];
static size_t mod_count = 0;
static char mod_cmdline[8192];

static void load_cmdline_file(const char *path)
{
    mod_cmdline[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, mod_cmdline, sizeof(mod_cmdline) - 1);
    close(fd);
    if (n > 0) mod_cmdline[n] = '\0';
}

/* Forward `<mod>.<param>[=<val>]` tokens from /proc/cmdline to finit_module(),
 * matching Android libmodprobe so out-of-tree drivers like msm_drm and
 * oplus_bsp_tp_custom receive ABL's dsi_display0 panel selection. */
static void build_mod_params(const char *cmdline, const char *mod_key,
                             char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!cmdline || !cmdline[0] || !mod_key || !mod_key[0]) return;

    size_t pos = 0;
    const char *p = cmdline;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        const char *tok_start = p;
        bool in_quotes = false;
        while (*p && (in_quotes || (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n'))) {
            if (*p == '"') in_quotes = !in_quotes;
            p++;
        }
        size_t tok_len = (size_t)(p - tok_start);
        const char *dot = memchr(tok_start, '.', tok_len);
        const char *eq = memchr(tok_start, '=', tok_len);
        if (!dot || dot == tok_start || (eq && dot > eq)) continue;

        size_t mlen = (size_t)(dot - tok_start);
        if (mlen >= MOD_NAME_LEN) continue;
        char norm[MOD_NAME_LEN];
        for (size_t i = 0; i < mlen; i++)
            norm[i] = (tok_start[i] == '-') ? '_' : tok_start[i];
        norm[mlen] = '\0';
        if (strcmp(norm, mod_key) != 0) continue;

        const char *param = dot + 1;
        size_t plen = (size_t)((tok_start + tok_len) - param);
        if (plen == 0) continue;
        if (pos > 0 && pos + 1 < out_size) out[pos++] = ' ';
        if (pos + plen < out_size) {
            memcpy(out + pos, param, plen);
            pos += plen;
            out[pos] = '\0';
        }
    }
}

static void mod_normalize(const char *raw, char out[MOD_NAME_LEN])
{
    const char *base = strrchr(raw, '/');
    base = base ? base + 1 : raw;
    size_t len = strlen(base);
    if (len >= 3 && strcmp(base + len - 3, ".ko") == 0)
        len -= 3;
    if (len >= MOD_NAME_LEN) len = MOD_NAME_LEN - 1;
    for (size_t i = 0; i < len; i++)
        out[i] = (base[i] == '-') ? '_' : base[i];
    out[len] = '\0';
}

static struct mod_entry *mod_get_or_add(const char *raw_name, bool set_file)
{
    char key[MOD_NAME_LEN];
    mod_normalize(raw_name, key);
    if (key[0] == '\0') return NULL;
    for (size_t i = 0; i < mod_count; i++) {
        if (strcmp(mod_table[i].key, key) == 0) {
            if (set_file && mod_table[i].file[0] == '\0') {
                const char *base = strrchr(raw_name, '/');
                base = base ? base + 1 : raw_name;
                snprintf(mod_table[i].file, sizeof(mod_table[i].file), "%s", base);
            }
            return &mod_table[i];
        }
    }
    if (mod_count >= MOD_MAX_COUNT) return NULL;
    struct mod_entry *m = &mod_table[mod_count++];
    memset(m, 0, sizeof(*m));
    snprintf(m->key, sizeof(m->key), "%s", key);
    if (set_file) {
        const char *base = strrchr(raw_name, '/');
        base = base ? base + 1 : raw_name;
        snprintf(m->file, sizeof(m->file), "%s", base);
    }
    return m;
}

static void mod_add_dep(struct mod_entry *m, const char *dep_raw)
{
    if (!m || m->num_deps >= MOD_MAX_DEPS) return;
    char dkey[MOD_NAME_LEN];
    mod_normalize(dep_raw, dkey);
    if (dkey[0] == '\0' || strcmp(dkey, m->key) == 0) return;
    for (size_t i = 0; i < m->num_deps; i++) {
        if (strcmp(m->deps[i], dkey) == 0) return;
    }
    snprintf(m->deps[m->num_deps++], MOD_NAME_LEN, "%s", dkey);
}

static void parse_modules_metadata(const char *mod_dir)
{
    char path[256];
    char line[4096];

    /* 1. modules.dep: /lib/modules/foo.ko: /lib/modules/d1.ko /lib/modules/d2.ko */
    snprintf(path, sizeof(path), "%s/modules.dep", mod_dir);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = '\0';
            char *tok = strtok(line, " \t\r\n");
            if (!tok) continue;
            struct mod_entry *m = mod_get_or_add(tok, true);
            char *dep = strtok(colon + 1, " \t\r\n");
            while (dep) {
                mod_get_or_add(dep, true);
                mod_add_dep(m, dep);
                dep = strtok(NULL, " \t\r\n");
            }
        }
        fclose(f);
    }

    /* 2. modules.softdep: softdep <mod> pre: <dep1> <dep2> ... */
    snprintf(path, sizeof(path), "%s/modules.softdep", mod_dir);
    f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *save = NULL;
            char *kw = strtok_r(line, " \t\r\n", &save);
            if (!kw || strcmp(kw, "softdep") != 0) continue;
            char *mod = strtok_r(NULL, " \t\r\n", &save);
            if (!mod) continue;
            struct mod_entry *m = mod_get_or_add(mod, false);
            bool in_pre = false;
            char *tok;
            while ((tok = strtok_r(NULL, " \t\r\n", &save)) != NULL) {
                if (strcmp(tok, "pre:") == 0) {
                    in_pre = true;
                    continue;
                }
                if (strncmp(tok, "pre:", 4) == 0) {
                    in_pre = true;
                    mod_add_dep(m, tok + 4);
                    continue;
                }
                if (strcmp(tok, "post:") == 0 || strncmp(tok, "post:", 5) == 0) {
                    in_pre = false;
                    continue;
                }
                if (in_pre) mod_add_dep(m, tok);
            }
        }
        fclose(f);
    }

    /* 3. modules.blocklist: blocklist <name> */
    snprintf(path, sizeof(path), "%s/modules.blocklist", mod_dir);
    f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *save = NULL;
            char *kw = strtok_r(line, " \t\r\n", &save);
            if (!kw || (strcmp(kw, "blocklist") != 0 && strcmp(kw, "blacklist") != 0)) continue;
            char *mod = strtok_r(NULL, " \t\r\n", &save);
            if (!mod) continue;
            struct mod_entry *m = mod_get_or_add(mod, false);
            if (m) m->blocklisted = true;
        }
        fclose(f);
    }
}

static void load_module_dfs(const char *mod_dir, const char *raw_name, bool dry_run,
                            unsigned *loaded_out, unsigned *failed_out)
{
    struct mod_entry *m = mod_get_or_add(raw_name, strstr(raw_name, ".ko") != NULL);
    if (!m || m->state != 0 || m->blocklisted) return;
    m->state = 1; /* visiting (cycle guard) */

    for (size_t i = 0; i < m->num_deps; i++) {
        load_module_dfs(mod_dir, m->deps[i], dry_run, loaded_out, failed_out);
    }

    m->state = 2; /* done */
    if (m->file[0] == '\0') {
        /* Try <key>.ko fallback if not listed in modules.dep */
        snprintf(m->file, sizeof(m->file), "%s.ko", m->key);
    }

    char params[2048];
    build_mod_params(mod_cmdline, m->key, params, sizeof(params));

    char ko_path[256];
    snprintf(ko_path, sizeof(ko_path), "%s/%s", mod_dir, m->file);
    if (dry_run) {
        if (params[0] != '\0')
            dprintf(1, "load: %s params=%s\n", m->file, params);
        else
            dprintf(1, "load: %s\n", m->file);
        (*loaded_out)++;
        return;
    }

#ifdef __linux__
    int fd = open(ko_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    if (params[0] != '\0') {
        dprintf(2, "<6>infiniti-oh: mod %s params=[%s]\n", m->key, params);
    }
    if (syscall(SYS_finit_module, fd, params, 0) == 0 || errno == EEXIST) {
        (*loaded_out)++;
    } else if (params[0] != '\0' && (syscall(SYS_finit_module, fd, "", 0) == 0 || errno == EEXIST)) {
        dprintf(2, "<4>infiniti-oh: mod %s rejected params, loaded with defaults\n", m->key);
        (*loaded_out)++;
    } else {
        (*failed_out)++;
    }
    close(fd);
#endif
}

static void load_first_stage_modules(const char *mod_dir, bool dry_run, const char *cmdline_path)
{
    if (cmdline_path && cmdline_path[0])
        load_cmdline_file(cmdline_path);
    else if (!dry_run)
        load_cmdline_file("/proc/cmdline");
    else
        mod_cmdline[0] = '\0';

    char load_path[256];
    snprintf(load_path, sizeof(load_path), "%s/modules.load.recovery", mod_dir);
    FILE *f = fopen(load_path, "r");
    if (!f) {
        snprintf(load_path, sizeof(load_path), "%s/modules.load", mod_dir);
        f = fopen(load_path, "r");
    }
    if (!f) {
        if (dry_run) stop("missing modules.load");
        return;
    }

    mod_count = 0;
    parse_modules_metadata(mod_dir);

    unsigned loaded = 0, failed = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *tok = strtok(line, " \t\r\n");
        if (!tok || tok[0] == '#') continue;
        load_module_dfs(mod_dir, tok, dry_run, &loaded, &failed);
    }
    fclose(f);

    /* Ensure USB PHYs (eUSB2 + repeater + SSUSB QMP) and dwc3 controller (a600000.dwc3) are ready
     * in first stage so early USB HDC works even if second stage is skipped. */
    load_module_dfs(mod_dir, "repeater-qti-pmic-eusb2.ko", dry_run, &loaded, &failed);
    load_module_dfs(mod_dir, "phy-msm-snps-eusb2.ko", dry_run, &loaded, &failed);
    load_module_dfs(mod_dir, "phy-msm-m31-eusb2.ko", dry_run, &loaded, &failed);
    load_module_dfs(mod_dir, "phy-msm-ssusb-qmp.ko", dry_run, &loaded, &failed);
    load_module_dfs(mod_dir, "dwc3-msm.ko", dry_run, &loaded, &failed);

    dprintf(dry_run ? 1 : 2, "%sinfiniti-oh: first-stage modules loaded=%u failed=%u\n",
            dry_run ? "" : "<6>", loaded, failed);
}

#ifdef __linux__

static void dir_make(const char *s)
{
    if (mkdir(s, 0755) && errno != EEXIST) stop(s);
}

static void node_make(const char *s, mode_t mode, dev_t device)
{
    if (mknod(s, mode, device) && errno != EEXIST) stop(s);
    struct stat st;
    if (lstat(s, &st) || (st.st_mode & S_IFMT) != (mode & S_IFMT) || st.st_rdev != device)
        stop("unexpected device node");
}

static uint32_t detect_slot_from_cmdline(void)
{
    const char *sources[] = {"/proc/cmdline", "/proc/bootconfig"};
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        int fd = open(sources[i], O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = '\0';
        if (strstr(buf, "androidboot.slot_suffix=_a") || strstr(buf, "androidboot.slot_suffix = \"_a\""))
            return 0;
        if (strstr(buf, "androidboot.slot_suffix=_b") || strstr(buf, "androidboot.slot_suffix = \"_b\""))
            return 1;
    }
    return 0; /* Default to slot _a on OnePlus 15 baseline */
}

static bool find_super_block_dev(int *major_out, int *minor_out)
{
    DIR *d = opendir("/sys/class/block");
    if (!d) return false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char path[256];
        snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", ent->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char line[128];
        int maj = -1, min = -1;
        bool is_super = false;
        while (fgets(line, sizeof(line), f)) {
            if (sscanf(line, "MAJOR=%d", &maj) == 1) continue;
            if (sscanf(line, "MINOR=%d", &min) == 1) continue;
            if (strcmp(line, "PARTNAME=super\n") == 0) is_super = true;
        }
        fclose(f);
        if (is_super && maj >= 0 && min >= 0) {
            *major_out = maj;
            *minor_out = min;
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
}

static void init_dm_ioctl(struct dm_ioctl *io, size_t size, const char *name, uint32_t flags)
{
    memset(io, 0, size);
    io->version[0] = DM_VERSION_MAJOR;
    io->version[1] = DM_VERSION_MINOR;
    io->version[2] = DM_VERSION_PATCHLEVEL;
    io->data_size = (uint32_t)size;
    io->data_start = sizeof(*io);
    io->flags = flags;
    if (name) {
        strncpy(io->name, name, sizeof(io->name) - 1);
    }
}

static void map_volume_dm(int dm_fd, const struct volume *v, int super_major, int super_minor)
{
    if (v->num_extents == 0) return;

    uint32_t flags = v->writable ? 0 : DM_READONLY_FLAG;
    struct dm_ioctl io;
    init_dm_ioctl(&io, sizeof(io), v->dm_name, flags);
    if (ioctl(dm_fd, DM_DEV_CREATE, &io) < 0)
        stop("DM_DEV_CREATE");

    size_t table_cap = sizeof(struct dm_ioctl) + v->num_extents * (sizeof(struct dm_target_spec) + 96);
    uint8_t *buf = calloc(1, table_cap);
    if (!buf) stop("oom");
    struct dm_ioctl *tio = (struct dm_ioctl *)buf;
    init_dm_ioctl(tio, table_cap, v->dm_name, flags);
    tio->target_count = v->num_extents;

    size_t off = sizeof(struct dm_ioctl);
    for (uint32_t i = 0; i < v->num_extents; i++) {
        struct dm_target_spec *spec = (struct dm_target_spec *)(buf + off);
        spec->sector_start = v->extents[i].logical_sector;
        spec->length = v->extents[i].num_sectors;
        spec->status = 0;
        strncpy(spec->target_type, "linear", sizeof(spec->target_type) - 1);
        char *params = (char *)(spec + 1);
        int plen = snprintf(params, 88, "%d:%d %llu",
                            super_major, super_minor,
                            (unsigned long long)v->extents[i].physical_sector);
        if (plen <= 0 || plen >= 88) stop("dm param format");
        size_t entry_len = sizeof(*spec) + (size_t)plen + 1;
        entry_len = (entry_len + 7u) & ~7u; /* 8-byte alignment required by dm-ioctl */
        spec->next = (i + 1 < v->num_extents) ? (uint32_t)entry_len : 0;
        off += entry_len;
    }

    if (ioctl(dm_fd, DM_TABLE_LOAD, tio) < 0)
        stop("DM_TABLE_LOAD");
    free(buf);

    init_dm_ioctl(&io, sizeof(io), v->dm_name, flags);
    if (ioctl(dm_fd, DM_DEV_SUSPEND, &io) < 0)
        stop("DM_DEV_SUSPEND (resume)");

    char node_path[128];
    snprintf(node_path, sizeof(node_path), "/dev/block/mapper/%s", v->dm_name);
    node_make(node_path, S_IFBLK | 0600, (dev_t)io.dev);
}

static void mount_binder(void)
{
    const char *names[] = {"binder", "hwbinder", "vndbinder"};
    dir_make("/dev/binderfs");
    if (mount("binder", "/dev/binderfs", "binder", MS_NOSUID | MS_NOEXEC, NULL))
        stop("mount binderfs");
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char path[64], target[64];
        snprintf(path, sizeof(path), "/dev/%s", names[i]);
        snprintf(target, sizeof(target), "/dev/binderfs/%s", names[i]);
        if (chmod(target, 0666) || symlink(target, path))
            stop(target);
    }
}

#endif /* __linux__ */

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "--inspect") == 0) {
        const char *img = argv[2];
        uint32_t slot = 0; /* default slot _a */
        uint64_t cap = INFINITI_SUPER_DEFAULT_CAPACITY;
        for (int i = 3; i + 1 < argc; i += 2) {
            if (strcmp(argv[i], "--slot") == 0)
                slot = (uint32_t)strtoul(argv[i + 1], NULL, 10);
            else if (strcmp(argv[i], "--capacity") == 0)
                cap = strtoull(argv[i + 1], NULL, 10);
        }
        int fd = open(img, O_RDONLY);
        if (fd < 0) stop(img);
        parse_super_slot(fd, cap, slot, true);
        close(fd);
        return 0;
    }

    if (argc >= 3 && strcmp(argv[1], "--inspect-modules") == 0) {
        const char *cmdfile = (argc >= 5 && strcmp(argv[3], "--cmdline") == 0) ? argv[4] : NULL;
        load_first_stage_modules(argv[2], true, cmdfile);
        return 0;
    }

#ifndef __linux__
    dprintf(2, "infiniti-init: host build supports --inspect and --inspect-modules only\n");
    return 2;
#else
    if (getpid() != 1) return 2;

    dir_make("/dev");
    dir_make("/proc");
    dir_make("/sys");
    if (mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755") ||
        mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) ||
        mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
        stop("mount early filesystems");

    node_make("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
    node_make("/dev/null", S_IFCHR | 0666, makedev(1, 3));
    int log_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (log_fd >= 0) dup2(log_fd, 2);

    /* Load GKI vendor_boot first-stage modules (clocks, RPMh, UFS, dwc3 USB, msm_drm, touch). */
    load_first_stage_modules("/lib/modules", false, "/proc/cmdline");

    uint32_t slot = detect_slot_from_cmdline();
    dir_make("/dev/block");
    dir_make("/dev/block/mapper");
    dir_make("/dev/mapper");

    int super_maj = -1, super_min = -1;
    for (int i = 0; i < 200; i++) {
        if (find_super_block_dev(&super_maj, &super_min)) break;
        usleep(100000);
    }
    if (super_maj < 0 || super_min < 0) stop("PARTNAME=super not found");

    node_make("/dev/block/oh-super", S_IFBLK | 0600, makedev(super_maj, super_min));
    int ro = open("/dev/block/oh-super", O_RDONLY | O_CLOEXEC);
    uint64_t size = 0;
    if (ro < 0 || ioctl(ro, BLKGETSIZE64, &size)) stop("read super capacity");
    parse_super_slot(ro, size, slot, false);
    close(ro);

    /* Open /dev/mapper/control (misc device 10:236, or discover via sysfs). */
    int dm_min = 236;
    FILE *mf = fopen("/sys/class/misc/device-mapper/dev", "r");
    int dm_maj = 10;
    if (mf) {
        (void)fscanf(mf, "%d:%d", &dm_maj, &dm_min);
        fclose(mf);
    }
    node_make("/dev/mapper/control", S_IFCHR | 0600, makedev(dm_maj, dm_min));
    int dm_fd = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
    if (dm_fd < 0) stop("open /dev/mapper/control");

    for (size_t j = 0; j < sizeof(volumes) / sizeof(volumes[0]); j++)
        map_volume_dm(dm_fd, &volumes[j], super_maj, super_min);
    close(dm_fd);

    mount_binder();

    /* Switch Qualcomm SM8850 ssusb into peripheral mode (matches init.recovery.qcom.rc)
     * so /sys/class/udc/a600000.dwc3 is registered before OpenHarmony init binds hdcd. */
    for (int i = 0; i < 20; i++) {
        int mfd = open("/sys/bus/platform/devices/a600000.ssusb/mode", O_WRONLY | O_CLOEXEC);
        if (mfd >= 0) {
            (void)write(mfd, "peripheral", 10);
            close(mfd);
            dprintf(2, "<6>infiniti-oh: switched a600000.ssusb to peripheral mode\n");
            break;
        }
        usleep(250000);
    }

    if (umount("/proc") || umount("/sys"))
        stop("release early proc/sys");

    dprintf(2, "<6>infiniti-oh: starting OpenHarmony init_early as PID 1 (slot=%u)\n", slot);
    execl("/bin/init_early", "/init", (char *)NULL);
    stop("exec OpenHarmony init_early");
#endif
}
