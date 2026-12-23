/* Early OnePlus 13 (dodge / SM8750) USB-ACM boot diagnostic probe.
 *
 * Starts a 90-second watchdog that always returns to bootloader fastboot,
 * loads vendor_boot first-stage modules (UFS + eUSB2/SSUSB + dwc3-msm),
 * brings up USB ACM (/dev/ttyGS0 -> /dev/cu.usbmodem* on host), and streams:
 *   - /sys/fs/pstore entries (previous boot ramoops/console if any)
 *   - /proc/cmdline, /proc/bootconfig, /sys/class/udc
 *   - PARTNAME=super discovery + LP slot metadata summary
 *   - live /dev/kmsg tail
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#define GADGET "/config/usb_gadget/dodge"
#define UDC_TARGET "a600000.dwc3"

static void dir_make(const char *p) { (void)mkdir(p, 0755); }

static int write_attr(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return (n == (ssize_t)strlen(val)) ? 0 : -1;
}

static void klog(const char *msg)
{
    dprintf(2, "<6>dodge-probe: %s\n", msg);
}

/* Minimal modules.dep + softdep + blocklist DFS loader (same algorithm as dodge-init). */
#define MOD_MAX 1024
#define MOD_DEPS 64
#define MOD_NAME 96

struct mod_entry {
    char key[MOD_NAME];
    char file[MOD_NAME];
    char deps[MOD_DEPS][MOD_NAME];
    size_t ndep;
    bool blocked;
    uint8_t state;
};
static struct mod_entry mods[MOD_MAX];
static size_t nmods = 0;

static void norm(const char *raw, char out[MOD_NAME])
{
    const char *b = strrchr(raw, '/');
    b = b ? b + 1 : raw;
    size_t len = strlen(b);
    if (len >= 3 && strcmp(b + len - 3, ".ko") == 0) len -= 3;
    if (len >= MOD_NAME) len = MOD_NAME - 1;
    for (size_t i = 0; i < len; i++) out[i] = (b[i] == '-') ? '_' : b[i];
    out[len] = '\0';
}

static struct mod_entry *mget(const char *raw, bool set_file)
{
    char k[MOD_NAME];
    norm(raw, k);
    if (!k[0]) return NULL;
    for (size_t i = 0; i < nmods; i++) {
        if (strcmp(mods[i].key, k) == 0) {
            if (set_file && !mods[i].file[0]) {
                const char *b = strrchr(raw, '/');
                snprintf(mods[i].file, MOD_NAME, "%s", b ? b + 1 : raw);
            }
            return &mods[i];
        }
    }
    if (nmods >= MOD_MAX) return NULL;
    struct mod_entry *m = &mods[nmods++];
    memset(m, 0, sizeof(*m));
    snprintf(m->key, MOD_NAME, "%s", k);
    if (set_file) {
        const char *b = strrchr(raw, '/');
        snprintf(m->file, MOD_NAME, "%s", b ? b + 1 : raw);
    }
    return m;
}

static void madd_dep(struct mod_entry *m, const char *d)
{
    if (!m || m->ndep >= MOD_DEPS) return;
    char dk[MOD_NAME];
    norm(d, dk);
    if (!dk[0] || strcmp(dk, m->key) == 0) return;
    for (size_t i = 0; i < m->ndep; i++)
        if (strcmp(m->deps[i], dk) == 0) return;
    snprintf(m->deps[m->ndep++], MOD_NAME, "%s", dk);
}

static void parse_meta(const char *dir)
{
    char p[256], line[4096];
    snprintf(p, sizeof(p), "%s/modules.dep", dir);
    FILE *f = fopen(p, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *c = strchr(line, ':');
            if (!c) continue;
            *c = '\0';
            char *t = strtok(line, " \t\r\n");
            if (!t) continue;
            struct mod_entry *m = mget(t, true);
            for (char *d = strtok(c + 1, " \t\r\n"); d; d = strtok(NULL, " \t\r\n")) {
                mget(d, true);
                madd_dep(m, d);
            }
        }
        fclose(f);
    }
    snprintf(p, sizeof(p), "%s/modules.softdep", dir);
    f = fopen(p, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *sv = NULL, *kw = strtok_r(line, " \t\r\n", &sv);
            if (!kw || strcmp(kw, "softdep") != 0) continue;
            char *mod = strtok_r(NULL, " \t\r\n", &sv);
            if (!mod) continue;
            struct mod_entry *m = mget(mod, false);
            bool pre = false;
            for (char *t = strtok_r(NULL, " \t\r\n", &sv); t; t = strtok_r(NULL, " \t\r\n", &sv)) {
                if (strcmp(t, "pre:") == 0) { pre = true; continue; }
                if (strncmp(t, "pre:", 4) == 0) { pre = true; madd_dep(m, t + 4); continue; }
                if (strncmp(t, "post:", 5) == 0) { pre = false; continue; }
                if (pre) madd_dep(m, t);
            }
        }
        fclose(f);
    }
    snprintf(p, sizeof(p), "%s/modules.blocklist", dir);
    f = fopen(p, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *sv = NULL, *kw = strtok_r(line, " \t\r\n", &sv);
            if (!kw || (strcmp(kw, "blocklist") != 0 && strcmp(kw, "blacklist") != 0)) continue;
            char *mod = strtok_r(NULL, " \t\r\n", &sv);
            if (!mod) continue;
            struct mod_entry *m = mget(mod, false);
            if (m) m->blocked = true;
        }
        fclose(f);
    }
}

static void dfs_load(const char *dir, const char *raw, unsigned *ok, unsigned *err)
{
    struct mod_entry *m = mget(raw, strstr(raw, ".ko") != NULL);
    if (!m || m->state != 0 || m->blocked) return;
    m->state = 1;
    for (size_t i = 0; i < m->ndep; i++) dfs_load(dir, m->deps[i], ok, err);
    m->state = 2;
    if (!m->file[0]) snprintf(m->file, MOD_NAME, "%s.ko", m->key);
    char ko[256];
    snprintf(ko, sizeof(ko), "%s/%s", dir, m->file);
    int fd = open(ko, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    if (syscall(SYS_finit_module, fd, "", 0) == 0 || errno == EEXIST) (*ok)++;
    else (*err)++;
    close(fd);
}

static void dump_file(int out, const char *title, const char *path, size_t max_bytes)
{
    dprintf(out, "=== %s (%s) ===\r\n", title, path);
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        dprintf(out, "(open failed errno=%d)\r\n", errno);
        return;
    }
    char buf[1024];
    size_t total = 0;
    while (total < max_bytes) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        (void)write(out, buf, (size_t)n);
        total += (size_t)n;
    }
    dprintf(out, "\r\n");
    close(fd);
}

int main(void)
{
    if (getpid() != 1) return 2;

    /* 90-second failsafe reboot back to bootloader fastboot. */
    pid_t wd = fork();
    if (wd == 0) {
        sleep(90);
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "bootloader");
        for (;;) pause();
    }

    dir_make("/dev"); dir_make("/proc"); dir_make("/sys"); dir_make("/config");
    (void)mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755");
    (void)mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    (void)mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    (void)mount("configfs", "/config", "configfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    dir_make("/sys/fs/pstore");
    (void)mount("pstore", "/sys/fs/pstore", "pstore", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);

    (void)mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11));
    (void)mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
    int logfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (logfd >= 0) dup2(logfd, 2);

    klog("starting USB ACM + module diagnostic probe");

    /* Load vendor_boot modules.load.recovery (includes I2C, SPMI, eUSB2 repeater, dwc3-msm, UFS, msm_drm). */
    parse_meta("/lib/modules");
    unsigned ok = 0, err = 0;
    FILE *lf = fopen("/lib/modules/modules.load.recovery", "r");
    if (!lf) lf = fopen("/lib/modules/modules.load", "r");
    if (lf) {
        char line[256];
        while (fgets(line, sizeof(line), lf)) {
            char *t = strtok(line, " \t\r\n");
            if (t && t[0] != '#') dfs_load("/lib/modules", t, &ok, &err);
        }
        fclose(lf);
    }
    dprintf(2, "<6>dodge-probe: modules ok=%u err=%u\n", ok, err);

    /* Switch Qualcomm SM8750 ssusb into peripheral mode (matches init.recovery.qcom.rc)
     * so /sys/class/udc/a600000.dwc3 registers even without ADSP UCSI Type-C events. */
    for (int i = 0; i < 20; i++) {
        if (access("/sys/bus/platform/devices/a600000.ssusb/mode", W_OK) == 0) {
            write_attr("/sys/bus/platform/devices/a600000.ssusb/mode", "peripheral");
            break;
        }
        usleep(250000);
    }

    /* Configure USB ACM gadget. */
    dir_make(GADGET);
    write_attr(GADGET "/idVendor", "0x1d6b");
    write_attr(GADGET "/idProduct", "0x0104");
    dir_make(GADGET "/strings/0x409");
    write_attr(GADGET "/strings/0x409/product", "OnePlus 13 OHOS Probe");
    write_attr(GADGET "/strings/0x409/serialnumber", "dodge-probe");
    dir_make(GADGET "/configs/c.1");
    dir_make(GADGET "/functions/acm.usb0");
    (void)symlink(GADGET "/functions/acm.usb0", GADGET "/configs/c.1/acm.usb0");

    char chosen_udc[128] = {0};
    for (int i = 0; i < 30 && !chosen_udc[0]; i++) {
        if (access("/sys/class/udc/" UDC_TARGET, F_OK) == 0) {
            snprintf(chosen_udc, sizeof(chosen_udc), "%s", UDC_TARGET);
            break;
        }
        DIR *d = opendir("/sys/class/udc");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.' || strncmp(e->d_name, "dummy", 5) == 0) continue;
                snprintf(chosen_udc, sizeof(chosen_udc), "%s", e->d_name);
                break;
            }
            closedir(d);
        }
        if (!chosen_udc[0]) usleep(500000);
    }
    if (chosen_udc[0]) write_attr(GADGET "/UDC", chosen_udc);

    unsigned maj = 0, min = 0;
    for (int i = 0; i < 20; i++) {
        FILE *df = fopen("/sys/class/tty/ttyGS0/dev", "r");
        if (df && fscanf(df, "%u:%u", &maj, &min) == 2) {
            fclose(df);
            break;
        }
        if (df) fclose(df);
        usleep(250000);
    }
    if (maj > 0) (void)mknod("/dev/ttyGS0", S_IFCHR | 0600, makedev(maj, min));

    struct utsname uts;
    (void)uname(&uts);

    for (int round = 0; round < 30; round++) {
        int out = open("/dev/ttyGS0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
        if (out >= 0) {
            dprintf(out, "\r\n--- DODGE PROBE ROUND %d (%s) udc=%s mods_ok=%u mods_err=%u ---\r\n",
                    round, uts.release, chosen_udc[0] ? chosen_udc : "NONE", ok, err);
            dump_file(out, "cmdline", "/proc/cmdline", 4096);
            dump_file(out, "bootconfig", "/proc/bootconfig", 4096);

            /* Check PARTNAME=super */
            dprintf(out, "=== super discovery ===\r\n");
            DIR *bd = opendir("/sys/class/block");
            if (bd) {
                struct dirent *e;
                while ((e = readdir(bd)) != NULL) {
                    if (e->d_name[0] == '.') continue;
                    char up[256], ln[128];
                    snprintf(up, sizeof(up), "/sys/class/block/%s/uevent", e->d_name);
                    FILE *uf = fopen(up, "r");
                    if (!uf) continue;
                    while (fgets(ln, sizeof(ln), uf)) {
                        if (strcmp(ln, "PARTNAME=super\n") == 0)
                            dprintf(out, "FOUND super at /sys/class/block/%s\r\n", e->d_name);
                    }
                    fclose(uf);
                }
                closedir(bd);
            }

            /* List pstore entries */
            DIR *pd = opendir("/sys/fs/pstore");
            if (pd) {
                struct dirent *e;
                while ((e = readdir(pd)) != NULL) {
                    if (e->d_name[0] == '.') continue;
                    char pp[256];
                    snprintf(pp, sizeof(pp), "/sys/fs/pstore/%s", e->d_name);
                    dump_file(out, e->d_name, pp, 8192);
                }
                closedir(pd);
            }

            close(out);
        }
        sleep(3);
    }
    for (;;) pause();
}
