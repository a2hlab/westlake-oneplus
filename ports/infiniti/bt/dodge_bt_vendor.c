/*
 * libbt_vendor.z.so for OnePlus 13 (dodge / SM8750 / WCN7851 FastConnect 7900).
 *
 * Implements OpenHarmony 7.0's BLUETOOTH_VENDOR_LIB_INTERFACE consumed by
 * blue_host (libbluetooth_hci_hdi_driver.z.so). Connects to dodge-btd over
 * /dev/dodge_bt.sock during BT_OP_POWER_ON and hands the connected H4 stream
 * socket directly to blue_host via BT_OP_HCI_CHANNEL_OPEN.
 *
 * When Bluetooth is turned off, closing the socket tells dodge-btd to power
 * down the WCN7851 BT core cleanly.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "dodge_bt_proto.h"

/* OpenHarmony 7.0 BLUETOOTH_VENDOR_LIB_INTERFACE ABI */
typedef enum {
    HCI_CMD,
    HCI_EVT,
    HCI_ACL_OUT,
    HCI_ACL_IN,
    HCI_MAX_CHANNEL
} hci_channels_t;

typedef enum {
    BTC_OP_RESULT_SUCCESS,
    BTC_OP_RESULT_FAIL,
} BtOpResultT;

typedef enum {
    BT_OP_POWER_ON,
    BT_OP_POWER_OFF,
    BT_OP_HCI_CHANNEL_OPEN,
    BT_OP_HCI_CHANNEL_CLOSE,
    BT_OP_INIT,
    BT_OP_GET_LPM_TIMER,
    BT_OP_LPM_ENABLE,
    BT_OP_LPM_DISABLE,
    BT_OP_WAKEUP_LOCK,
    BT_OP_WAKEUP_UNLOCK,
    BT_OP_EVENT_CALLBACK
} BtOpcodeT;

typedef void   (*InitCallback)(BtOpResultT result);
typedef void  *(*MallocCallback)(int size);
typedef void   (*FreeCallback)(void *buf);
typedef size_t (*CmdXmitCallback)(uint16_t opcode, void *buf);

typedef struct {
    size_t          size;
    InitCallback    initCb;
    MallocCallback  alloc;
    FreeCallback    dealloc;
    CmdXmitCallback xmitCb;
} BtVendorCallbacksT;

typedef struct {
    size_t size;
    int  (*init)(const BtVendorCallbacksT *cb, unsigned char *localBdaddr);
    int  (*op)(BtOpcodeT opcode, void *param);
    void (*close)(void);
} BtVendorInterfaceT;

#include <hilog/log.h>

#define HILOG_DOMAIN 0xD000105u
#define HILOG_TAG    "dodge_bt_vendor"

static void blog(LogLevel level, const char *fmt, ...) {
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    OH_LOG_Print(LOG_APP, level, HILOG_DOMAIN, HILOG_TAG, "%{public}s", msg);
}

/*
 * Delay before invoking initCb(BTC_OP_RESULT_SUCCESS) after BT_OP_INIT.
 *
 * OpenHarmony's bluetooth_service (HciInitHal) arms a 5 s init timer ONLY
 * after Init() returns; firing initCb synchronously before Init() returns
 * leaves the timer uncanceled and kills bluetooth_service with SIGTERM 5 s
 * later. Waiting 500 ms ensures Init() has returned and the timer is armed.
 */
#define INIT_REPORT_DELAY_MS 500

static pthread_mutex_t           g_lock = PTHREAD_MUTEX_INITIALIZER;
static const BtVendorCallbacksT *g_cb = NULL;
static int                       g_sock_fd = -1;
static pthread_t                 g_init_thread;
static int                       g_init_thread_running = 0;
static int                       g_init_cancel = 0;

struct init_report {
    const BtVendorCallbacksT *cb;
    BtOpResultT               result;
};
static struct init_report g_init_report;

static int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t r = recv(fd, p, len, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

static void join_init_thread_locked(void) {
    if (g_init_thread_running) {
        __atomic_store_n(&g_init_cancel, 1, __ATOMIC_SEQ_CST);
        pthread_join(g_init_thread, NULL);
        g_init_thread_running = 0;
        __atomic_store_n(&g_init_cancel, 0, __ATOMIC_SEQ_CST);
    }
}

static void close_session_locked(void) {
    if (g_sock_fd >= 0) {
        close(g_sock_fd);
        g_sock_fd = -1;
    }
}

static int open_session_locked(void) {
    close_session_locked();

    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, DODGE_BT_SOCK_PATH, sizeof(sa.sun_path) - 1);

    int fd = -1;
    for (int attempt = 0; attempt < 30; attempt++) {
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            blog(LOG_ERROR, "socket() failed: %s", strerror(errno));
            return -1;
        }
        if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) == 0) {
            break;
        }
        int err = errno;
        close(fd);
        fd = -1;
        if (attempt == 29) {
            blog(LOG_ERROR, "connect(%s) failed: %s", DODGE_BT_SOCK_PATH, strerror(err));
            return -1;
        }
        usleep(100000);
    }

    struct timeval tv;
    tv.tv_sec = 20;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct dodge_bt_open_req req;
    memset(&req, 0, sizeof(req));
    req.magic = DODGE_BT_MAGIC;
    req.has_bdaddr = 0; /* let dodge-btd derive deterministic serial-based MAC */

    struct dodge_bt_open_rsp rsp;
    rsp.status = -1;

    if (send_all(fd, &req, sizeof(req)) != 0 || recv_all(fd, &rsp, sizeof(rsp)) != 0 ||
        rsp.status != 0) {
        blog(LOG_ERROR, "dodge-btd open handshake failed (status=%d errno=%d)",
             rsp.status, errno);
        close(fd);
        return -1;
    }

    /* Clear timeouts for normal streaming HCI operation */
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    g_sock_fd = fd;
    blog(LOG_INFO, "WCN7851 Bluetooth powered on via dodge-btd (fd=%d)", fd);
    return 0;
}

static void *init_done_thread(void *arg) {
    const struct init_report *report = (const struct init_report *)arg;
    for (int waited = 0; waited < INIT_REPORT_DELAY_MS; waited += 10) {
        if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
            return NULL;
        }
        usleep(10000);
    }
    if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
        return NULL;
    }
    report->cb->initCb(report->result);
    return NULL;
}

static int vendor_init(const BtVendorCallbacksT *cb, unsigned char *local_bdaddr) {
    (void)local_bdaddr;
    if (!cb) return -1;
    pthread_mutex_lock(&g_lock);
    g_cb = cb;
    pthread_mutex_unlock(&g_lock);
    blog(LOG_INFO, "init");
    return 0;
}

static int vendor_op(BtOpcodeT opcode, void *param) {
    int rc = 0;
    switch (opcode) {
    case BT_OP_POWER_ON:
        pthread_mutex_lock(&g_lock);
        rc = open_session_locked();
        pthread_mutex_unlock(&g_lock);
        break;

    case BT_OP_POWER_OFF:
        pthread_mutex_lock(&g_lock);
        join_init_thread_locked();
        close_session_locked();
        pthread_mutex_unlock(&g_lock);
        blog(LOG_INFO, "power off");
        break;

    case BT_OP_HCI_CHANNEL_OPEN: {
        int *channels = (int *)param;
        pthread_mutex_lock(&g_lock);
        if (!channels || g_sock_fd < 0) {
            rc = -1;
        } else {
            for (int i = 0; i < HCI_MAX_CHANNEL; i++) {
                channels[i] = g_sock_fd;
            }
            rc = 1;
        }
        pthread_mutex_unlock(&g_lock);
        break;
    }

    case BT_OP_HCI_CHANNEL_CLOSE:
        pthread_mutex_lock(&g_lock);
        join_init_thread_locked();
        close_session_locked();
        pthread_mutex_unlock(&g_lock);
        blog(LOG_INFO, "channel closed");
        break;

    case BT_OP_INIT:
        pthread_mutex_lock(&g_lock);
        join_init_thread_locked();
        if (!g_cb || !g_cb->initCb) {
            rc = -1;
        } else {
            g_init_report.cb = g_cb;
            g_init_report.result = (g_sock_fd >= 0) ? BTC_OP_RESULT_SUCCESS : BTC_OP_RESULT_FAIL;
            if (pthread_create(&g_init_thread, NULL, init_done_thread, &g_init_report) == 0) {
                g_init_thread_running = 1;
            } else {
                blog(LOG_ERROR, "pthread_create for init_done failed");
                rc = -1;
            }
        }
        pthread_mutex_unlock(&g_lock);
        break;

    case BT_OP_GET_LPM_TIMER:
        if (param) *(uint32_t *)param = 3000u;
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

static void vendor_close(void) {
    pthread_mutex_lock(&g_lock);
    join_init_thread_locked();
    close_session_locked();
    g_cb = NULL;
    pthread_mutex_unlock(&g_lock);
    blog(LOG_INFO, "closed");
}

__attribute__((visibility("default")))
const BtVendorInterfaceT BLUETOOTH_VENDOR_LIB_INTERFACE = {
    .size  = sizeof(BtVendorInterfaceT),
    .init  = vendor_init,
    .op    = vendor_op,
    .close = vendor_close,
};
