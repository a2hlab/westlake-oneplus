/*
 * WCN3988 Bluetooth controller bring-up, in user space.
 *
 * The sequence is the one the kernel's hci_qca/btqca use for the WCN399x family (and the phone's
 * Android HAL: uart_transport / patch_dl_manager), which this phone's kernel cannot run itself:
 * there is no serdev node for the chip in the device tree and the UART needs clock votes from
 * user space.
 *
 *   regulators on (/dev/btpower)
 *   0xC0 at 2400 baud, flow control off     "power off pulse": the chip's Bluetooth core restarts
 *   0xFC at 115200 baud, flow control off   "power on pulse", then 100 ms for the ROM to boot
 *   version request (vendor cmd 0xFC00/0x19) -> ROM version -> which files to load
 *   baud rate change (vendor cmd 0xFC48)
 *   rampatch apbtfwXX.tlv, then NVM apnvXX.bin (vendor cmd 0xFC00/0x1E, 243-byte segments)
 *   HCI_Reset
 *
 * The NVM is patched in memory before it is sent: Bluetooth address (tag 2), UART baud rate and
 * in-band sleep (tag 17), deep sleep (tag 27).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "larry_bt.h"

/* btpower's ioctls (include/linux/btpower.h of the phone's kernel) */
#define BTPOWER_DEV          "/dev/btpower"
#define BT_CMD_PWR_CTRL      0xbfad
#define BT_CMD_CHIPSET_VERS  0xbfae

#define OP_EDL               0xfc00   /* "EDL patch" vendor command */
#define EDL_VER_REQ          0x19
#define EDL_TLV_SEGMENT      0x1e
#define OP_SET_BAUD          0xfc48
#define OP_PRE_SHUTDOWN      0xfc08
#define OP_RESET             0x0c03
#define OP_READ_BD_ADDR      0x1009
#define SEGMENT_MAX          243

#define PRODUCT_WCN3988      0x000a

/* The stock HAL runs this chip at 3.2 Mbaud and the NVM files say the same (tag 17).
 * Baud codes as in the kernel's enum qca_baudrate. */
#define OPER_BAUD            3200000u
#define OPER_BAUD_CODE       0x11

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ power */

int wcn_power(int on)
{
    /* btpower.ko is loaded by larry-bridge.sh beside the rest of the boot: wait for the node */
    int fd = -1;
    for (int i = 0; i < 50; i++) {
        fd = open(BTPOWER_DEV, O_RDWR | O_CLOEXEC);
        if (fd >= 0 || (errno != ENOENT && errno != ENODEV && errno != ENXIO)) {
            break;
        }
        msleep(100);
    }
    if (fd < 0) {
        LOGE("power: open %s: %s", BTPOWER_DEV, strerror(errno));
        return -1;
    }
    int rc = ioctl(fd, BT_CMD_PWR_CTRL, (unsigned long)(on ? 1 : 0));
    if (rc < 0) {
        LOGE("power: BT_CMD_PWR_CTRL %d: %s", on, strerror(errno));
    }
    close(fd);
    return rc < 0 ? -1 : 0;
}

static void btpower_set_version(uint32_t soc_ver)
{
    /* what the stock HAL does; the kernel's btfm_slim (Bluetooth audio over SLIMbus) reads it */
    int fd = open(BTPOWER_DEV, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    if (ioctl(fd, BT_CMD_CHIPSET_VERS, (unsigned long)soc_ver) < 0) {
        LOGD("power: BT_CMD_CHIPSET_VERS: %s", strerror(errno));
    }
    close(fd);
}

/* ------------------------------------------------------------------ pulses */

static int flow(int fd, unsigned baud, int on)
{
    if (uart_config(fd, baud, on) != 0) {
        return -1;
    }
    return uart_rts(fd, on);
}

/* A power pulse is one byte at a given baud rate that a circuit at the chip's RX pin decodes;
 * flow control must be off (the chip does not drive CTS while its Bluetooth core is down). */
static int power_pulse(int fd, unsigned baud, uint8_t byte, int wait_ms)
{
    if (flow(fd, baud, 0) != 0) {
        return -1;
    }
    uart_flush(fd);
    if (uart_write_all(fd, &byte, 1) != 0) {
        return -1;
    }
    uart_drain(fd);
    msleep(wait_ms);
    return 0;
}

/* ------------------------------------------------------------------ vendor events */

/* Waits for a vendor-specific event (0xFF) and returns its parameters; Command Complete/Status
 * events seen meanwhile are dropped (the chip sends them for some vendor commands only). */
static int wait_vse(int fd, uint8_t *out, size_t cap, int timeout_ms)
{
    uint8_t pkt[300];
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
        if (type != H4_EVT) {
            continue;
        }
        if (pkt[0] == 0xff) {
            size_t n = (size_t)len - 2;
            if (n > cap) {
                n = cap;
            }
            memcpy(out, pkt + 2, n);
            return n > 0 ? (int)n : -1;
        }
    }
}

/* Reads and drops whatever is still on its way (late Command Completes of vendor commands). */
static void drop_pending(int fd, int quiet_ms)
{
    uint8_t pkt[300];
    uint8_t type;
    while (hci_read_packet(fd, &type, pkt, sizeof(pkt), quiet_ms) > 0) {
    }
}

static int read_version(int fd, struct wcn_info *info)
{
    uint8_t req = EDL_VER_REQ;
    uint8_t ev[32];
    if (hci_send_cmd(fd, OP_EDL, &req, 1) != 0) {
        return -1;
    }
    int n = wait_vse(fd, ev, sizeof(ev), 1000);
    if (n <= 0) {
        LOGE("version: no answer from the controller");
        return -1;
    }
    /* cresp 0x00, rtype 0x02, then le32 product, le16 patch, le16 rom, le32 soc */
    if (n < 14 || ev[0] != 0x00 || ev[1] != 0x02) {
        LOGE("version: unexpected answer (%d bytes, %02x %02x)", n, ev[0], n > 1 ? ev[1] : 0);
        return -1;
    }
    info->product_id = (uint32_t)ev[2] | ((uint32_t)ev[3] << 8) | ((uint32_t)ev[4] << 16) | ((uint32_t)ev[5] << 24);
    info->patch_ver = (uint16_t)(ev[6] | (ev[7] << 8));
    info->rom_ver = (uint16_t)(ev[8] | (ev[9] << 8));
    info->soc_id = (uint32_t)ev[10] | ((uint32_t)ev[11] << 8) | ((uint32_t)ev[12] << 16) | ((uint32_t)ev[13] << 24);
    info->soc_ver = (info->soc_id << 16) | info->rom_ver;
    LOGI("controller: product 0x%08x soc 0x%08x rom 0x%04x patch 0x%04x", info->product_id, info->soc_id,
         info->rom_ver, info->patch_ver);
    return 0;
}

static int set_baud(int fd, unsigned baud, uint8_t code)
{
    /* RTS off while both ends change: the chip answers (a vendor event) at the new rate and
     * must not send it before the host is there. */
    if (flow(fd, 115200, 0) != 0) {
        return -1;
    }
    if (hci_send_cmd(fd, OP_SET_BAUD, &code, 1) != 0) {
        return -1;
    }
    uart_drain(fd);
    msleep(10);
    if (flow(fd, baud, 1) != 0) {
        return -1;
    }
    uint8_t ev[16];
    int n = wait_vse(fd, ev, sizeof(ev), 300);
    if (n <= 0) {
        LOGE("baud: no answer at %u baud", baud);
        return -1;
    }
    drop_pending(fd, 30);
    return 0;
}

/* ------------------------------------------------------------------ files */

static uint8_t *read_file(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > (4 << 20)) {
        close(fd);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)st.st_size);
    size_t got = 0;
    while (buf != NULL && got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) {
            free(buf);
            buf = NULL;
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    *len = got;
    return buf;
}

static int read_small_int(const char *path)
{
    char buf[32] = { 0 };
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    return n > 0 ? atoi(buf) : -1;
}

/* Where the phone's firmware lives under OpenHarmony: the stock partitions, mounted read-only
 * below /vendor/android by larry-mounts.sh.  /vendor/etc/bluetooth comes first so that the files
 * can be put into the vendor image instead. */
static const char *const FW_DIRS[] = {
    "/vendor/etc/bluetooth",
    "/vendor/android/vendor/bt_firmware/image",
    "/vendor/android/firmware",
    NULL,
};
static const char *const NVM_REGION_DIRS[] = {
    "/vendor/etc/bluetooth",
    "/vendor/android/odm/etc/bt",
    NULL,
};

static uint8_t *load_from(const char *const *dirs, const char *name, size_t *len, char *path, size_t path_len)
{
    for (int i = 0; dirs[i] != NULL; i++) {
        snprintf(path, path_len, "%s/%s", dirs[i], name);
        uint8_t *buf = read_file(path, len);
        if (buf != NULL) {
            return buf;
        }
    }
    path[0] = '\0';
    return NULL;
}

/* The stock HAL picks a regional NVM (transmit power tables) on the "area customized export"
 * projects 22861 and 22872: by /proc/oplusVersion/RFType 1, 6, 7 -> _in, 2 -> _eu, 3, 4 -> _na. */
static const char *nvm_region_suffix(void)
{
    int prj = read_small_int("/proc/oplusVersion/prjName");
    int rf = read_small_int("/proc/oplusVersion/RFType");
    if (prj != 22861 && prj != 22872) {
        LOGI("nvm: project %d has no regional NVM", prj);
        return NULL;
    }
    switch (rf) {
        case 1: case 6: case 7: return "_in";
        case 2: return "_eu";
        case 3: case 4: return "_na";
        default:
            LOGI("nvm: project %d RFType %d: no regional NVM", prj, rf);
            return NULL;
    }
}

/* ------------------------------------------------------------------ NVM patching */

static void patch_tags(uint8_t *set, size_t len, const struct wcn_cfg *cfg, uint8_t baud_code, struct wcn_info *info)
{
    size_t i = 0;
    while (i + 12 <= len) {
        unsigned id = (unsigned)(set[i] | (set[i + 1] << 8));
        size_t tlen = (size_t)(set[i + 2] | (set[i + 3] << 8));
        uint8_t *d = set + i + 12;
        if (i + 12 + tlen > len) {
            break;
        }
        if (id == 2 && tlen >= 6) {
            if (cfg->bdaddr != NULL) {
                /* stored least significant byte first, like the address in HCI */
                for (int k = 0; k < 6; k++) {
                    d[k] = cfg->bdaddr[5 - k];
                }
            }
            for (int k = 0; k < 6; k++) {
                info->bdaddr[k] = d[5 - k];
            }
        } else if (id == 17 && tlen >= 3) {
            uint8_t old0 = d[0];
            uint8_t old2 = d[2];
            if (cfg->ibs) {
                d[0] |= 0x80;
            } else {
                d[0] &= (uint8_t)~0x80;      /* no in-band sleep: nobody here speaks it */
            }
            d[2] = baud_code;
            LOGD("nvm: tag 17 %02x..%02x -> %02x..%02x", old0, old2, d[0], d[2]);
        } else if (id == 27 && tlen >= 1) {
            if (cfg->ibs) {
                d[0] |= 0x01;
            } else {
                d[0] &= (uint8_t)~0x01;      /* no deep sleep either */
            }
        }
        i += 12 + tlen;
    }
}

/* An NVM file is one TLV of type 2 (Bluetooth tags) or of type 4 holding a type-2 TLV and a
 * type-3 one (FM tags). */
static int patch_nvm(uint8_t *nvm, size_t len, const struct wcn_cfg *cfg, uint8_t baud_code, struct wcn_info *info)
{
    if (len < 4) {
        return -1;
    }
    unsigned type = nvm[0];
    size_t body = (size_t)(nvm[1] | (nvm[2] << 8) | (nvm[3] << 16));
    if (body > len - 4) {
        body = len - 4;
    }
    if (type == 2) {
        patch_tags(nvm + 4, body, cfg, baud_code, info);
        return 0;
    }
    if (type != 4) {
        LOGE("nvm: unknown file type %u", type);
        return -1;
    }
    size_t pos = 4;
    while (pos + 4 <= 4 + body) {
        unsigned stype = nvm[pos];
        size_t slen = (size_t)(nvm[pos + 1] | (nvm[pos + 2] << 8) | (nvm[pos + 3] << 16));
        if (pos + 4 + slen > len) {
            break;
        }
        if (stype == 2) {
            patch_tags(nvm + pos + 4, slen, cfg, baud_code, info);
        }
        pos += 4 + slen;
    }
    return 0;
}

/* ------------------------------------------------------------------ download */

/* acked: 1 = the chip answers every segment with a vendor event (NVM), 0 = only the last one
 * (rampatches whose header says download mode 3; the UART's CTS paces the rest).
 * *status gets the result code of the last segment. */
static int download(int fd, const uint8_t *data, size_t len, int acked, const char *what, int *status)
{
    size_t off = 0;
    int seg = 0;
    int trace = g_bt_trace;
    int rc = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > SEGMENT_MAX) {
            n = SEGMENT_MAX;
        }
        int last = (off + n == len);
        g_bt_trace = trace && (seg < 2 || last);     /* not a thousand segments in the log */
        uint8_t cmd[2 + SEGMENT_MAX];
        cmd[0] = EDL_TLV_SEGMENT;
        cmd[1] = (uint8_t)n;
        memcpy(cmd + 2, data + off, n);
        if (hci_send_cmd(fd, OP_EDL, cmd, (uint8_t)(n + 2)) != 0) {
            LOGE("%s: sending segment %d failed", what, seg);
            rc = -1;
            break;
        }
        if (acked || last) {
            uint8_t ev[16];
            int r = wait_vse(fd, ev, sizeof(ev), 5000);
            if (r <= 0) {
                LOGE("%s: no answer to segment %d (%zu of %zu bytes)", what, seg, off + n, len);
                rc = -1;
                break;
            }
            /* cresp 0x00, rtype 0x04 (TLV download), result */
            if (r < 3 || ev[0] != 0x00 || ev[1] != 0x04) {
                LOGE("%s: unexpected answer to segment %d (%02x %02x)", what, seg, ev[0], r > 1 ? ev[1] : 0);
                rc = -1;
                break;
            }
            *status = ev[2];
            if (ev[2] != 0x00 && !last) {
                LOGE("%s: segment %d refused, result 0x%02x", what, seg, ev[2]);
                rc = -1;
                break;
            }
        }
        off += n;
        seg++;
    }
    g_bt_trace = trace;
    if (rc == 0) {
        LOGD("%s: %zu bytes in %d segments", what, len, seg);
    }
    return rc;
}

/* ------------------------------------------------------------------ bring-up */

static int start_chip(struct wcn_info *info)
{
    int fd = uart_open(BT_UART_DEV);
    if (fd < 0) {
        return -1;
    }
    if (power_pulse(fd, 2400, 0xc0, 10) != 0 || power_pulse(fd, 115200, 0xfc, 100) != 0) {
        uart_close(fd);
        return -1;
    }
    /* reopen the port, as the kernel does: it leaves RTS/CTS in a defined state */
    uart_close(fd);
    fd = uart_open(BT_UART_DEV);
    if (fd < 0) {
        return -1;
    }
    if (flow(fd, 115200, 1) != 0) {
        uart_close(fd);
        return -1;
    }
    uart_flush(fd);
    if (read_version(fd, info) != 0) {
        uart_close(fd);
        return -1;
    }
    return fd;
}

int wcn_probe(struct wcn_info *info)
{
    int fd = -1;
    memset(info, 0, sizeof(*info));
    if (wcn_power(1) != 0) {
        return -1;
    }
    for (int attempt = 0; attempt < 2 && fd < 0; attempt++) {
        fd = start_chip(info);
    }
    wcn_shutdown(fd);
    return fd >= 0 ? 0 : -1;
}

int wcn_bringup(const struct wcn_cfg *cfg, struct wcn_info *info)
{
    long long t0 = now_ms();
    uint8_t *patch = NULL;
    uint8_t *nvm = NULL;
    size_t patch_len = 0;
    size_t nvm_len = 0;
    int fd = -1;

    memset(info, 0, sizeof(*info));
    if (cfg->bdaddr_source != NULL) {
        snprintf(info->bdaddr_source, sizeof(info->bdaddr_source), "%s", cfg->bdaddr_source);
    }
    if (wcn_power(1) != 0) {
        return -1;
    }
    for (int attempt = 0; attempt < 2 && fd < 0; attempt++) {
        fd = start_chip(info);
    }
    if (fd < 0) {
        goto fail;
    }
    if ((info->product_id & 0xffff) != PRODUCT_WCN3988) {
        LOGE("controller: product 0x%x is not a WCN3988: not loading firmware into it", info->product_id);
        goto fail;
    }
    btpower_set_version(info->soc_ver);

    /* File names by ROM version, as the mainline kernel's btqca derives it for the WCN3988:
     * ROM 0x0201 -> "11" (apbtfw11.tlv, apnv11.bin). */
    unsigned rom = ((info->rom_ver & 0xf00) >> 5) | (info->rom_ver & 0xf);
    char name[64];
    snprintf(name, sizeof(name), "apbtfw%02x.tlv", rom);
    patch = load_from(FW_DIRS, name, &patch_len, info->rampatch, sizeof(info->rampatch));
    if (patch == NULL || patch_len < 4 + 24 || patch[0] != 1) {
        LOGE("rampatch %s not found or not a rampatch", name);
        goto fail;
    }
    /* the rampatch names the chip it is for: product id at 16, ROM build at 18 */
    unsigned patch_product = (unsigned)(patch[16] | (patch[17] << 8));
    unsigned patch_rom = (unsigned)(patch[18] | (patch[19] << 8));
    if (patch_product != (info->product_id & 0xffff) || patch_rom != info->rom_ver) {
        LOGE("rampatch %s is for product 0x%04x ROM 0x%04x, the controller is product 0x%04x ROM 0x%04x",
             info->rampatch, patch_product, patch_rom, info->product_id & 0xffff, info->rom_ver);
        goto fail;
    }
    const char *region = nvm_region_suffix();
    if (region != NULL) {
        snprintf(name, sizeof(name), "apnv%02x%s.bin", rom, region);
        nvm = load_from(NVM_REGION_DIRS, name, &nvm_len, info->nvm, sizeof(info->nvm));
    }
    if (nvm == NULL) {
        snprintf(name, sizeof(name), "apnv%02x.bin", rom);
        nvm = load_from(FW_DIRS, name, &nvm_len, info->nvm, sizeof(info->nvm));
    }
    if (nvm == NULL) {
        LOGE("NVM %s not found", name);
        goto fail;
    }
    if (patch_nvm(nvm, nvm_len, cfg, OPER_BAUD_CODE, info) != 0) {
        goto fail;
    }

    if (set_baud(fd, OPER_BAUD, OPER_BAUD_CODE) != 0) {
        goto fail;
    }
    info->baud = OPER_BAUD;

    /* rampatch header: type/length (4), total (4), data length (4), format, signature,
     * download mode: 0 = every segment acked, others = only the last */
    int patch_acked = (patch[14] == 0);
    int status = 0;
    if (download(fd, patch, patch_len, patch_acked, "rampatch", &status) != 0 || status != 0) {
        LOGE("rampatch refused, result 0x%02x", status);
        goto fail;
    }
    msleep(10);
    drop_pending(fd, 20);
    const uint8_t *nvm_send = nvm;
    size_t nvm_send_len = nvm_len;
    if (cfg->nvm_bt_only && nvm[0] == 4 && nvm_len > 8 && nvm[4] == 2) {
        /* only the Bluetooth tags: the inner type-2 TLV */
        nvm_send = nvm + 4;
        nvm_send_len = 4 + (size_t)(nvm[5] | (nvm[6] << 8) | (nvm[7] << 16));
        if (nvm_send_len > nvm_len - 4) {
            nvm_send_len = nvm_len - 4;
        }
    }
#ifdef WCN_DEBUG_NVM
    if (cfg->nvm_per_tag && nvm_send[0] == 2) {
        /* diagnosis: every Bluetooth tag as a TLV of its own, to see which ones the firmware refuses */
        size_t i = 4;
        while (i + 12 <= nvm_send_len) {
            unsigned id = (unsigned)(nvm_send[i] | (nvm_send[i + 1] << 8));
            size_t tlen = (size_t)(nvm_send[i + 2] | (nvm_send[i + 3] << 8));
            uint8_t one[4 + 12 + 1024];
            if (tlen > 1024 || i + 12 + tlen > nvm_send_len) {
                break;
            }
            one[0] = 2;
            one[1] = (uint8_t)((12 + tlen) & 0xff);
            one[2] = (uint8_t)((12 + tlen) >> 8);
            one[3] = 0;
            memcpy(one + 4, nvm_send + i, 12 + tlen);
            int st = -1;
            int trace = g_bt_trace;
            g_bt_trace = 0;
            int rc = download(fd, one, 4 + 12 + tlen, 1, "nvm tag", &st);
            g_bt_trace = trace;
            LOGI("nvm: tag %u (%zu bytes): %s, result 0x%02x", id, tlen, rc == 0 ? "sent" : "FAILED", st);
            if (rc != 0) {
                goto fail;
            }
            drop_pending(fd, 5);
            i += 12 + tlen;
        }
        nvm_send_len = 0;
    }
#endif
    if (nvm_send_len > 0 && download(fd, nvm_send, nvm_send_len, 1, "nvm", &status) != 0) {
        goto fail;
    }
    info->nvm_status = status;
    if (status != 0) {
        LOGI("nvm: result 0x%02x for the last segment", status);
    }

    /* the patch and the NVM take effect with the reset */
    uint8_t ret[16];
    if (hci_cmd_status(fd, OP_RESET, NULL, 0, ret, sizeof(ret), 2000) != 0) {
        LOGE("reset after the download failed");
        goto fail;
    }
    if (hci_cmd_status(fd, OP_READ_BD_ADDR, NULL, 0, ret, sizeof(ret), 1000) != 0) {
        LOGE("reading the controller's address failed");
        goto fail;
    }
    for (int k = 0; k < 6; k++) {
        info->ctrl_bdaddr[k] = ret[6 - k];
    }
    drop_pending(fd, 20);
    free(patch);
    free(nvm);
    info->ms_total = (int)(now_ms() - t0);
    return fd;

fail:
    free(patch);
    free(nvm);
    wcn_shutdown(fd);
    return -1;
}

void wcn_shutdown(int fd)
{
    if (fd >= 0) {
        /* tell the firmware, then stop the Bluetooth core with the power-off pulse: the
         * regulators are shared with Wi-Fi and may well stay on */
        (void)hci_send_cmd(fd, OP_PRE_SHUTDOWN, NULL, 0);
        uart_drain(fd);
        msleep(10);
        (void)power_pulse(fd, 2400, 0xc0, 10);
        uart_flush(fd);
        uart_close(fd);
    }
    (void)wcn_power(0);
}
