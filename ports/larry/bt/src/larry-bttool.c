/*
 * larry-bttool: test tool for the WCN3988 Bluetooth controller of the OnePlus Nord N30 5G,
 * independent of OpenHarmony's Bluetooth stack.  It uses the same bring-up code as the vendor
 * library (libbt_vendor.z.so) and then talks HCI itself.
 *
 *   larry-bttool mac                 the addresses the modem's NV holds, and the one we would use
 *   larry-bttool probe               power the chip, read its version, power it off
 *   larry-bttool run [options]       full bring-up (firmware download), tests, shut down
 *       --addr XX:XX:XX:XX:XX:XX     program this address (default: the policy of bdaddr.c)
 *       --nvm-addr                   leave the address of the NVM file
 *       --ibs                        leave in-band sleep enabled in the NVM
 *       --idle SECONDS               stay idle and report every byte the controller sends
 *       --inquiry N                  classic inquiry for N * 1.28 s
 *       --lescan SECONDS             LE active scan
 *       --list                       list what was found (addresses shortened to their OUI)
 *       --trace                      hex dump of the HCI traffic
 *
 * Do not run it while OpenHarmony's Bluetooth is switched on: both would drive the same UART.
 */
#include <errno.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "larry_bt.h"

static int g_debug;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void bt_log(int level, const char *fmt, ...)
{
    static long long t0;
    if (level == BT_LOG_DEBUG && !g_debug) {
        return;
    }
    if (t0 == 0) {
        t0 = now_ms();
    }
    long long t = now_ms() - t0;
    fprintf(stderr, "[%3lld.%03lld] %s", t / 1000, t % 1000, level == BT_LOG_ERROR ? "ERROR: " : "");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ---- found devices: unique addresses only ---- */
struct seen {
    uint8_t addr[6];     /* as in HCI: least significant byte first */
    uint8_t type;        /* LE address type; 0xff for classic */
    int8_t rssi;
    int reports;
};
static struct seen g_seen[1024];
static int g_nseen;
static int g_reports;

static void note(const uint8_t *addr, uint8_t type, int8_t rssi)
{
    g_reports++;
    for (int i = 0; i < g_nseen; i++) {
        if (g_seen[i].type == type && memcmp(g_seen[i].addr, addr, 6) == 0) {
            g_seen[i].reports++;
            g_seen[i].rssi = rssi;
            return;
        }
    }
    if (g_nseen < (int)(sizeof(g_seen) / sizeof(g_seen[0]))) {
        memcpy(g_seen[g_nseen].addr, addr, 6);
        g_seen[g_nseen].type = type;
        g_seen[g_nseen].rssi = rssi;
        g_seen[g_nseen].reports = 1;
        g_nseen++;
    }
}

static void list_seen(const char *what)
{
    for (int i = 0; i < g_nseen; i++) {
        const struct seen *s = &g_seen[i];
        /* only the manufacturer part of the address: these are other people's devices */
        printf("  %s %02X:%02X:%02X:xx:xx:xx type %d rssi %d reports %d\n", what, s->addr[5], s->addr[4], s->addr[3],
               s->type == 0xff ? -1 : s->type, s->rssi, s->reports);
    }
}

static int g_inquiry_done;

static void on_packet(uint8_t type, const uint8_t *p, int len, void *ctx)
{
    (void)ctx;
    if (type != H4_EVT || len < 2) {
        return;
    }
    uint8_t code = p[0];
    const uint8_t *d = p + 2;
    int n = len - 2;
    if (code == 0x01) {                               /* Inquiry Complete */
        g_inquiry_done = 1;
    } else if (code == 0x02 && n >= 1) {              /* Inquiry Result: 14 bytes each */
        for (int i = 0; i < d[0] && 1 + (i + 1) * 14 <= n; i++) {
            note(d + 1 + i * 14, 0xff, 0);
        }
    } else if (code == 0x22 && n >= 1) {              /* Inquiry Result with RSSI: 14 bytes each */
        for (int i = 0; i < d[0] && 1 + (i + 1) * 14 <= n; i++) {
            note(d + 1 + i * 14, 0xff, (int8_t)d[1 + i * 14 + 13]);
        }
    } else if (code == 0x2f && n >= 15) {             /* Extended Inquiry Result */
        note(d + 1, 0xff, (int8_t)d[14]);
    } else if (code == 0x3e && n >= 2 && d[0] == 0x02) {   /* LE Advertising Report */
        int count = d[1];
        int off = 2;
        for (int i = 0; i < count && off + 9 <= n; i++) {
            uint8_t addr_type = d[off + 1];
            const uint8_t *addr = d + off + 2;
            int dlen = d[off + 8];
            if (off + 9 + dlen + 1 > n) {
                break;
            }
            note(addr, addr_type, (int8_t)d[off + 9 + dlen]);
            off += 9 + dlen + 1;
        }
    }
}

static void pump(int fd, int ms, int *stop)
{
    uint8_t pkt[1100];
    long long deadline = now_ms() + ms;
    while (stop == NULL || !*stop) {
        long long left = deadline - now_ms();
        if (left <= 0) {
            break;
        }
        uint8_t type;
        int len = hci_read_packet(fd, &type, pkt, sizeof(pkt), (int)left);
        if (len < 0) {
            break;
        }
        if (len > 0) {
            on_packet(type, pkt, len, NULL);
        }
    }
}

static int cmd(int fd, uint16_t opcode, const uint8_t *params, uint8_t plen, const char *what)
{
    uint8_t ret[64];
    int st = hci_cmd_status(fd, opcode, params, plen, ret, sizeof(ret), 2000);
    if (st != 0) {
        LOGE("%s (0x%04x): status %d", what, opcode, st);
        return -1;
    }
    return 0;
}

static int do_inquiry(int fd, int units, int list)
{
    static const uint8_t mode = 1;                           /* results with RSSI */
    uint8_t params[5] = { 0x33, 0x8b, 0x9e, (uint8_t)units, 0 };   /* general inquiry, no limit */
    g_nseen = 0;
    g_reports = 0;
    g_inquiry_done = 0;
    (void)cmd(fd, 0x0c45, &mode, 1, "Write Inquiry Mode");
    if (hci_send_cmd(fd, 0x0401, params, sizeof(params)) != 0) {
        return -1;
    }
    uint8_t st = 0xff;
    if (hci_wait_cc(fd, 0x0401, &st, 1, 2000, on_packet, NULL) <= 0 || st != 0) {
        LOGE("Inquiry: status %d", st);
        return -1;
    }
    pump(fd, units * 1280 + 3000, &g_inquiry_done);
    printf("classic inquiry (%d.%02d s): %s, %d result events, %d different devices\n", units * 128 / 100,
           units * 128 % 100, g_inquiry_done ? "completed" : "NO Inquiry Complete event", g_reports, g_nseen);
    if (list) {
        list_seen("classic");
    }
    return g_inquiry_done ? 0 : -1;
}

static int do_lescan(int fd, int seconds, int list)
{
    /* events: the defaults plus LE Meta Event (bit 61) */
    static const uint8_t evmask[8] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0x1f, 0x00, 0x20 };
    /* active scan, interval and window 60 ms, public own address, accept all */
    static const uint8_t scan_params[7] = { 0x01, 0x60, 0x00, 0x60, 0x00, 0x00, 0x00 };
    static const uint8_t scan_on[2] = { 0x01, 0x00 };   /* enable, no duplicate filter: we count */
    static const uint8_t scan_off[2] = { 0x00, 0x00 };
    g_nseen = 0;
    g_reports = 0;
    if (cmd(fd, 0x0c01, evmask, sizeof(evmask), "Set Event Mask") != 0 ||
        cmd(fd, 0x200b, scan_params, sizeof(scan_params), "LE Set Scan Parameters") != 0 ||
        cmd(fd, 0x200c, scan_on, sizeof(scan_on), "LE Set Scan Enable") != 0) {
        return -1;
    }
    pump(fd, seconds * 1000, NULL);
    if (hci_send_cmd(fd, 0x200c, scan_off, sizeof(scan_off)) != 0) {
        return -1;
    }
    uint8_t st = 0xff;
    (void)hci_wait_cc(fd, 0x200c, &st, 1, 2000, on_packet, NULL);
    int pub = 0;
    int rnd = 0;
    for (int i = 0; i < g_nseen; i++) {
        if (g_seen[i].type == 0) {
            pub++;
        } else {
            rnd++;
        }
    }
    printf("LE scan (%d s): %d advertising reports, %d different addresses (%d public, %d random)\n", seconds,
           g_reports, g_nseen, pub, rnd);
    if (list) {
        list_seen("le");
    }
    return g_reports > 0 ? 0 : -1;
}

/* Reports whatever the controller sends on its own: with in-band sleep it announces going to
 * sleep with the byte 0xFE; without it the line must stay silent. */
static void do_idle(int fd, int seconds)
{
    long long deadline = now_ms() + seconds * 1000LL;
    int bytes = 0;
    for (;;) {
        long long left = deadline - now_ms();
        if (left <= 0) {
            break;
        }
        uint8_t b;
        int r = uart_read_exact(fd, &b, 1, (int)left);
        if (r < 0) {
            break;
        }
        if (r > 0) {
            LOGI("idle: controller sent 0x%02x", b);
            bytes++;
        }
    }
    printf("idle %d s: %d unsolicited bytes from the controller\n", seconds, bytes);
}

static int parse_addr(const char *s, uint8_t addr[6])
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

static int cmd_mac(void)
{
    static const char *const names[2] = { "WLAN", "Bluetooth" };
    for (uint32_t dev = 0; dev < 2; dev++) {
        uint8_t raw[6];
        if (qmi_dms_get_mac_raw(dev, raw, 2000) == 0) {
            printf("modem NV, %s (bytes as sent): %02x %02x %02x %02x %02x %02x\n", names[dev], raw[0], raw[1],
                   raw[2], raw[3], raw[4], raw[5]);
        } else {
            printf("modem NV, %s: not available\n", names[dev]);
        }
    }
    uint8_t addr[6];
    char source[96];
    char s[18];
    if (bdaddr_get(addr, source, sizeof(source)) != 0) {
        printf("no address\n");
        return 1;
    }
    bdaddr_str(addr, s);
    printf("Bluetooth address to program: %s  [%s]\n", s, source);
    /* what the same phone gets when the modem does not answer, and with no cached copy either */
    if (bdaddr_get_from(BDADDR_NO_MODEM, addr, source, sizeof(source)) == 0) {
        bdaddr_str(addr, s);
        printf("  without the modem:           %s  [%s]\n", s, source);
    }
    if (bdaddr_get_from(BDADDR_NO_MODEM | BDADDR_NO_CACHE, addr, source, sizeof(source)) == 0) {
        bdaddr_str(addr, s);
        printf("  without modem and cache:     %s  [%s]\n", s, source);
    }
    return 0;
}

static int cmd_probe(void)
{
    struct wcn_info info;
    if (wcn_probe(&info) != 0) {
        printf("probe: FAILED\n");
        return 1;
    }
    printf("probe: product 0x%08x soc 0x%08x rom 0x%04x patch 0x%04x soc_ver 0x%08x\n", info.product_id, info.soc_id,
           info.rom_ver, info.patch_ver, info.soc_ver);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) {
        fprintf(stderr, "usage: %s mac | probe | run [--addr A | --nvm-addr] [--ibs] [--idle S] [--inquiry N] "
                        "[--lescan S] [--list] [--trace] [--debug]\n", argv[0]);
        return 2;
    }
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--debug") == 0) {
            g_debug = 1;
        } else if (strcmp(argv[i], "--trace") == 0) {
            g_debug = 1;
            g_bt_trace = 1;
        }
    }
    if (strcmp(argv[1], "mac") == 0) {
        return cmd_mac();
    }
    if (strcmp(argv[1], "probe") == 0) {
        return cmd_probe();
    }
    if (strcmp(argv[1], "run") != 0) {
        fprintf(stderr, "unknown command %s\n", argv[1]);
        return 2;
    }

    uint8_t addr[6];
    char source[96] = "";
    int have_addr = 0;
    int nvm_addr = 0;
    int ibs = 0;
    int nvm_bt_only = 0;
    int nvm_per_tag = 0;
    int idle = 0;
    int inquiry = 0;
    int lescan = 0;
    int list = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--addr") == 0 && i + 1 < argc) {
            if (parse_addr(argv[++i], addr) != 0) {
                fprintf(stderr, "bad address\n");
                return 2;
            }
            have_addr = 1;
            snprintf(source, sizeof(source), "command line");
        } else if (strcmp(argv[i], "--nvm-addr") == 0) {
            nvm_addr = 1;
        } else if (strcmp(argv[i], "--ibs") == 0) {
            ibs = 1;
        } else if (strcmp(argv[i], "--nvm-bt-only") == 0) {
            nvm_bt_only = 1;
        } else if (strcmp(argv[i], "--nvm-per-tag") == 0) {
            nvm_bt_only = 1;
            nvm_per_tag = 1;
        } else if (strcmp(argv[i], "--idle") == 0 && i + 1 < argc) {
            idle = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--inquiry") == 0 && i + 1 < argc) {
            inquiry = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--lescan") == 0 && i + 1 < argc) {
            lescan = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--list") == 0) {
            list = 1;
        } else if (strcmp(argv[i], "--debug") != 0 && strcmp(argv[i], "--trace") != 0) {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!have_addr && !nvm_addr) {
        if (bdaddr_get(addr, source, sizeof(source)) != 0) {
            return 1;
        }
        have_addr = 1;
    }

    struct wcn_cfg cfg = { .bdaddr = have_addr ? addr : NULL, .bdaddr_source = source, .ibs = ibs,
                           .nvm_bt_only = nvm_bt_only, .nvm_per_tag = nvm_per_tag };
    struct wcn_info info;
    int fd = wcn_bringup(&cfg, &info);
    if (fd < 0) {
        printf("bring-up: FAILED\n");
        return 1;
    }
    char want[18];
    char got[18];
    bdaddr_str(info.bdaddr, want);
    bdaddr_str(info.ctrl_bdaddr, got);
    printf("bring-up: ok in %d ms\n", info.ms_total);
    printf("  controller: product 0x%08x soc 0x%08x rom 0x%04x patch 0x%04x\n", info.product_id, info.soc_id,
           info.rom_ver, info.patch_ver);
    printf("  rampatch:   %s\n", info.rampatch);
    printf("  nvm:        %s (controller's result 0x%02x)\n", info.nvm, info.nvm_status);
    printf("  uart:       %u baud\n", info.baud);
    printf("  address programmed:     %s  [%s]\n", want, have_addr ? source : "NVM file default");
    printf("  HCI_Read_BD_ADDR says:  %s\n", got);

    int rc = 0;
    uint8_t ret[64];
    if (hci_cmd_status(fd, 0x1001, NULL, 0, ret, sizeof(ret), 1000) == 0) {
        printf("  local version: HCI %u rev 0x%04x, LMP %u sub 0x%04x, manufacturer %u\n", ret[1], ret[2] | (ret[3] << 8),
               ret[4], ret[7] | (ret[8] << 8), ret[5] | (ret[6] << 8));
    } else {
        rc = 1;
    }
    if (idle > 0) {
        do_idle(fd, idle);
        /* still answering afterwards? */
        if (hci_cmd_status(fd, 0x1009, NULL, 0, ret, sizeof(ret), 1000) != 0) {
            printf("  controller does not answer after the idle time\n");
            rc = 1;
        } else {
            printf("  controller still answers after the idle time\n");
        }
    }
    if (inquiry > 0 && do_inquiry(fd, inquiry, list) != 0) {
        rc = 1;
    }
    if (lescan > 0 && do_lescan(fd, lescan, list) != 0) {
        rc = 1;
    }
    wcn_shutdown(fd);
    printf("shut down\n");
    return rc;
}
