/*
 * libbt_vendor.z.so for CMF Phone 1 ("tetris", MediaTek MT6878 Connac2 on /dev/stpbt).
 *
 * Opening /dev/stpbt powers on the MT6878 Connac2 Bluetooth core inside bt_drv_6878.ko
 * and exposes an H4 HCI transport directly. Before handing the fd to OpenHarmony's
 * blue_host, we issue HCI_Reset, program the factory BD_ADDR read from the read-only
 * nvdata copy (/vendor/android/system/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr) via
 * MediaTek's Write_BD_ADDR (0xFC1A) vendor command if present, and reset cleanly.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "bt_vendor_abi.h"

extern int HiLogPrint(int type, int level, unsigned int domain, const char *tag, const char *fmt, ...);
#define HILOG_CORE   3
#define HILOG_INFO   4
#define HILOG_ERROR  6
#define HILOG_DOMAIN 0xD000105u
#define HILOG_TAG    "bt_vendor_tetris"

#define STPBT_DEV "/dev/stpbt"
#define NVDATA_BT_ADDR "/vendor/android/system/mnt/vendor/nvdata/APCFG/APRDEB/BT_Addr"
#define INIT_REPORT_DELAY_MS 500

static void log_msg(int prio, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    HiLogPrint(HILOG_CORE, prio, HILOG_DOMAIN, HILOG_TAG, "%{public}s", buf);
}

#define LOGI(...) log_msg(HILOG_INFO, __VA_ARGS__)
#define LOGE(...) log_msg(HILOG_ERROR, __VA_ARGS__)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static const BtVendorCallbacksT *g_cb = NULL;
static int g_fd = -1;
static pthread_t g_init_thread;
static int g_init_running = 0;
static int g_init_cancel = 0;

static int hci_exchange(int fd, const uint8_t *cmd, size_t len, uint8_t *rsp, size_t rsz)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = write(fd, cmd + sent, len - sent);
        if (w < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                usleep(2000);
                continue;
            }
            return -1;
        }
        sent += (size_t)w;
    }

    uint16_t want_opcode = (uint16_t)cmd[1] | ((uint16_t)cmd[2] << 8);
    for (int tries = 0; tries < 20; tries++) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int pr = poll(&p, 1, 200);
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) {
                continue;
            }
            return -1;
        }
        ssize_t r = read(fd, rsp, rsz);
        if (r < 7) {
            continue;
        }
        /* H4 event (0x04), Command Complete (0x0E) */
        if (rsp[0] == 0x04 && rsp[1] == 0x0e) {
            uint16_t got_opcode = (uint16_t)rsp[4] | ((uint16_t)rsp[5] << 8);
            if (got_opcode == want_opcode) {
                return (int)r;
            }
        }
    }
    return -1;
}

static int read_factory_bdaddr(uint8_t out_le[6])
{
    int fd = open(NVDATA_BT_ADDR, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    uint8_t raw[6];
    ssize_t n = read(fd, raw, sizeof(raw));
    close(fd);
    if (n != 6) {
        return -1;
    }
    int all0 = 1, allff = 1;
    for (int i = 0; i < 6; i++) {
        if (raw[i] != 0x00) all0 = 0;
        if (raw[i] != 0xff) allff = 0;
    }
    if (all0 || allff) {
        return -1;
    }
    /* MediaTek BT_Addr stores BD_ADDR in big-endian NAP..LAP; HCI Write_BD_ADDR expects LAP..NAP. */
    for (int i = 0; i < 6; i++) {
        out_le[i] = raw[5 - i];
    }
    return 0;
}

static void close_controller_locked(void)
{
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
}

static int open_controller_locked(void)
{
    close_controller_locked();

    int fd = open(STPBT_DEV, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        LOGE("open %s failed: %s (errno=%d)", STPBT_DEV, strerror(errno), errno);
        return -1;
    }

    uint8_t rsp[64];
    const uint8_t hci_reset[] = { 0x01, 0x03, 0x0c, 0x00 };
    if (hci_exchange(fd, hci_reset, sizeof(hci_reset), rsp, sizeof(rsp)) < 7 || rsp[6] != 0x00) {
        LOGE("initial HCI_Reset on %s failed", STPBT_DEV);
        close(fd);
        return -1;
    }

    uint8_t bdaddr_le[6];
    if (read_factory_bdaddr(bdaddr_le) == 0) {
        uint8_t write_bd[10] = {
            0x01, 0x1a, 0xfc, 0x06,
            bdaddr_le[0], bdaddr_le[1], bdaddr_le[2],
            bdaddr_le[3], bdaddr_le[4], bdaddr_le[5],
        };
        if (hci_exchange(fd, write_bd, sizeof(write_bd), rsp, sizeof(rsp)) >= 7 && rsp[6] == 0x00) {
            LOGI("programmed factory BD_ADDR via 0xFC1A");
        } else {
            LOGI("0xFC1A Write_BD_ADDR declined; keeping controller address");
        }
        (void)hci_exchange(fd, hci_reset, sizeof(hci_reset), rsp, sizeof(rsp));
    }

    g_fd = fd;
    LOGI("MT6878 Connac2 Bluetooth ready on %s (fd=%d)", STPBT_DEV, g_fd);
    return 0;
}

struct init_report {
    const BtVendorCallbacksT *cb;
    BtOpResultT result;
};
static struct init_report g_report;

static void *init_done_thread(void *arg)
{
    const struct init_report *r = (const struct init_report *)arg;
    for (int waited = 0; waited < INIT_REPORT_DELAY_MS; waited += 10) {
        if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
            return NULL;
        }
        usleep(10 * 1000);
    }
    if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
        return NULL;
    }
    r->cb->initCb(r->result);
    return NULL;
}

static void join_init_thread_locked(void)
{
    if (g_init_running) {
        __atomic_store_n(&g_init_cancel, 1, __ATOMIC_SEQ_CST);
        pthread_join(g_init_thread, NULL);
        g_init_running = 0;
        __atomic_store_n(&g_init_cancel, 0, __ATOMIC_SEQ_CST);
    }
}

static int vendor_init(const BtVendorCallbacksT *cb, unsigned char *local_bdaddr)
{
    (void)local_bdaddr;
    if (cb == NULL) {
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    g_cb = cb;
    pthread_mutex_unlock(&g_lock);
    LOGI("init");
    return 0;
}

static int vendor_op(BtOpcodeT opcode, void *param)
{
    int rc = 0;
    switch (opcode) {
        case BT_OP_POWER_ON:
            pthread_mutex_lock(&g_lock);
            rc = open_controller_locked();
            pthread_mutex_unlock(&g_lock);
            break;

        case BT_OP_POWER_OFF:
            pthread_mutex_lock(&g_lock);
            join_init_thread_locked();
            close_controller_locked();
            pthread_mutex_unlock(&g_lock);
            LOGI("power off");
            break;

        case BT_OP_HCI_CHANNEL_OPEN: {
            int *channels = (int *)param;
            pthread_mutex_lock(&g_lock);
            if (channels == NULL || g_fd < 0) {
                rc = -1;
            } else {
                for (int i = 0; i < HCI_MAX_CHANNEL; i++) {
                    channels[i] = g_fd;
                }
                rc = 1;
            }
            pthread_mutex_unlock(&g_lock);
            break;
        }

        case BT_OP_HCI_CHANNEL_CLOSE:
            pthread_mutex_lock(&g_lock);
            join_init_thread_locked();
            close_controller_locked();
            pthread_mutex_unlock(&g_lock);
            LOGI("channel closed");
            break;

        case BT_OP_INIT:
            pthread_mutex_lock(&g_lock);
            join_init_thread_locked();
            if (g_cb == NULL || g_cb->initCb == NULL) {
                rc = -1;
            } else {
                g_report.cb = g_cb;
                g_report.result = g_fd >= 0 ? BTC_OP_RESULT_SUCCESS : BTC_OP_RESULT_FAIL;
                if (pthread_create(&g_init_thread, NULL, init_done_thread, &g_report) == 0) {
                    g_init_running = 1;
                } else {
                    LOGE("pthread_create init_done_thread failed");
                    rc = -1;
                }
            }
            pthread_mutex_unlock(&g_lock);
            break;

        case BT_OP_GET_LPM_TIMER:
            if (param != NULL) {
                *(uint32_t *)param = 5000;
            }
            break;

        case BT_OP_LPM_ENABLE:
        case BT_OP_LPM_DISABLE:
        case BT_OP_WAKEUP_LOCK:
        case BT_OP_WAKEUP_UNLOCK:
        case BT_OP_EVENT_CALLBACK:
            break;

        default:
            rc = -1;
            break;
    }
    return rc;
}

static void vendor_close(void)
{
    pthread_mutex_lock(&g_lock);
    join_init_thread_locked();
    close_controller_locked();
    g_cb = NULL;
    pthread_mutex_unlock(&g_lock);
    LOGI("closed");
}

__attribute__((visibility("default")))
const BtVendorInterfaceT BLUETOOTH_VENDOR_LIB_INTERFACE = {
    .size = sizeof(BtVendorInterfaceT),
    .init = vendor_init,
    .op = vendor_op,
    .close = vendor_close,
};
