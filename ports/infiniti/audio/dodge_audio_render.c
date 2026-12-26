/*
 * libaudio_render_adapter.z.so for OnePlus 13 (CPH2653 / SM8750).
 *
 * Implements the 4 symbols dlsym'd by OpenHarmony 7.0's
 * libaudio_primary_impl_vendor.z.so:
 *   - AudioBindService
 *   - AudioCloseService
 *   - AudioGetAllCardInfo
 *   - AudioInterfaceLibModeRender
 *
 * Streams PCM frames over /dev/dodge_audio.sock to dodge-audiod running inside
 * the read-only Android chroot (Qualcomm AudioReach -> MI2S-LPAIF-RX-SECONDARY
 * -> dual Awinic aw882xx stereo smart PAs).
 *
 * All AudioHwRenderParam field offsets and command IDs are verified against
 * OH 7.0.0.38's stock /vendor/lib64/libaudio_render_adapter.z.so.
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

/* AudioInterfaceLibModeRender command IDs (verified from OH 7.0.0.38 binary) */
enum {
    CMD_HW_PARAMS              = 0,
    CMD_PREPARE                = 1,
    CMD_WRITE                  = 3,
    CMD_START                  = 5,
    CMD_STOP                   = 6,
    CMD_MMAP_BUFFER            = 13,
    CMD_MMAP_POSITION          = 15,
    CMD_RENDER_OPEN            = 17,
    CMD_RENDER_CLOSE           = 18,

    CMD_CTL_GET_VOLUME         = 101,
    CMD_CTL_SET_VOLUME         = 102,
    CMD_CTL_GET_MUTE           = 106,
    CMD_CTL_SET_MUTE           = 107,
    CMD_RENDER_SET_PAUSE       = 108,
    CMD_CTL_GET_CHANNEL_MODE   = 109,
    CMD_CTL_SET_CHANNEL_MODE   = 110,
    CMD_CTL_SET_GAIN           = 111,
    CMD_CTL_GET_GAIN           = 112,
    CMD_CTL_SCENE_SELECT       = 113,
    CMD_CTL_GET_GAIN_THRESHOLD = 114,
    CMD_CTL_GET_VOL_THRESHOLD  = 115,
    CMD_CTL_SET_VOICE_VOLUME   = 116,
    CMD_CTL_WRITE_DEV_TURNINGS = 117,
    CMD_CTL_READ_DEV_VOICE     = 118,
    CMD_CTL_DEV_VOICE_CLOSE    = 119,
    CMD_CTL_UPDATE_ROUTER      = 120,
};

/* Verified byte offsets inside OH 7.0.0.38 struct AudioHwRenderParam */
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
#define OFF_CHANNEL_MODE    18048
#define OFF_BUFFER_PTR      18080
#define OFF_BUFFER_FRAMES   18088

/* Verified ABI of AudioPort (16 B) and AudioAdapterDescriptor (24 B) */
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
static inline int32_t  rd_i32(const void *p, size_t off) { int32_t v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline void     wr_i32(void *p, size_t off, int32_t v) { memcpy((uint8_t *)p + off, &v, 4); }
static inline uint32_t rd_u32(const void *p, size_t off) { uint32_t v; memcpy(&v, (const uint8_t *)p + off, 4); return v; }
static inline uint64_t rd_u64(const void *p, size_t off) { uint64_t v; memcpy(&v, (const uint8_t *)p + off, 8); return v; }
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

/* OHOS AudioPin bitmask values (verified from AudioPolicyParser) */
#define OH_PIN_OUT_SPEAKER        0x0001u
#define OH_PIN_OUT_HEADSET        0x0002u
#define OH_PIN_OUT_USB            0x0010u
#define OH_PIN_OUT_USB_EXT        0x0020u
#define OH_PIN_OUT_EARPIECE       0x0040u
#define OH_PIN_OUT_HEADPHONE      0x0100u
#define OH_PIN_OUT_USB_HEADSET    0x0200u
#define OH_PIN_OUT_BLUETOOTH_SCO  0x0800u

static uint32_t pins_to_play_route(uint32_t pins) {
    if (pins & (OH_PIN_OUT_USB | OH_PIN_OUT_USB_EXT | OH_PIN_OUT_USB_HEADSET))
        return DODGE_PLAY_USB;
    if (pins & OH_PIN_OUT_BLUETOOTH_SCO)
        return DODGE_PLAY_BT_SCO;
    if (pins & (OH_PIN_OUT_HEADSET | OH_PIN_OUT_HEADPHONE))
        return DODGE_PLAY_HEADSET;
    if (pins & OH_PIN_OUT_EARPIECE)
        return DODGE_PLAY_EARPIECE;
    return DODGE_PLAY_SPEAKER;
}

struct render_ctx {
    pthread_mutex_t mu;
    int      fd;
    int      opened;
    uint32_t route;
    uint32_t rate;
    uint32_t channels;
    uint32_t bits;
    float    volume;
    float    saved_volume;
    float    gain;
    uint8_t  mute;
    uint8_t  pause;
    int32_t  channel_mode;
    int64_t  frames_written;
};

static struct render_ctx g_r = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .fd = -1,
    .opened = 0,
    .route = DODGE_PLAY_SPEAKER,
    .rate = DODGE_AUDIO_RATE,
    .channels = DODGE_AUDIO_CHANNELS,
    .bits = DODGE_AUDIO_BITS,
    .volume = 100.0f,
    .saved_volume = 100.0f,
    .gain = 1.0f,
    .mute = 0,
    .pause = 0,
    .channel_mode = 0,
    .frames_written = 0,
};

static void sync_route_locked(const void *handle_data) {
    uint32_t pins = rd_u32(handle_data, OFF_PINS);
    if (pins == 0) return;
    uint32_t want = pins_to_play_route(pins);
    if (want == g_r.route) return;
    g_r.route = want;
    if (g_r.fd >= 0) {
        (void)rpc_simple(g_r.fd, DODGE_AUD_PLAY_ROUTE, g_r.route, 0, 0, 0);
    }
}

static int ensure_connected_locked(void) {
    if (g_r.fd >= 0) return 0;
    g_r.fd = connect_audiod();
    return (g_r.fd >= 0) ? 0 : -1;
}

static void drop_conn_locked(void) {
    if (g_r.fd >= 0) {
        close(g_r.fd);
        g_r.fd = -1;
    }
    g_r.opened = 0;
}

static int ensure_open_locked(void) {
    if (g_r.opened && g_r.fd >= 0) return 0;
    if (ensure_connected_locked() != 0) return -1;
    (void)rpc_simple(g_r.fd, DODGE_AUD_PLAY_ROUTE, g_r.route, 0, 0, 0);
    if (rpc_simple(g_r.fd, DODGE_AUD_PLAY_OPEN, g_r.rate, g_r.channels,
                   g_r.bits, DODGE_AUDIO_PERIOD_FR) != 0) {
        drop_conn_locked();
        return -1;
    }
    g_r.opened = 1;
    return 0;
}

static uint32_t format_to_bits(uint32_t fmt) {
    switch (fmt) {
    case 1: return 8;
    case 2: return 16;
    case 3: return 24;
    case 4: return 32;
    default: return 16;
    }
}

/* -------------------------------------------------------------------------
 * Exported OpenHarmony 7.0 Audio Adapter Symbols
 * ------------------------------------------------------------------------- */
void *AudioBindService(const char *name) {
    if (!name) return NULL;
    return calloc(1, 8);
}

void AudioCloseService(void *handle) {
    free(handle);
}

int32_t AudioGetAllCardInfo(struct oh_audio_adapter_desc **descs, int32_t *snd_card_num) {
    if (!descs || !snd_card_num) return HDF_ERR_INVALID_PARAM;

    /* Wait up to 20 s for dodge-audiod (ADSP + sun-mtp-snd-card + agm_init) */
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

int32_t AudioInterfaceLibModeRender(void *handle, void *handle_data, int32_t cmd_id) {
    (void)handle;
    if (!handle_data) return HDF_ERR_INVALID_PARAM;

    pthread_mutex_lock(&g_r.mu);
    int32_t ret = HDF_SUCCESS;

    switch (cmd_id) {
    case CMD_RENDER_OPEN:
        g_r.frames_written = 0;
        g_r.pause = 0;
        sync_route_locked(handle_data);
        if (ensure_connected_locked() != 0) ret = HDF_FAILURE;
        break;

    case CMD_HW_PARAMS: {
        uint32_t fmt = rd_u32(handle_data, OFF_FORMAT);
        uint32_t rate = rd_u32(handle_data, OFF_SAMPLE_RATE);
        uint32_t ch = rd_u32(handle_data, OFF_CHANNELS);
        g_r.bits = format_to_bits(fmt);
        g_r.rate = rate ? rate : DODGE_AUDIO_RATE;
        g_r.channels = (ch >= 1 && ch <= 2) ? ch : DODGE_AUDIO_CHANNELS;
        sync_route_locked(handle_data);
        g_r.opened = 0;
        if (ensure_open_locked() != 0) ret = HDF_FAILURE;
        break;
    }

    case CMD_PREPARE:
    case CMD_START:
        if (ensure_open_locked() != 0) ret = HDF_FAILURE;
        break;

    case CMD_WRITE: {
        const uint8_t *buf = (const uint8_t *)rd_ptr(handle_data, OFF_BUFFER_PTR);
        uint64_t frames = rd_u64(handle_data, OFF_BUFFER_FRAMES);
        if (!buf || frames == 0) break;

        size_t frame_bytes = (size_t)g_r.channels * (size_t)(g_r.bits / 8u);
        if (frame_bytes == 0) frame_bytes = 4;
        size_t total = (size_t)frames * frame_bytes;

        if (ensure_open_locked() != 0) {
            ret = HDF_FAILURE;
            break;
        }

        static uint8_t zero_buf[4096];
        size_t off = 0;
        while (off < total) {
            size_t chunk = total - off;
            if (chunk > DODGE_AUDIO_MAX_CHUNK) chunk = DODGE_AUDIO_MAX_CHUNK;
            if (g_r.mute && chunk > sizeof(zero_buf)) chunk = sizeof(zero_buf);

            struct dodge_audio_req req = {
                DODGE_AUDIO_MAGIC, DODGE_AUD_PLAY_WRITE, (uint32_t)chunk, 0, 0, 0
            };
            struct dodge_audio_rsp rsp = { -1, 0 };
            const uint8_t *src = g_r.mute ? zero_buf : (buf + off);

            if (send_all(g_r.fd, &req, sizeof(req)) != 0 ||
                send_all(g_r.fd, src, chunk) != 0 ||
                recv_all(g_r.fd, &rsp, sizeof(rsp)) != 0 ||
                rsp.status != 0) {
                drop_conn_locked();
                ret = HDF_FAILURE;
                break;
            }
            off += chunk;
        }
        if (ret == HDF_SUCCESS) g_r.frames_written += (int64_t)frames;
        break;
    }

    case CMD_STOP:
        if (g_r.fd >= 0 && g_r.opened) {
            if (rpc_simple(g_r.fd, DODGE_AUD_PLAY_STOP, 0, 0, 0, 0) != 0)
                drop_conn_locked();
        }
        break;

    case CMD_RENDER_CLOSE:
        if (g_r.fd >= 0) {
            (void)rpc_simple(g_r.fd, DODGE_AUD_PLAY_CLOSE, 0, 0, 0, 0);
            drop_conn_locked();
        }
        break;

    case CMD_RENDER_SET_PAUSE:
        g_r.pause = rd_u8(handle_data, OFF_PAUSE) ? 1 : 0;
        if (g_r.pause && g_r.fd >= 0 && g_r.opened) {
            (void)rpc_simple(g_r.fd, DODGE_AUD_PLAY_STOP, 0, 0, 0, 0);
        }
        break;

    case CMD_MMAP_BUFFER:
        ret = HDF_FAILURE;
        break;

    case CMD_MMAP_POSITION:
        wr_i64(handle_data, OFF_MMAP_FRAMES, g_r.frames_written);
        break;

    case CMD_CTL_GET_VOL_THRESHOLD:
        wr_i32(handle_data, OFF_VOL_MIN, 0);
        wr_i32(handle_data, OFF_VOL_MAX, 100);
        break;

    case CMD_CTL_GET_VOLUME:
        wr_f32(handle_data, OFF_VOLUME, g_r.volume);
        break;

    case CMD_CTL_SET_VOLUME: {
        float v = rd_f32(handle_data, OFF_VOLUME);
        if (v < 0.0f) v = 0.0f;
        if (v > 100.0f) v = 100.0f;
        g_r.volume = v;
        break;
    }

    case CMD_CTL_GET_MUTE:
        wr_u8(handle_data, OFF_MUTE, g_r.mute);
        break;

    case CMD_CTL_SET_MUTE: {
        uint8_t m = rd_u8(handle_data, OFF_MUTE) ? 1 : 0;
        if (m && !g_r.mute) {
            g_r.saved_volume = g_r.volume;
            g_r.volume = 0.0f;
        } else if (!m && g_r.mute) {
            g_r.volume = g_r.saved_volume;
        }
        g_r.mute = m;
        break;
    }

    case CMD_CTL_GET_GAIN_THRESHOLD:
        wr_f32(handle_data, OFF_GAIN_MIN, 0.0f);
        wr_f32(handle_data, OFF_GAIN_MAX, 1.0f);
        break;

    case CMD_CTL_GET_GAIN:
        wr_f32(handle_data, OFF_GAIN, g_r.gain);
        break;

    case CMD_CTL_SET_GAIN:
        g_r.gain = rd_f32(handle_data, OFF_GAIN);
        break;

    case CMD_CTL_GET_CHANNEL_MODE:
        wr_i32(handle_data, OFF_CHANNEL_MODE, g_r.channel_mode);
        break;

    case CMD_CTL_SET_CHANNEL_MODE:
        g_r.channel_mode = rd_i32(handle_data, OFF_CHANNEL_MODE);
        break;

    case CMD_CTL_SCENE_SELECT:
    case CMD_CTL_UPDATE_ROUTER:
        sync_route_locked(handle_data);
        ret = HDF_SUCCESS;
        break;

    case CMD_CTL_SET_VOICE_VOLUME:
    case CMD_CTL_WRITE_DEV_TURNINGS:
    case CMD_CTL_READ_DEV_VOICE:
    case CMD_CTL_DEV_VOICE_CLOSE:
        ret = HDF_SUCCESS;
        break;

    default:
        ret = HDF_ERR_NOT_SUPPORT;
        break;
    }

    pthread_mutex_unlock(&g_r.mu);
    return ret;
}
