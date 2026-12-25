/*
 * libaudio_capture_adapter.z.so for OnePlus 13 (CPH2653 / SM8750).
 *
 * Implements the 4 symbols dlsym'd by OpenHarmony 7.0's
 * libaudio_primary_impl_vendor.z.so:
 *   - AudioBindService
 *   - AudioCloseService
 *   - AudioGetAllCardInfo
 *   - AudioInterfaceLibModeCapture
 *
 * Captures 48 kHz S16_LE PCM frames over /dev/dodge_audio.sock from
 * dodge-audiod (Qualcomm AudioReach -> CODEC_DMA-LPAIF_RXTX-TX-3 ->
 * WCD939x analog mics).
 *
 * All AudioHwCaptureParam field offsets and command IDs are verified against
 * OH 7.0.0.38's stock /vendor/lib64/libaudio_capture_adapter.z.so.
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "dodge_audio_proto.h"

#define HDF_SUCCESS           0
#define HDF_FAILURE           (-1)
#define HDF_ERR_NOT_SUPPORT   (-2)
#define HDF_ERR_INVALID_PARAM (-3)

/* AudioInterfaceLibModeCapture command IDs (verified from OH 7.0.0.38 binary) */
enum {
    CMD_HW_PARAMS              = 0,
    CMD_PREPARE                = 2,
    CMD_READ                   = 4,
    CMD_START                  = 7,
    CMD_STOP                   = 8,
    CMD_MMAP_BUFFER            = 14,
    CMD_MMAP_POSITION          = 16,
    CMD_CAPTURE_OPEN           = 19,
    CMD_CAPTURE_CLOSE          = 20,

    CMD_CTL_GET_VOLUME         = 101,
    CMD_CTL_SET_VOLUME         = 102,
    CMD_CTL_GET_MUTE           = 106,
    CMD_CTL_SET_MUTE           = 107,
    CMD_CAPTURE_SET_PAUSE      = 109,
    CMD_CTL_GET_GAIN           = 111,
    CMD_CTL_SET_GAIN           = 112,
    CMD_CTL_SCENE_SELECT       = 113,
    CMD_CTL_GET_GAIN_THRESHOLD = 114,
    CMD_CTL_GET_VOL_THRESHOLD  = 115,
};

/* Verified byte offsets inside OH 7.0.0.38 struct AudioHwCaptureParam */
#define OFF_MUTE            0
#define OFF_PAUSE           1
#define OFF_VOLUME          4
#define OFF_VOL_MIN         104
#define OFF_VOL_MAX         108
#define OFF_GAIN            112
#define OFF_GAIN_MIN        116
#define OFF_GAIN_MAX        120
#define OFF_PINS            292
#define OFF_MMAP_FRAMES     17856
#define OFF_FORMAT          17888
#define OFF_SAMPLE_RATE     17892
#define OFF_CHANNELS        17896
#define OFF_CAP_BUFFER_PTR  18120
#define OFF_CAP_FRAMES      18128
#define OFF_CAP_BYTES       18136

struct oh_audio_port {
    uint32_t dir;
    uint32_t port_id;
    char    *port_name;
};

struct oh_audio_adapter_desc {
    char                 *adapter_name;
    struct oh_audio_port *ports;
    uint32_t              port_num;
    uint32_t              pad;
};

static inline uint8_t  rd_u8(const void *p, size_t off)  { return *((const uint8_t *)p + off); }
static inline void     wr_u8(void *p, size_t off, uint8_t v) { *((uint8_t *)p + off) = v; }
static inline void     wr_i32(void *p, size_t off, int32_t v) { memcpy((uint8_t *)p + off, &v, 4); }
static inline uint32_t rd_u32(const void *p, size_t off) { uint32_t v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline void     wr_u64(void *p, size_t off, uint64_t v) { memcpy((uint8_t *)p + off, &v, 8); }
static inline void     wr_i64(void *p, size_t off, int64_t v) { memcpy((uint8_t *)p + off, &v, 8); }
static inline float    rd_f32(const void *p, size_t off) { float v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline void     wr_f32(void *p, size_t off, float v) { memcpy((uint8_t *)p + off, &v, 4); }
static inline void    *rd_ptr(const void *p, size_t off) { void *v; memcpy(&v, (const uint8_t *)p + off, sizeof(v)); return v; }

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

static int connect_audiod(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, DODGE_AUDIO_SOCK_PATH, sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int rpc_simple(int fd, uint32_t cmd, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4) {
    struct dodge_audio_req req = { DODGE_AUDIO_MAGIC, cmd, a1, a2, a3, a4 };
    struct dodge_audio_rsp rsp = { -1, 0 };
    if (send_all(fd, &req, sizeof(req)) != 0) return -1;
    if (recv_all(fd, &rsp, sizeof(rsp)) != 0) return -1;
    return rsp.status;
}

#define OH_PIN_IN_MIC                   0x8000001u
#define OH_PIN_IN_HS_MIC                0x8000002u
#define OH_PIN_IN_USB_EXT               0x8000008u
#define OH_PIN_IN_BLUETOOTH_SCO_HEADSET 0x8000010u

static uint32_t pins_to_cap_route(uint32_t pins) {
    if (pins == OH_PIN_IN_USB_EXT) return DODGE_CAP_USB_MIC;
    if (pins == OH_PIN_IN_BLUETOOTH_SCO_HEADSET) return DODGE_CAP_BT_SCO_MIC;
    if (pins == OH_PIN_IN_HS_MIC) return DODGE_CAP_HEADSET_MIC;
    return DODGE_CAP_MIC;
}

struct cap_ctx {
    pthread_mutex_t mu;
    int      fd;
    int      opened;
    uint32_t route;
    uint32_t rate;
    uint32_t channels;
    uint32_t bits;
    float    volume;
    float    gain;
    uint8_t  mute;
    uint8_t  pause;
    int64_t  frames_read;
};

static struct cap_ctx g_c = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .fd = -1,
    .opened = 0,
    .route = DODGE_CAP_MIC,
    .rate = DODGE_AUDIO_RATE,
    .channels = DODGE_AUDIO_CHANNELS,
    .bits = DODGE_AUDIO_BITS,
    .volume = 100.0f,
    .gain = 1.0f,
    .mute = 0,
    .pause = 0,
    .frames_read = 0,
};

static void sync_cap_route_locked(const void *handle_data) {
    uint32_t pins = rd_u32(handle_data, OFF_PINS);
    if (pins == 0) return;
    uint32_t want = pins_to_cap_route(pins);
    if (want == g_c.route) return;
    g_c.route = want;
    if (g_c.fd >= 0) {
        (void)rpc_simple(g_c.fd, DODGE_AUD_CAP_ROUTE, g_c.route, 0, 0, 0);
    }
}

static int ensure_connected_locked(void) {
    if (g_c.fd >= 0) return 0;
    g_c.fd = connect_audiod();
    return (g_c.fd >= 0) ? 0 : -1;
}

static void drop_conn_locked(void) {
    if (g_c.fd >= 0) {
        close(g_c.fd);
        g_c.fd = -1;
    }
    g_c.opened = 0;
}

static int ensure_open_locked(void) {
    if (g_c.opened && g_c.fd >= 0) return 0;
    if (ensure_connected_locked() != 0) return -1;
    (void)rpc_simple(g_c.fd, DODGE_AUD_CAP_ROUTE, g_c.route, 0, 0, 0);
    if (rpc_simple(g_c.fd, DODGE_AUD_CAP_OPEN, g_c.rate, g_c.channels,
                   g_c.bits, DODGE_AUDIO_PERIOD_FR) != 0) {
        drop_conn_locked();
        return -1;
    }
    g_c.opened = 1;
    return 0;
}

void *AudioBindService(const char *name) {
    if (!name) return NULL;
    return calloc(1, 8);
}

void AudioCloseService(void *handle) {
    free(handle);
}

int32_t AudioGetAllCardInfo(struct oh_audio_adapter_desc **descs, int32_t *snd_card_num) {
    if (!descs || !snd_card_num) return HDF_ERR_INVALID_PARAM;

    int ready = 0;
    for (int i = 0; i < 200; i++) {
        int fd = connect_audiod();
        if (fd >= 0) {
            int ok = (rpc_simple(fd, DODGE_AUD_PING, 0, 0, 0, 0) == 0);
            close(fd);
            if (ok) {
                ready = 1;
                break;
            }
        }
        usleep(100000);
    }
    if (!ready) return HDF_FAILURE;

    struct oh_audio_adapter_desc *d = *descs;
    if (!d) {
        d = (struct oh_audio_adapter_desc *)calloc(1, sizeof(*d));
        if (!d) return -6;
        *descs = d;
    }
    *snd_card_num = 1;
    d[0].adapter_name = strdup("primary");
    d[0].port_num = 3;
    d[0].ports = (struct oh_audio_port *)calloc(3, sizeof(struct oh_audio_port));
    if (!d[0].adapter_name || !d[0].ports) return -6;

    d[0].ports[0].dir = 1; d[0].ports[0].port_id = 0; d[0].ports[0].port_name = strdup("AOP");
    d[0].ports[1].dir = 2; d[0].ports[1].port_id = 0; d[0].ports[1].port_name = strdup("AIP");
    d[0].ports[2].dir = 3; d[0].ports[2].port_id = 0; d[0].ports[2].port_name = strdup("AIOP");
    return HDF_SUCCESS;
}

int32_t AudioInterfaceLibModeCapture(void *handle, void *handle_data, int32_t cmd_id) {
    (void)handle;
    if (!handle_data) return HDF_ERR_INVALID_PARAM;

    pthread_mutex_lock(&g_c.mu);
    int32_t ret = HDF_SUCCESS;

    switch (cmd_id) {
    case CMD_CAPTURE_OPEN:
        g_c.frames_read = 0;
        g_c.pause = 0;
        sync_cap_route_locked(handle_data);
        if (ensure_connected_locked() != 0) ret = HDF_FAILURE;
        break;

    case CMD_HW_PARAMS: {
        uint32_t rate = rd_u32(handle_data, OFF_SAMPLE_RATE);
        uint32_t ch = rd_u32(handle_data, OFF_CHANNELS);
        g_c.rate = rate ? rate : DODGE_AUDIO_RATE;
        g_c.channels = (ch >= 1 && ch <= 2) ? ch : DODGE_AUDIO_CHANNELS;
        g_c.bits = 16;
        sync_cap_route_locked(handle_data);
        g_c.opened = 0;
        if (ensure_open_locked() != 0) ret = HDF_FAILURE;
        break;
    }

    case CMD_PREPARE:
    case CMD_START:
        if (ensure_open_locked() != 0) ret = HDF_FAILURE;
        break;

    case CMD_READ: {
        uint8_t *buf = (uint8_t *)rd_ptr(handle_data, OFF_CAP_BUFFER_PTR);
        if (!buf) {
            ret = HDF_ERR_INVALID_PARAM;
            break;
        }
        uint32_t frame_bytes = g_c.channels * 2u;
        uint32_t period_bytes = DODGE_AUDIO_PERIOD_FR * frame_bytes;
        if (period_bytes > 16384u) period_bytes = 16384u;

        if (ensure_open_locked() != 0) {
            ret = HDF_FAILURE;
            break;
        }
        struct dodge_audio_req req = {
            DODGE_AUDIO_MAGIC, DODGE_AUD_CAP_READ, period_bytes, 0, 0, 0
        };
        struct dodge_audio_rsp rsp = { -1, 0 };
        if (send_all(g_c.fd, &req, sizeof(req)) != 0 ||
            recv_all(g_c.fd, &rsp, sizeof(rsp)) != 0 ||
            rsp.status != 0 || rsp.payload == 0 || rsp.payload > 16384u ||
            recv_all(g_c.fd, buf, rsp.payload) != 0) {
            drop_conn_locked();
            ret = HDF_FAILURE;
            break;
        }
        if (g_c.mute) memset(buf, 0, rsp.payload);
        uint64_t frames = rsp.payload / frame_bytes;
        wr_u64(handle_data, OFF_CAP_FRAMES, frames);
        wr_u64(handle_data, OFF_CAP_BYTES, rsp.payload);
        g_c.frames_read += (int64_t)frames;
        break;
    }

    case CMD_STOP:
        if (g_c.fd >= 0 && g_c.opened) {
            if (rpc_simple(g_c.fd, DODGE_AUD_CAP_STOP, 0, 0, 0, 0) != 0)
                drop_conn_locked();
        }
        break;

    case CMD_CAPTURE_CLOSE:
        if (g_c.fd >= 0) {
            (void)rpc_simple(g_c.fd, DODGE_AUD_CAP_CLOSE, 0, 0, 0, 0);
            drop_conn_locked();
        }
        break;

    case CMD_CAPTURE_SET_PAUSE:
        g_c.pause = rd_u8(handle_data, OFF_PAUSE) ? 1 : 0;
        break;

    case CMD_MMAP_BUFFER:
        ret = HDF_FAILURE;
        break;

    case CMD_MMAP_POSITION:
        wr_i64(handle_data, OFF_MMAP_FRAMES, g_c.frames_read);
        break;

    case CMD_CTL_GET_VOL_THRESHOLD:
        wr_i32(handle_data, OFF_VOL_MIN, 0);
        wr_i32(handle_data, OFF_VOL_MAX, 100);
        break;

    case CMD_CTL_GET_VOLUME:
        wr_f32(handle_data, OFF_VOLUME, g_c.volume);
        break;

    case CMD_CTL_SET_VOLUME:
        g_c.volume = rd_f32(handle_data, OFF_VOLUME);
        break;

    case CMD_CTL_GET_MUTE:
        wr_u8(handle_data, OFF_MUTE, g_c.mute);
        break;

    case CMD_CTL_SET_MUTE:
        g_c.mute = rd_u8(handle_data, OFF_MUTE) ? 1 : 0;
        break;

    case CMD_CTL_GET_GAIN_THRESHOLD:
        wr_f32(handle_data, OFF_GAIN_MIN, 0.0f);
        wr_f32(handle_data, OFF_GAIN_MAX, 1.0f);
        break;

    case CMD_CTL_GET_GAIN:
        wr_f32(handle_data, OFF_GAIN, g_c.gain);
        break;

    case CMD_CTL_SET_GAIN:
        g_c.gain = rd_f32(handle_data, OFF_GAIN);
        break;

    case CMD_CTL_SCENE_SELECT:
        sync_cap_route_locked(handle_data);
        ret = HDF_SUCCESS;
        break;

    default:
        ret = HDF_ERR_NOT_SUPPORT;
        break;
    }

    pthread_mutex_unlock(&g_c.mu);
    return ret;
}
