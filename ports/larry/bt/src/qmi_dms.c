/*
 * The phone's factory MAC addresses, read from the modem.
 *
 * On this phone the Bluetooth (and Wi-Fi) address is not in a file: it is in the modem's NV
 * (item 447 for Bluetooth) and Android's Bluetooth HAL asks the modem for it with the QMI
 * message DMS_GET_MAC_ADDRESS.  This does the same over a QRTR socket, without libqmi: look the
 * DMS service (id 2) up at the kernel's QRTR name service, send one request, read one response.
 * It is a read; nothing in the modem changes.
 */
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "larry_bt.h"

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

/* linux/qrtr.h, spelled out so that this builds against any libc */
struct sockaddr_qrtr_ {
    unsigned short sq_family;
    uint32_t sq_node;
    uint32_t sq_port;
};
#define QRTR_PORT_CTRL_      0xfffffffeu
#define QRTR_TYPE_NEW_SERVER 4
#define QRTR_TYPE_NEW_LOOKUP 10
struct qrtr_ctrl_pkt_ {
    uint32_t cmd;
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
} __attribute__((packed));

#define QMI_SERVICE_DMS         2
#define QMI_DMS_GET_MAC_ADDRESS 0x005c
#define QMI_REQUEST             0
#define QMI_RESPONSE            2

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int wait_readable(int sock, long long deadline)
{
    long long left = deadline - now_ms();
    if (left <= 0) {
        return 0;
    }
    struct pollfd p = { .fd = sock, .events = POLLIN };
    return poll(&p, 1, (int)left) > 0;
}

/* Asks the name service for the servers of a service; returns how many were stored. */
static int lookup(int sock, uint32_t service, struct sockaddr_qrtr_ *out, int max, long long deadline)
{
    struct sockaddr_qrtr_ self;
    socklen_t len = sizeof(self);
    if (getsockname(sock, (struct sockaddr *)&self, &len) != 0) {
        LOGE("qmi: getsockname: %s", strerror(errno));
        return -1;
    }
    struct sockaddr_qrtr_ ctrl = { AF_QIPCRTR, self.sq_node, QRTR_PORT_CTRL_ };
    struct qrtr_ctrl_pkt_ pkt = { .cmd = QRTR_TYPE_NEW_LOOKUP, .service = service };
    if (sendto(sock, &pkt, sizeof(pkt), 0, (struct sockaddr *)&ctrl, sizeof(ctrl)) < 0) {
        LOGE("qmi: lookup: %s", strerror(errno));
        return -1;
    }
    int found = 0;
    while (wait_readable(sock, deadline)) {
        struct sockaddr_qrtr_ from;
        len = sizeof(from);
        ssize_t n = recvfrom(sock, &pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &len);
        if (n < 0) {
            return found;
        }
        if (from.sq_port != QRTR_PORT_CTRL_ || (size_t)n < sizeof(pkt) || pkt.cmd != QRTR_TYPE_NEW_SERVER) {
            continue;
        }
        if (pkt.service == 0 && pkt.instance == 0 && pkt.node == 0 && pkt.port == 0) {
            break;      /* end of the list */
        }
        if (pkt.service == service && found < max) {
            out[found].sq_family = AF_QIPCRTR;
            out[found].sq_node = pkt.node;
            out[found].sq_port = pkt.port;
            found++;
        }
    }
    return found;
}

/* device: 0 = WLAN, 1 = Bluetooth.  The address comes back exactly as the modem sends it. */
static int get_mac(int sock, const struct sockaddr_qrtr_ *dms, uint32_t device, uint8_t mac[6], long long deadline)
{
    static uint16_t txn;
    uint8_t req[7 + 3 + 4];
    uint16_t id = ++txn;
    req[0] = QMI_REQUEST;
    req[1] = (uint8_t)(id & 0xff);
    req[2] = (uint8_t)(id >> 8);
    req[3] = QMI_DMS_GET_MAC_ADDRESS & 0xff;
    req[4] = QMI_DMS_GET_MAC_ADDRESS >> 8;
    req[5] = 7;                       /* length of the TLVs */
    req[6] = 0;
    req[7] = 0x01;                    /* TLV 1: device, 32 bits */
    req[8] = 4;
    req[9] = 0;
    req[10] = (uint8_t)device;
    req[11] = req[12] = req[13] = 0;
    if (sendto(sock, req, sizeof(req), 0, (const struct sockaddr *)dms, sizeof(*dms)) < 0) {
        LOGE("qmi: send to DMS %u:%u: %s", dms->sq_node, dms->sq_port, strerror(errno));
        return -1;
    }
    while (wait_readable(sock, deadline)) {
        uint8_t rsp[256];
        struct sockaddr_qrtr_ from;
        socklen_t len = sizeof(from);
        ssize_t n = recvfrom(sock, rsp, sizeof(rsp), 0, (struct sockaddr *)&from, &len);
        if (n < 0) {
            return -1;
        }
        if (from.sq_node != dms->sq_node || from.sq_port != dms->sq_port || n < 7 || rsp[0] != QMI_RESPONSE ||
            (rsp[1] | (rsp[2] << 8)) != id || (rsp[3] | (rsp[4] << 8)) != QMI_DMS_GET_MAC_ADDRESS) {
            continue;
        }
        size_t end = 7 + (size_t)(rsp[5] | (rsp[6] << 8));
        if (end > (size_t)n) {
            end = (size_t)n;
        }
        int result = -1;
        int have = 0;
        for (size_t i = 7; i + 3 <= end;) {
            uint8_t type = rsp[i];
            size_t tlen = (size_t)(rsp[i + 1] | (rsp[i + 2] << 8));
            const uint8_t *v = rsp + i + 3;
            if (i + 3 + tlen > end) {
                break;
            }
            if (type == 0x02 && tlen >= 4) {              /* result, error */
                result = v[0] | (v[1] << 8);
                if (result != 0) {
                    LOGI("qmi: DMS_GET_MAC_ADDRESS(%u): error 0x%04x", device, v[2] | (v[3] << 8));
                }
            } else if (type == 0x10 && tlen == 7 && v[0] == 6) {   /* length byte, address */
                memcpy(mac, v + 1, 6);
                have = 1;
            }
            i += 3 + tlen;
        }
        return (result == 0 && have) ? 0 : -1;
    }
    LOGI("qmi: no answer from DMS %u:%u", dms->sq_node, dms->sq_port);
    return -1;
}

int qmi_dms_get_mac_raw(uint32_t device, uint8_t mac[6], int timeout_ms)
{
    long long deadline = now_ms() + timeout_ms;
    int sock = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
        LOGI("qmi: no QRTR socket: %s", strerror(errno));
        return -1;
    }
    struct sockaddr_qrtr_ dms[4];
    int n = lookup(sock, QMI_SERVICE_DMS, dms, 4, deadline);
    int rc = -1;
    if (n <= 0) {
        LOGI("qmi: the modem's DMS service is not there (modem down?)");
    }
    for (int i = 0; i < n && rc != 0; i++) {
        rc = get_mac(sock, &dms[i], device, mac, deadline);
    }
    close(sock);
    return rc;
}
