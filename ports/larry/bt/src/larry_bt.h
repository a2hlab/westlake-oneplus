/*
 * Bluetooth bring-up for the OnePlus Nord N30 5G ("larry", SM6375 + WCN3988) under OpenHarmony.
 *
 * The WCN3988's Bluetooth core sits on the UART /dev/ttyHS0 and is powered through the phone's
 * stock kernel module btpower (/dev/btpower).  Nothing in the kernel drives it (the device tree
 * has the btpower platform device, no serdev node), so user space does what Android's vendor HAL
 * does: power, the two "power pulses", version request, baud-rate change, rampatch and NVM
 * download, reset.  These sources are shared by the OpenHarmony vendor library
 * (libbt_vendor.z.so, bt_vendor_larry.c) and the test tool (larry-bttool.c).
 */
#ifndef LARRY_BT_H
#define LARRY_BT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- logging: the library logs to hilog, the tool to stderr ---- */
enum { BT_LOG_DEBUG, BT_LOG_INFO, BT_LOG_ERROR };
void bt_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGD(...) bt_log(BT_LOG_DEBUG, __VA_ARGS__)
#define LOGI(...) bt_log(BT_LOG_INFO, __VA_ARGS__)
#define LOGE(...) bt_log(BT_LOG_ERROR, __VA_ARGS__)
extern int g_bt_trace;   /* 1: log every HCI packet of the bring-up (hex) */

/* ---- UART (uart.c) ---- */
#define BT_UART_DEV "/dev/ttyHS0"
int  uart_open(const char *dev);                 /* opens and votes the UART's clocks on */
void uart_close(int fd);
int  uart_config(int fd, unsigned baud, int hw_flow);
int  uart_rts(int fd, int on);                   /* 0: tell the controller not to send */
int  uart_drain(int fd);
void uart_flush(int fd);
int  uart_write_all(int fd, const uint8_t *buf, size_t len);
/* reads exactly len bytes; returns len, 0 on timeout (nothing or a partial read), -1 on error */
int  uart_read_exact(int fd, uint8_t *buf, size_t len, int timeout_ms);
int  uart_clock_vote(int fd, int on);

/* ---- HCI over H4 during bring-up and in the tool (hci.c) ---- */
enum { H4_CMD = 1, H4_ACL = 2, H4_SCO = 3, H4_EVT = 4, H4_ISO = 5 };
/* Reads one H4 packet; *type gets the packet type, buf the packet without the type byte.
 * Returns its length, 0 on timeout, -1 on error.  Bytes that are no packet type are skipped. */
int hci_read_packet(int fd, uint8_t *type, uint8_t *buf, size_t cap, int timeout_ms);
int hci_send_cmd(int fd, uint16_t opcode, const uint8_t *params, uint8_t plen);
/* Waits for the Command Complete of opcode; copies its return parameters (status first).
 * Returns their length, 0 on timeout, -1 on error.  Other packets are passed to sink (may be NULL). */
typedef void (*hci_sink_t)(uint8_t type, const uint8_t *pkt, int len, void *ctx);
int hci_wait_cc(int fd, uint16_t opcode, uint8_t *ret, size_t cap, int timeout_ms, hci_sink_t sink, void *ctx);
/* command + Command Complete; returns the status byte (0 = success), -1 on timeout/error */
int hci_cmd_status(int fd, uint16_t opcode, const uint8_t *params, uint8_t plen, uint8_t *ret, size_t cap,
                   int timeout_ms);

/* ---- chip (wcn3988.c) ---- */
struct wcn_info {
    uint32_t product_id;
    uint16_t patch_ver;
    uint16_t rom_ver;
    uint32_t soc_id;
    uint32_t soc_ver;           /* (soc_id << 16) | rom_ver, as the kernel's btqca computes it */
    unsigned baud;              /* operating baud rate */
    uint8_t  bdaddr[6];         /* address programmed, most significant byte first */
    char     bdaddr_source[96];
    uint8_t  ctrl_bdaddr[6];    /* address the controller reports after the download */
    char     rampatch[160];
    char     nvm[160];
    int      nvm_status;        /* the controller's result code for the NVM download */
    int      ms_total;
};

struct wcn_cfg {
    const uint8_t *bdaddr;      /* MSB first; NULL: leave the NVM file's default address */
    const char *bdaddr_source;
    int ibs;                    /* 1: leave in-band sleep and deep sleep enabled in the NVM */
    int nvm_bt_only;            /* 1: send only the Bluetooth tags of a Bluetooth+FM NVM file */
    int nvm_per_tag;            /* diagnosis (tool only): with nvm_bt_only, one download per tag */
};

int  wcn_power(int on);                                        /* /dev/btpower regulators */
int  wcn_probe(struct wcn_info *info);                         /* power, read the version, power off */
int  wcn_bringup(const struct wcn_cfg *cfg, struct wcn_info *info);  /* returns the UART fd, -1 on failure */
void wcn_shutdown(int fd);                                     /* power-off pulse, close, regulators off */

/* ---- controller address (bdaddr.c, qmi_dms.c) ---- */
/* QMI DMS_GET_MAC_ADDRESS over QRTR: device 0 = WLAN, 1 = Bluetooth; the six bytes exactly as the
 * modem sends them.  -1 if the modem's DMS service is not there or has no address. */
int qmi_dms_get_mac_raw(uint32_t device, uint8_t mac[6], int timeout_ms);
/* The phone's Bluetooth address from the modem's NV (what the stock HAL uses), MSB first. */
int qmi_dms_get_bt_mac(uint8_t addr[6], int timeout_ms);
/* Policy: modem NV, else the copy cached from an earlier read, else an address derived from the
 * phone's serial number (locally administered).  source gets a description for the log. */
#define BT_ADDR_CACHE "/data/vendor/bluetooth/bdaddr.modem"
int bdaddr_get(uint8_t addr[6], char *source, size_t source_len);
/* the same with some sources left out (diagnostics: larry-bttool mac) */
#define BDADDR_NO_MODEM 1
#define BDADDR_NO_CACHE 2
int bdaddr_get_from(unsigned skip, uint8_t addr[6], char *source, size_t source_len);
void bdaddr_str(const uint8_t addr[6], char out[18]);

#ifdef __cplusplus
}
#endif
#endif
