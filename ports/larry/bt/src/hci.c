/*
 * Minimal HCI over H4 on the UART fd: enough for the controller's bring-up (vendor commands,
 * reset) and for the test tool's inquiry / LE scan.  The Bluetooth host itself is OpenHarmony's.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "larry_bt.h"

int g_bt_trace;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void trace(const char *dir, uint8_t type, const uint8_t *p, int len)
{
    if (!g_bt_trace) {
        return;
    }
    char hex[3 * 40 + 8];
    int n = 0;
    for (int i = 0; i < len && i < 40; i++) {
        n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x ", p[i]);
    }
    LOGI("%s %02x: %s%s(%d)", dir, type, hex, len > 40 ? "... " : "", len);
}

int hci_read_packet(int fd, uint8_t *type, uint8_t *buf, size_t cap, int timeout_ms)
{
    long long deadline = now_ms() + timeout_ms;
    for (;;) {
        long long left = deadline - now_ms();
        if (left < 0) {
            left = 0;
        }
        uint8_t t;
        int r = uart_read_exact(fd, &t, 1, (int)left);
        if (r <= 0) {
            return r;
        }
        size_t hdr;
        switch (t) {
            case H4_EVT: hdr = 2; break;   /* code, length */
            case H4_SCO: hdr = 3; break;   /* handle(2), length */
            case H4_ACL:                   /* handle(2), length(2) */
            case H4_ISO: hdr = 4; break;
            default:
                LOGD("hci: skipping byte 0x%02x (no packet type)", t);
                continue;
        }
        if (hdr > cap) {
            return -1;
        }
        /* once a packet has started the rest follows at once: a short fixed wait */
        r = uart_read_exact(fd, buf, hdr, 500);
        if (r <= 0) {
            LOGE("hci: truncated packet header (type %02x)", t);
            return -1;
        }
        size_t len;
        if (t == H4_EVT) {
            len = buf[1];
        } else if (t == H4_SCO) {
            len = buf[2];
        } else {
            len = (size_t)buf[2] | ((size_t)buf[3] << 8);
            if (t == H4_ISO) {
                len &= 0x3fff;
            }
        }
        if (hdr + len > cap) {
            LOGE("hci: packet of %zu bytes does not fit", hdr + len);
            return -1;
        }
        if (len > 0) {
            r = uart_read_exact(fd, buf + hdr, len, 1000);
            if (r <= 0) {
                LOGE("hci: truncated packet (type %02x, %zu bytes expected)", t, len);
                return -1;
            }
        }
        *type = t;
        trace("rx", t, buf, (int)(hdr + len));
        return (int)(hdr + len);
    }
}

int hci_send_cmd(int fd, uint16_t opcode, const uint8_t *params, uint8_t plen)
{
    uint8_t pkt[4 + 255];
    pkt[0] = H4_CMD;
    pkt[1] = (uint8_t)(opcode & 0xff);
    pkt[2] = (uint8_t)(opcode >> 8);
    pkt[3] = plen;
    if (plen > 0) {
        memcpy(pkt + 4, params, plen);
    }
    trace("tx", H4_CMD, pkt + 1, 3 + plen);
    return uart_write_all(fd, pkt, (size_t)4 + plen);
}

int hci_wait_cc(int fd, uint16_t opcode, uint8_t *ret, size_t cap, int timeout_ms, hci_sink_t sink, void *ctx)
{
    uint8_t pkt[1100];
    long long deadline = now_ms() + timeout_ms;
    for (;;) {
        long long left = deadline - now_ms();
        if (left <= 0) {
            return 0;
        }
        uint8_t type;
        int len = hci_read_packet(fd, &type, pkt, sizeof(pkt), (int)left);
        if (len <= 0) {
            return len;
        }
        if (type == H4_EVT && pkt[0] == 0x0e && len >= 5 && (pkt[3] | (pkt[4] << 8)) == opcode) {
            size_t n = (size_t)len - 5;   /* code, length, ncmd, opcode(2) */
            if (n > cap) {
                n = cap;
            }
            if (n > 0 && ret != NULL) {
                memcpy(ret, pkt + 5, n);
            }
            return n > 0 ? (int)n : 1;
        }
        if (type == H4_EVT && pkt[0] == 0x0f && len >= 6 && (pkt[4] | (pkt[5] << 8)) == opcode) {
            if (ret != NULL && cap > 0) {
                ret[0] = pkt[2];          /* Command Status: status only */
            }
            return 1;
        }
        if (sink != NULL) {
            sink(type, pkt, len, ctx);
        }
    }
}

int hci_cmd_status(int fd, uint16_t opcode, const uint8_t *params, uint8_t plen, uint8_t *ret, size_t cap,
                   int timeout_ms)
{
    uint8_t local[8] = { 0xff };
    if (ret == NULL) {
        ret = local;
        cap = sizeof(local);
    } else if (cap > 0) {
        ret[0] = 0xff;
    }
    if (hci_send_cmd(fd, opcode, params, plen) != 0) {
        return -1;
    }
    int n = hci_wait_cc(fd, opcode, ret, cap, timeout_ms, NULL, NULL);
    if (n <= 0) {
        LOGE("hci: no response to command 0x%04x", opcode);
        return -1;
    }
    return ret[0];
}
