/*
 * libbt_vendor.z.so for the OnePlus Nord N30 5G ("larry", WCN3988 on /dev/ttyHS0).
 *
 * OpenHarmony's HCI host (blue_host: libhci_interface_service) dlopen()s this library when
 * Bluetooth is switched on and drives it through BLUETOOTH_VENDOR_LIB_INTERFACE:
 *
 *   init()                      remember the callbacks
 *   op(BT_OP_POWER_ON)          power the chip, load its firmware, program its address
 *   op(BT_OP_HCI_CHANNEL_OPEN)  hand over the UART: from here on the host reads and writes H4
 *   op(BT_OP_INIT)              nothing left to do: report success, a little later (see below)
 *   ...
 *   op(BT_OP_HCI_CHANNEL_CLOSE) stop the chip's Bluetooth core, close the UART
 *   op(BT_OP_POWER_OFF)         regulators off
 *   close()
 *
 * Everything the controller needs happens in BT_OP_POWER_ON, on our own file descriptor, before
 * the host starts reading it: the host never sees the vendor protocol.  While Bluetooth is off
 * this library is not loaded, the UART is closed and the chip's Bluetooth core is down.
 *
 * Not done here: in-band sleep.  The controller is told (NVM tags 17 and 27) not to use it, and
 * the UART's clocks stay voted on while Bluetooth is on (see uart.c).
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "bt_vendor_abi.h"
#include "larry_bt.h"

/* libhilog.so */
extern int HiLogPrint(int type, int level, unsigned int domain, const char *tag, const char *fmt, ...);
#define HILOG_CORE   3
#define HILOG_DEBUG  3
#define HILOG_INFO   4
#define HILOG_ERROR  6
#define HILOG_DOMAIN 0xD000105u   /* the HCI host's own domain */
#define HILOG_TAG    "bt_vendor_larry"

void bt_log(int level, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    int prio = level == BT_LOG_ERROR ? HILOG_ERROR : (level == BT_LOG_INFO ? HILOG_INFO : HILOG_DEBUG);
    HiLogPrint(HILOG_CORE, prio, HILOG_DOMAIN, HILOG_TAG, "%{public}s", msg);
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static const BtVendorCallbacksT *g_cb;
static int g_fd = -1;
static int g_powered;
static pthread_t g_init_thread;
static int g_init_thread_running;
static int g_init_cancel;       /* atomic: the pending "initialised" report is no longer wanted */

/*
 * How long after BT_OP_INIT the host is told that initialisation is complete.
 *
 * The Bluetooth service (bluetooth_service, stack/src/hci/hci.c HciInitHal) calls the host's
 * Init(), and only when that call has returned does it arm a 5 s timer that waits for the
 * "initialised" callback; the callback cancels the timer only if it already exists.  A callback
 * that arrives before the timer is armed is taken as success, the timer is armed afterwards,
 * nothing ever cancels it, and 5 s later the service kills itself with SIGTERM (seen on this
 * phone: Bluetooth came up, worked for 5 s and the service was gone).  BT_OP_INIT is the last
 * thing the host does inside Init(), so the report has to wait until Init() has certainly
 * returned to the service; it also has to arrive well within the 5 s.
 */
#define INIT_REPORT_DELAY_MS 500

static void stop_controller(void)
{
    if (g_fd >= 0 || g_powered) {
        wcn_shutdown(g_fd);     /* power-off pulse, close, regulators off */
        g_fd = -1;
        g_powered = 0;
    }
}

static int power_on(void)
{
    stop_controller();          /* a previous session that was not closed */

    uint8_t addr[6];
    char source[96];
    struct wcn_cfg cfg = { 0 };
    if (bdaddr_get(addr, source, sizeof(source)) == 0) {
        cfg.bdaddr = addr;
        cfg.bdaddr_source = source;
    } else {
        LOGE("no Bluetooth address available: the controller keeps the address of its NVM file");
    }

    struct wcn_info info;
    int fd = wcn_bringup(&cfg, &info);
    if (fd < 0) {
        LOGE("controller bring-up failed");
        return -1;
    }
    char want[18];
    char got[18];
    bdaddr_str(info.bdaddr, want);
    bdaddr_str(info.ctrl_bdaddr, got);
    LOGI("WCN3988 up in %d ms: ROM 0x%04x, %s, %s (result 0x%02x), %u baud", info.ms_total, info.rom_ver,
         info.rampatch, info.nvm, info.nvm_status, info.baud);
    LOGI("address %s from %s; the controller reports %s", want, cfg.bdaddr != NULL ? source : "the NVM file", got);
    g_fd = fd;
    g_powered = 1;
    return 0;
}

struct init_report {
    const BtVendorCallbacksT *cb;
    BtOpResultT result;
};
static struct init_report g_init_report;

static void *init_done(void *arg)
{
    const struct init_report *report = arg;
    for (int waited = 0; waited < INIT_REPORT_DELAY_MS; waited += 10) {
        if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
            return NULL;
        }
        usleep(10 * 1000);
    }
    if (__atomic_load_n(&g_init_cancel, __ATOMIC_SEQ_CST)) {
        return NULL;            /* the host is closing: nobody waits for the report any more */
    }
    /* The host calls back into op() from here (BT_OP_GET_LPM_TIMER, BT_OP_LPM_ENABLE): that is
     * why this runs on a thread of its own and without g_lock. */
    report->cb->initCb(report->result);
    return NULL;
}

/* g_lock held.  Drops a report that has not been made yet and waits for one that is under way. */
static void join_init_thread(void)
{
    if (g_init_thread_running) {
        __atomic_store_n(&g_init_cancel, 1, __ATOMIC_SEQ_CST);
        pthread_join(g_init_thread, NULL);
        g_init_thread_running = 0;
        __atomic_store_n(&g_init_cancel, 0, __ATOMIC_SEQ_CST);
    }
}

static int vendor_init(const BtVendorCallbacksT *cb, unsigned char *local_bdaddr)
{
    /* local_bdaddr is the content of /data/vendor/bluetooth/btmac.txt, which the host fills with
     * random bytes when it is missing: not used, see bdaddr.c */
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
            rc = power_on();
            pthread_mutex_unlock(&g_lock);
            break;

        case BT_OP_POWER_OFF:
            pthread_mutex_lock(&g_lock);
            stop_controller();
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
                rc = 1;         /* one channel: H4 */
            }
            pthread_mutex_unlock(&g_lock);
            break;
        }

        case BT_OP_HCI_CHANNEL_CLOSE:
            /* the host has stopped its reader; the chip goes down with the channel */
            pthread_mutex_lock(&g_lock);
            join_init_thread();
            stop_controller();
            pthread_mutex_unlock(&g_lock);
            LOGI("channel closed, controller off");
            break;

        case BT_OP_INIT:
            pthread_mutex_lock(&g_lock);
            join_init_thread();
            if (g_cb == NULL || g_cb->initCb == NULL) {
                rc = -1;
            } else {
                g_init_report.cb = g_cb;
                g_init_report.result = g_fd >= 0 ? BTC_OP_RESULT_SUCCESS : BTC_OP_RESULT_FAIL;
                if (pthread_create(&g_init_thread, NULL, init_done, &g_init_report) == 0) {
                    g_init_thread_running = 1;
                } else {
                    LOGE("cannot start the thread that reports the end of initialisation");
                    rc = -1;
                }
            }
            pthread_mutex_unlock(&g_lock);
            break;

        case BT_OP_GET_LPM_TIMER:
            /* how long after the last packet the host calls BT_OP_WAKEUP_UNLOCK */
            if (param != NULL) {
                *(uint32_t *)param = 3000;
            }
            break;

        case BT_OP_LPM_ENABLE:
        case BT_OP_LPM_DISABLE:
        case BT_OP_WAKEUP_LOCK:
        case BT_OP_WAKEUP_UNLOCK:
            /* no low-power mode: the controller does not sleep and the UART stays clocked */
            break;

        case BT_OP_EVENT_CALLBACK:
            /* vendor events of the running controller: nothing to do with them */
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
    join_init_thread();
    stop_controller();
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
