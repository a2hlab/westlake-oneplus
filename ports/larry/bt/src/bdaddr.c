/*
 * Which Bluetooth address the controller gets.
 *
 *  1. The phone's factory address.  It is in the modem's NV; the stock HAL reads it with QMI
 *     DMS_GET_MAC_ADDRESS and so do we (qmi_dms.c).  A successful read is cached in
 *     BT_ADDR_CACHE so that the address stays the same when the modem is down.
 *  2. The cached copy.
 *  3. Neither: an address derived from the phone's serial number.  It is stable and unique per
 *     phone, and marked "locally administered" (bit 1 of the first octet), which is the honest
 *     way to say "not a factory address".  It is not cached: the next switch-on with the modem
 *     up gets the real one.
 *
 * OpenHarmony's own /data/vendor/bluetooth/btmac.txt is not used: when that file is missing the
 * HCI host fills it with random bytes, so its content says nothing about this phone.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "larry_bt.h"

void bdaddr_str(const uint8_t addr[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
}

static int parse(const char *s, uint8_t addr[6])
{
    unsigned v[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return -1;
    }
    for (int i = 0; i < 6; i++) {
        addr[i] = (uint8_t)v[i];
    }
    return 0;
}

/* a factory address: not all zeros/ones, unicast, globally administered */
static int plausible(const uint8_t addr[6])
{
    static const uint8_t zero[6];
    static const uint8_t ones[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    return memcmp(addr, zero, 6) != 0 && memcmp(addr, ones, 6) != 0 && (addr[0] & 0x03) == 0;
}

int qmi_dms_get_bt_mac(uint8_t addr[6], int timeout_ms)
{
    uint8_t raw[6];
    if (qmi_dms_get_mac_raw(1, raw, timeout_ms) != 0) {
        return -1;
    }
    /* the modem sends the address least significant byte first */
    for (int i = 0; i < 6; i++) {
        addr[i] = raw[5 - i];
    }
    if (!plausible(addr)) {
        char s[18];
        bdaddr_str(addr, s);
        LOGE("bdaddr: the modem's NV has no usable Bluetooth address (%s)", s);
        return -1;
    }
    return 0;
}

static int read_text(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) {
        return -1;
    }
    buf[n] = '\0';
    return (int)n;
}

static int cache_read(uint8_t addr[6])
{
    char buf[32];
    if (read_text(BT_ADDR_CACHE, buf, sizeof(buf)) < 17 || parse(buf, addr) != 0 || !plausible(addr)) {
        return -1;
    }
    return 0;
}

static void cache_write(const uint8_t addr[6])
{
    uint8_t old[6];
    if (cache_read(old) == 0 && memcmp(old, addr, 6) == 0) {
        return;
    }
    char s[18];
    bdaddr_str(addr, s);
    int fd = open(BT_ADDR_CACHE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        LOGI("bdaddr: cannot cache the address in %s: %s", BT_ADDR_CACHE, strerror(errno));
        return;
    }
    if (write(fd, s, 17) != 17 || write(fd, "\n", 1) != 1) {
        LOGI("bdaddr: writing %s: %s", BT_ADDR_CACHE, strerror(errno));
    }
    close(fd);
}

/* The serial number the bootloader passes (the one "hdc list targets" shows), else the SoC's. */
static int serial(char *out, size_t cap)
{
    char buf[4096];
    static const char *const keys[] = { "androidboot.serialno=", "ohos.boot.sn=", NULL };
    if (read_text("/proc/cmdline", buf, sizeof(buf)) > 0) {
        for (int k = 0; keys[k] != NULL; k++) {
            const char *p = strstr(buf, keys[k]);
            if (p == NULL) {
                continue;
            }
            p += strlen(keys[k]);
            size_t n = 0;
            while (p[n] != '\0' && !isspace((unsigned char)p[n]) && n + 1 < cap) {
                out[n] = p[n];
                n++;
            }
            out[n] = '\0';
            if (n > 0) {
                return 0;
            }
        }
    }
    if (read_text("/sys/devices/soc0/serial_number", buf, sizeof(buf)) > 0) {
        size_t n = 0;
        while (buf[n] != '\0' && !isspace((unsigned char)buf[n]) && n + 1 < cap) {
            out[n] = buf[n];
            n++;
        }
        out[n] = '\0';
        return n > 0 ? 0 : -1;
    }
    return -1;
}

static void derive(const char *sn, uint8_t addr[6])
{
    /* FNV-1a, 64 bits, over a fixed prefix and the serial number */
    uint64_t h = 0xcbf29ce484222325ull;
    const char *parts[] = { "larry-bluetooth:", sn };
    for (int p = 0; p < 2; p++) {
        for (const char *c = parts[p]; *c != '\0'; c++) {
            h ^= (uint8_t)*c;
            h *= 0x100000001b3ull;
        }
    }
    h ^= h >> 29;
    for (int i = 0; i < 6; i++) {
        addr[i] = (uint8_t)(h >> (8 * (5 - i)));
    }
    addr[0] = (uint8_t)((addr[0] & 0xfc) | 0x02);   /* locally administered, unicast */
}

int bdaddr_get(uint8_t addr[6], char *source, size_t source_len)
{
    return bdaddr_get_from(0, addr, source, source_len);
}

int bdaddr_get_from(unsigned skip, uint8_t addr[6], char *source, size_t source_len)
{
    if (!(skip & BDADDR_NO_MODEM) && qmi_dms_get_bt_mac(addr, 2000) == 0) {
        cache_write(addr);
        snprintf(source, source_len, "modem NV (QMI DMS_GET_MAC_ADDRESS)");
        return 0;
    }
    if (!(skip & BDADDR_NO_CACHE) && cache_read(addr) == 0) {
        snprintf(source, source_len, "cached copy of the modem NV address (%s)", BT_ADDR_CACHE);
        return 0;
    }
    char sn[64];
    if (serial(sn, sizeof(sn)) != 0) {
        LOGE("bdaddr: no modem, no cache, no serial number");
        return -1;
    }
    derive(sn, addr);
    snprintf(source, source_len, "derived from the serial number, locally administered (modem not reachable)");
    return 0;
}
