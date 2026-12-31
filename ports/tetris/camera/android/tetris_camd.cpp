/*
 * tetris-camd: CMF Phone 1 (tetris / MT6878 / Dimensity 7300) MediaTek ISP7SP
 * camera daemon for OpenHarmony 7.0.
 *
 *   tetris-camd [--uid N]... [--socket NAME]
 *
 * Runs inside the Android chroot (/vendor/android/system) with zero binder or
 * servicemanager, loads MediaTek's in-process IACameraProvider
 * (libmtkcam_hal_android_provider.so) and IIonImageBufferHeap
 * (libmtkcam_imgbuf_v2.so), and serves one OpenHarmony client at a time over
 * an abstract SOCK_SEQPACKET UNIX socket (@tetris-camd).
 *
 * Exposed cameras (hardware parity with existing OnePlus OH7 ports):
 *   0 -> Back Main (Sony IMX882)
 *   1 -> Front (GalaxyCore GC16B3C)
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>

#include <atomic>

#include "camd_proto.h"

/* ------------------------------------------------------------------ constants */

static constexpr int EXPOSED_CAMERAS = 2; /* Back Main (0) + Front (1) */
static constexpr int YUV_BUFFERS = 6;
static constexpr int JPEG_BUFFERS = 2;
static constexpr int MAX_IN_FLIGHT = 3;

enum {
    HAL_PIXEL_FORMAT_NV21                  = 0x11,
    HAL_PIXEL_FORMAT_BLOB                  = 0x21,
    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED = 0x22,
    HAL_PIXEL_FORMAT_YCbCr_420_888         = 0x23,
    HAL_DATASPACE_V0_JFIF                  = 0x8c20000,
};

enum {
    ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION       = 0x00010001u,
    ANDROID_CONTROL_AE_MODE                        = 0x00010003u,
    ANDROID_CONTROL_AE_REGIONS                     = 0x00010004u,
    ANDROID_CONTROL_AE_TARGET_FPS_RANGE            = 0x00010005u,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER          = 0x00010006u,
    ANDROID_CONTROL_AF_MODE                        = 0x00010007u,
    ANDROID_CONTROL_AF_REGIONS                     = 0x00010008u,
    ANDROID_CONTROL_AF_TRIGGER                     = 0x00010009u,
    ANDROID_CONTROL_AE_AVAILABLE_MODES             = 0x00010013u,
    ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES = 0x00010014u,
    ANDROID_CONTROL_AE_COMPENSATION_RANGE          = 0x00010015u,
    ANDROID_CONTROL_AE_COMPENSATION_STEP           = 0x00010016u,
    ANDROID_CONTROL_AF_AVAILABLE_MODES             = 0x00010017u,
    ANDROID_CONTROL_AWB_AVAILABLE_MODES            = 0x0001001bu,
    ANDROID_CONTROL_MAX_REGIONS                    = 0x0001001cu,
    ANDROID_CONTROL_AE_STATE                       = 0x0001001fu,
    ANDROID_CONTROL_AF_STATE                       = 0x00010020u,
    ANDROID_CONTROL_AWB_STATE                      = 0x00010022u,
    ANDROID_FLASH_MODE                             = 0x00040002u,
    ANDROID_FLASH_STATE                            = 0x00040005u,
    ANDROID_FLASH_INFO_AVAILABLE                   = 0x00050000u,
    ANDROID_JPEG_ORIENTATION                       = 0x00070003u,
    ANDROID_JPEG_QUALITY                           = 0x00070004u,
    ANDROID_JPEG_MAX_SIZE                          = 0x00070008u,
    ANDROID_LENS_FOCUS_DISTANCE                    = 0x00080003u,
    ANDROID_LENS_FACING                            = 0x00080005u,
    ANDROID_LENS_INFO_AVAILABLE_APERTURES          = 0x00090000u,
    ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS      = 0x00090002u,
    ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE       = 0x00090005u,
    ANDROID_SCALER_CROP_REGION                     = 0x000d0000u,
    ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM      = 0x000d0004u,
    ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS = 0x000d000au,
    ANDROID_SENSOR_EXPOSURE_TIME                   = 0x000e0000u,
    ANDROID_SENSOR_SENSITIVITY                     = 0x000e0002u,
    ANDROID_SENSOR_ORIENTATION                     = 0x000e000eu,
    ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE          = 0x000f0000u,
    ANDROID_SENSOR_INFO_SENSITIVITY_RANGE          = 0x000f0001u,
    ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE        = 0x000f0003u,
    ANDROID_SENSOR_INFO_PHYSICAL_SIZE              = 0x000f0005u,
};

enum {
    ANDROID_CONTROL_AE_MODE_ON                  = 1,
    ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH       = 2,
    ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH     = 3,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE  = 0,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START = 1,
    ANDROID_CONTROL_AF_MODE_AUTO                = 1,
    ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE  = 4,
    ANDROID_CONTROL_AF_TRIGGER_IDLE             = 0,
    ANDROID_CONTROL_AF_TRIGGER_START            = 1,
    ANDROID_FLASH_MODE_OFF                      = 0,
    ANDROID_FLASH_MODE_TORCH                    = 2,
    ANDROID_LENS_FACING_FRONT                   = 0,
    ANDROID_LENS_FACING_BACK                    = 1,
};

/* ------------------------------------------------------------------ camera_metadata ABI */

typedef struct camera_metadata camera_metadata_t;
typedef struct { int32_t numerator; int32_t denominator; } camera_metadata_rational_t;

typedef struct {
    size_t   index;
    uint32_t tag;
    uint8_t  type;
    size_t   count;
    union {
        uint8_t *u8; int32_t *i32; float *f; int64_t *i64; double *d;
        camera_metadata_rational_t *r;
    } data;
} camera_metadata_entry_t;

typedef struct {
    size_t   index;
    uint32_t tag;
    uint8_t  type;
    size_t   count;
    union {
        const uint8_t *u8; const int32_t *i32; const float *f;
        const int64_t *i64; const double *d; const camera_metadata_rational_t *r;
    } data;
} camera_metadata_ro_entry_t;

struct MetaApi {
    camera_metadata_t *(*allocate)(size_t entry_cap, size_t data_cap);
    void (*free_meta)(camera_metadata_t *m);
    int (*append)(camera_metadata_t *dst, const camera_metadata_t *src);
    int (*sort)(camera_metadata_t *m);
    size_t (*entry_count)(const camera_metadata_t *m);
    size_t (*data_count)(const camera_metadata_t *m);
    int (*find_ro)(const camera_metadata_t *m, uint32_t tag, camera_metadata_ro_entry_t *e);
    int (*find)(camera_metadata_t *m, uint32_t tag, camera_metadata_entry_t *e);
    int (*add)(camera_metadata_t *m, uint32_t tag, const void *data, size_t count);
    int (*update)(camera_metadata_t *m, size_t index, const void *data, size_t count, camera_metadata_entry_t *u);
};
static MetaApi g_meta;

/* ------------------------------------------------------------------ MediaTek mcam::android ABI */

struct cxx_string_t { uint8_t bytes[24]; };
template <typename T> struct cxx_vec_t { T *begin = nullptr; T *end = nullptr; T *cap = nullptr; };

struct cxx_sptr_t {
    void *ptr = nullptr;
    void *ctrl = nullptr;
    cxx_sptr_t() = default;
    ~cxx_sptr_t() {}
};

static void (*g_release_weak)(void *) = nullptr;

static void release_sptr(cxx_sptr_t &s) {
    if (s.ctrl) {
        auto *owners = reinterpret_cast<std::atomic<long> *>(reinterpret_cast<char *>(s.ctrl) + 8);
        if (owners->fetch_sub(1, std::memory_order_acq_rel) == 0) {
            void **vt = *reinterpret_cast<void ***>(s.ctrl);
            reinterpret_cast<void (*)(void *)>(vt[2])(s.ctrl);
            if (g_release_weak) {
                g_release_weak(s.ctrl);
            }
        }
    }
    s.ptr = nullptr;
    s.ctrl = nullptr;
}

static void make_sso_string(cxx_string_t *s, const char *txt) {
    memset(s, 0, sizeof(*s));
    size_t n = strlen(txt);
    s->bytes[0] = static_cast<uint8_t>(n << 1);
    memcpy(s->bytes + 1, txt, n);
}

struct mtk_shim_handle {
    int version;
    int numFds;
    int numInts;
    int data[8];
    uint64_t magic;
    void *raw_ptr;
    void *ctrl_ptr;
};
static constexpr uint64_t SHIM_MAGIC = 0x5445545249534341ULL;

struct alignas(8) MStream {
    int32_t id = 0;
    uint32_t streamType = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t format = 0;
    uint32_t pad0 = 0;
    uint64_t usage = 0;
    int32_t dataSpace = 0;
    uint32_t transform = 0;
    int32_t physicalCameraId = -1;
    uint32_t bufferSize = 0;
    int32_t groupId = -1;
    uint32_t pad1 = 0;
    cxx_vec_t<int32_t> sensorPixelModes;
    int64_t dynamicRangeProfile = 1;
    int64_t streamUseCase = 0;
    int32_t colorSpace = -1;
    int32_t pad2 = 0;
};
static_assert(sizeof(MStream) == 0x68, "MStream size");

struct alignas(8) MStreamConfiguration {
    cxx_vec_t<MStream> streams;
    uint32_t operationMode = 0;
    uint32_t pad0 = 0;
    const void *sessionParams = nullptr;
    uint32_t streamConfigCounter = 1;
    uint8_t multiRes = 0;
    uint8_t pad1[3] = {};
};
static_assert(sizeof(MStreamConfiguration) == 0x30, "MStreamConfiguration size");

struct alignas(8) MHalStream {
    int32_t id;
    int32_t overrideFormat;
    uint64_t producerUsage;
    uint64_t consumerUsage;
    uint32_t maxBuffers;
    int32_t overrideDataSpace;
    int32_t physicalCameraId;
    uint8_t supportOffline;
    uint8_t pad[3];
};
static_assert(sizeof(MHalStream) == 0x28, "MHalStream size");

struct MHalStreamConfiguration {
    cxx_vec_t<MHalStream> streams;
};

struct alignas(8) MStreamBuffer {
    int32_t streamId = -1;
    int32_t pad0 = 0;
    uint64_t bufferId = 0;
    const void *buffer = nullptr;
    uint32_t status = 0;
    int32_t acquireFenceFd = -1;
    int32_t releaseFenceFd = -1;
    int32_t pad1 = 0;
    void *holderPtr = nullptr;
    void *holderCtrl = nullptr;
};
static_assert(sizeof(MStreamBuffer) == 0x38, "MStreamBuffer size");

struct alignas(8) MCaptureRequest {
    uint32_t frameNumber = 0;
    uint32_t pad0 = 0;
    const void *settings = nullptr;
    MStreamBuffer inputBuffer;
    cxx_vec_t<MStreamBuffer> outputBuffers;
    cxx_vec_t<uint8_t> physSettings;
    uint32_t inputWidth = 0;
    uint32_t inputHeight = 0;
};
static_assert(sizeof(MCaptureRequest) == 0x80, "MCaptureRequest size");

struct alignas(8) MCaptureResult {
    uint32_t frameNumber;
    uint32_t pad0;
    const void *result;
    cxx_vec_t<MStreamBuffer> outputBuffers;
    MStreamBuffer inputBuffer;
    uint32_t partialResult;
    uint32_t pad1;
    cxx_vec_t<uint8_t> physMeta;
};
static_assert(sizeof(MCaptureResult) == 0x80, "MCaptureResult size");

struct alignas(8) MNotifyMsg {
    uint32_t type; /* 1=ERROR, 2=SHUTTER */
    uint32_t pad0;
    union {
        struct {
            uint32_t frameNumber;
            int32_t errorStreamId;
            uint32_t errorCode;
            uint32_t pad;
            uint64_t pad2;
        } error;
        struct {
            uint32_t frameNumber;
            uint32_t pad;
            uint64_t timestamp;
            int64_t readoutTimestamp;
        } shutter;
    } msg;
};
static_assert(sizeof(MNotifyMsg) == 0x20, "MNotifyMsg size");

/* ------------------------------------------------------------------ MediaTek HAL function handles */

struct LegacyBuf {
    uint8_t d[256];
    LegacyBuf() { memset(d, 0, sizeof(d)); }
    ~LegacyBuf() {}
};

struct MtkApi {
    LegacyBuf (*conv_legacy)(const void *img_param);
    cxx_sptr_t (*ion_create)(const char *u1, const char *u2, const void *leg, const void *param, int cont);
    bool (*lock_buf)(void *base, const char *user, int usage);
    bool (*unlock_buf)(void *base, const char *user);
    int (*get_heap_id)(const void *base, size_t plane);
    size_t (*get_stride)(const void *base, size_t plane);
    size_t (*get_size)(const void *base, size_t plane);

    cxx_sptr_t (*get_provider)(const cxx_string_t *name);
    int (*dev_get_chars)(void *dev, const camera_metadata_t **out);
    int (*dev_set_torch)(void *dev, uint32_t mode);
    int (*dev_open)(void *dev, const cxx_sptr_t *cb, cxx_sptr_t *out_sess);
    int (*sess_flush)(void *sess);
    int (*sess_close)(void *sess);
};
static MtkApi g_mtk;

static void *upcast_heap(void *raw) {
    char *vt = *reinterpret_cast<char **>(raw);
    int64_t off = *reinterpret_cast<int64_t *>(vt - 0x180);
    return reinterpret_cast<char *>(raw) + off;
}

/* ------------------------------------------------------------------ logging */

static void say(const char *fmt, ...) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    char body[400];
    char out[460];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    int n = snprintf(out, sizeof(out), "%6ld.%03ld tetris-camd: %s\n",
                     (long)t.tv_sec, (long)(t.tv_nsec / 1000000), body);
    if (n > 0) {
        size_t len = static_cast<size_t>(n) < sizeof(out) ? static_cast<size_t>(n) : sizeof(out) - 1;
        (void)write(2, out, len);
    }
}

/* ------------------------------------------------------------------ socket I/O */

static pthread_mutex_t g_send_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_client = -1;

static int send_msg(uint32_t type, uint32_t seq, int32_t status, const void *payload, size_t size, int fd) {
    struct {
        struct camd_head head;
        char payload[CAMD_MAX_PAYLOAD];
    } pkt;
    if (size > sizeof(pkt.payload)) return -1;
    pkt.head.type = type;
    pkt.head.seq = seq;
    pkt.head.status = status;
    pkt.head.size = static_cast<uint32_t>(size);
    if (size && payload) memcpy(pkt.payload, payload, size);

    struct iovec iov = { &pkt, sizeof(pkt.head) + size };
    struct msghdr msg = {};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } ctrl = {};
    if (fd >= 0) {
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = sizeof(ctrl.buf);
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof(int));
    }

    pthread_mutex_lock(&g_send_lock);
    ssize_t rc = (g_client >= 0) ? sendmsg(g_client, &msg, MSG_NOSIGNAL) : -1;
    pthread_mutex_unlock(&g_send_lock);
    return (rc == static_cast<ssize_t>(iov.iov_len)) ? 0 : -1;
}

/* ------------------------------------------------------------------ daemon state */

enum { BUF_FREE = 0, BUF_HAL = 1, BUF_CLIENT = 2 };

struct CamBuf {
    cxx_sptr_t heap;
    mtk_shim_handle handle = {};
    int fd = -1;
    int state = BUF_FREE;
    uint64_t buf_id = 0;
    uint8_t *map = nullptr;
    size_t length = 0;
};

struct CamStream {
    int id = 0;
    int kind = CAMD_YUV;
    int width = 0, height = 0;
    int count = 0;
    uint32_t jpeg_buf_sz = 0;
    CamBuf bufs[CAMD_MAX_SLOTS];
    camd_buffer layout = {};
};

struct FrameTrack {
    uint32_t frame = 0;
    int remaining = 0;
    int64_t shutter_ns = 0;
    bool is_still = false;
    int still_stream = -1;
};

static cxx_sptr_t g_prov;
static cxx_sptr_t g_devs[EXPOSED_CAMERAS];
static const camera_metadata_t *g_chars[EXPOSED_CAMERAS] = {};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static int g_open_cam = -1;
static cxx_sptr_t g_sess;
static const camera_metadata_t *g_preview_tpl = nullptr;
static const camera_metadata_t *g_still_tpl = nullptr;
static CamStream g_streams[CAMD_MAX_STREAMS];
static int g_n_streams = 0;
static uint32_t g_generation = 0;
static uint32_t g_config_counter = 1;
static uint32_t g_frame_num = 0;
static bool g_streaming = false;
static bool g_device_error = false;
static int g_repeat_idx[CAMD_MAX_STREAMS];
static int g_n_repeat = 0;
static camd_controls g_controls = {};
static uint32_t g_focus_trigger_done = 0;
static bool g_pending_still = false;
static camd_still g_still_req = {};
static int g_in_flight = 0;
static FrameTrack g_frames[64];
static pthread_t g_pump_thread;
static bool g_pump_running = false;
static bool g_pump_created = false;

static void sync_for_read(int fd, bool start) {
    struct dma_buf_sync s = {};
    s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ;
    (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static size_t find_jpeg_len(const uint8_t *buf, size_t max_len) {
    if (!buf || max_len < 4 || buf[0] != 0xff || buf[1] != 0xd8) return 0;
    for (size_t k = max_len - 2; k > 2; k--) {
        if (buf[k] == 0xff && buf[k + 1] == 0xd9) {
            return k + 2;
        }
    }
    return 0;
}

static FrameTrack *find_frame_locked(uint32_t frame) {
    FrameTrack &f = g_frames[frame & 63];
    return (f.frame == frame) ? &f : nullptr;
}

static void extract_result_meta(uint32_t frame, const camera_metadata_t *m) {
    if (!m) return;
    camd_result res = {};
    res.frame = frame;
    camera_metadata_ro_entry_t e = {};
    if (g_meta.find_ro(m, ANDROID_SENSOR_EXPOSURE_TIME, &e) == 0 && e.count == 1) {
        res.exposure_ns = e.data.i64[0];
        res.valid |= CAMD_HAS_EXPOSURE;
    }
    if (g_meta.find_ro(m, ANDROID_SENSOR_SENSITIVITY, &e) == 0 && e.count == 1) {
        res.iso = e.data.i32[0];
        res.valid |= CAMD_HAS_EXPOSURE;
    }
    if (g_meta.find_ro(m, ANDROID_CONTROL_AE_STATE, &e) == 0 && e.count == 1) {
        res.ae_state = e.data.u8[0];
        res.valid |= CAMD_HAS_AE;
    }
    if (g_meta.find_ro(m, ANDROID_CONTROL_AF_STATE, &e) == 0 && e.count == 1) {
        res.af_state = e.data.u8[0];
        res.valid |= CAMD_HAS_AF;
    }
    if (g_meta.find_ro(m, ANDROID_CONTROL_AWB_STATE, &e) == 0 && e.count == 1) {
        res.awb_state = e.data.u8[0];
        res.valid |= CAMD_HAS_AWB;
    }
    if (g_meta.find_ro(m, ANDROID_FLASH_STATE, &e) == 0 && e.count == 1) {
        res.flash_state = e.data.u8[0];
        res.valid |= CAMD_HAS_FLASH;
    }
    if (g_meta.find_ro(m, ANDROID_LENS_FOCUS_DISTANCE, &e) == 0 && e.count == 1) {
        res.focus_distance = e.data.f[0];
        res.valid |= CAMD_HAS_FOCUS_DISTANCE;
    }
    if (res.valid) {
        send_msg(CAMD_RESULT, 0, 0, &res, sizeof(res), -1);
    }
}

/* ------------------------------------------------------------------ HAL Callback */

struct HalCallback {
    virtual ~HalCallback() = default;
    virtual void processCaptureResult(const cxx_vec_t<MCaptureResult> &results) {
        for (const MCaptureResult *r = results.begin; r && r < results.end; ++r) {
            if (r->result) {
                extract_result_meta(r->frameNumber, static_cast<const camera_metadata_t *>(r->result));
            }
            for (const MStreamBuffer *b = r->outputBuffers.begin; b && b < r->outputBuffers.end; ++b) {
                camd_frame out_frame = {};
                bool send_frame = false;
                camd_error out_err = {};
                bool send_err = false;
                {
                    pthread_mutex_lock(&g_lock);
                    FrameTrack *ft = find_frame_locked(r->frameNumber);
                    int64_t ts = ft ? ft->shutter_ns : 0;
                    if (ts == 0) {
                        struct timespec now;
                        clock_gettime(CLOCK_BOOTTIME, &now);
                        ts = static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
                    }
                    for (int si = 0; si < g_n_streams; si++) {
                        if (g_streams[si].id != b->streamId) continue;
                        CamStream &st = g_streams[si];
                        for (int k = 0; k < st.count; k++) {
                            if (st.bufs[k].buf_id != b->bufferId) continue;
                            CamBuf &cb = st.bufs[k];
                            if (b->status == 0) {
                                uint32_t jbytes = 0;
                                if (st.kind == CAMD_JPEG) {
                                    sync_for_read(cb.fd, true);
                                    jbytes = static_cast<uint32_t>(find_jpeg_len(cb.map, cb.length));
                                    sync_for_read(cb.fd, false);
                                }
                                if (st.kind == CAMD_JPEG && jbytes == 0) {
                                    cb.state = BUF_FREE;
                                    out_err.code = CAMD_ERROR_STILL;
                                    out_err.stream = st.id;
                                    out_err.frame = r->frameNumber;
                                    send_err = true;
                                } else {
                                    cb.state = BUF_CLIENT;
                                    out_frame.generation = g_generation;
                                    out_frame.stream = st.id;
                                    out_frame.slot = k;
                                    out_frame.frame = r->frameNumber;
                                    out_frame.bytes = jbytes;
                                    out_frame.timestamp = ts;
                                    send_frame = true;
                                }
                            } else {
                                cb.state = BUF_FREE;
                                if (st.kind == CAMD_JPEG) {
                                    out_err.code = CAMD_ERROR_STILL;
                                    out_err.stream = st.id;
                                    out_err.frame = r->frameNumber;
                                    send_err = true;
                                }
                            }
                            break;
                        }
                        break;
                    }
                    if (ft && ft->remaining > 0) {
                        ft->remaining--;
                        if (ft->remaining == 0 && g_in_flight > 0) {
                            g_in_flight--;
                        }
                    }
                    pthread_cond_broadcast(&g_cv);
                    pthread_mutex_unlock(&g_lock);
                }
                if (send_frame) {
                    send_msg(CAMD_FRAME, 0, 0, &out_frame, sizeof(out_frame), -1);
                }
                if (send_err) {
                    send_msg(CAMD_ERROR, 0, 0, &out_err, sizeof(out_err), -1);
                }
            }
        }
    }

    virtual void notify(const cxx_vec_t<MNotifyMsg> &msgs) {
        for (const MNotifyMsg *m = msgs.begin; m && m < msgs.end; ++m) {
            if (m->type == 2 /* SHUTTER */) {
                camd_shutter sh = {};
                bool send_sh = false;
                uint32_t fn = m->msg.shutter.frameNumber;
                {
                    pthread_mutex_lock(&g_lock);
                    FrameTrack *ft = find_frame_locked(fn);
                    if (ft) {
                        ft->shutter_ns = static_cast<int64_t>(m->msg.shutter.timestamp);
                        if (ft->is_still) {
                            sh.frame = fn;
                            sh.stream = ft->still_stream;
                            sh.timestamp = ft->shutter_ns;
                            send_sh = true;
                        }
                    }
                    pthread_mutex_unlock(&g_lock);
                }
                if (send_sh) {
                    send_msg(CAMD_SHUTTER, 0, 0, &sh, sizeof(sh), -1);
                }
            } else if (m->type == 1 /* ERROR */) {
                if (m->msg.error.errorCode == 1 /* ERROR_DEVICE */) {
                    camd_error err = { CAMD_ERROR_DEVICE, m->msg.error.errorStreamId, m->msg.error.frameNumber };
                    {
                        pthread_mutex_lock(&g_lock);
                        g_device_error = true;
                        g_streaming = false;
                        pthread_cond_broadcast(&g_cv);
                        pthread_mutex_unlock(&g_lock);
                    }
                    send_msg(CAMD_ERROR, 0, 0, &err, sizeof(err), -1);
                }
            }
        }
    }
};

struct StaticCtrl {
    void **vptr;
    std::atomic<long> shared_owners{1000000};
    std::atomic<long> weak_owners{1000000};
};
static void noop_fn(void *) {}
static void *g_noop_vt[6] = {
    reinterpret_cast<void *>(noop_fn), reinterpret_cast<void *>(noop_fn),
    reinterpret_cast<void *>(noop_fn), reinterpret_cast<void *>(noop_fn),
    reinterpret_cast<void *>(noop_fn), reinterpret_cast<void *>(noop_fn),
};
static HalCallback g_cb_obj;
static StaticCtrl g_cb_ctrl = { g_noop_vt };

/* ------------------------------------------------------------------ metadata helpers */

static void set_meta_entry(camera_metadata_t *m, uint32_t tag, const void *data, size_t count) {
    camera_metadata_entry_t e = {};
    if (g_meta.find(m, tag, &e) == 0) {
        g_meta.update(m, e.index, data, count, nullptr);
    } else {
        g_meta.add(m, tag, data, count);
    }
}

static bool in_u8_list(const camera_metadata_t *chars, uint32_t tag, uint8_t val) {
    camera_metadata_ro_entry_t e = {};
    if (!chars || g_meta.find_ro(chars, tag, &e) != 0) return false;
    for (size_t i = 0; i < e.count; i++) {
        if (e.data.u8[i] == val) return true;
    }
    return false;
}

static camera_metadata_t *build_request_meta(
    const camera_metadata_t *tpl, const camera_metadata_t *chars,
    const camd_controls *c, uint8_t af_trigger, const camd_still *still_opt)
{
    size_t ec = tpl ? g_meta.entry_count(tpl) : 0;
    size_t dc = tpl ? g_meta.data_count(tpl) : 0;
    camera_metadata_t *m = g_meta.allocate(ec + 32, dc + 512);
    if (!m) return nullptr;
    if (tpl) g_meta.append(m, tpl);

    camera_metadata_ro_entry_t e = {};
    if (chars && g_meta.find_ro(chars, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4) {
        int32_t aw = e.data.i32[2], ah = e.data.i32[3];
        float max_z = 1.0f;
        if (g_meta.find_ro(chars, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1) {
            max_z = e.data.f[0];
        }
        float z = c->zoom < 1.0f ? 1.0f : (c->zoom > max_z ? max_z : c->zoom);
        int32_t cw = static_cast<int32_t>(aw / z);
        int32_t ch = static_cast<int32_t>(ah / z);
        int32_t crop[4] = { (aw - cw) / 2, (ah - ch) / 2, cw, ch };
        set_meta_entry(m, ANDROID_SCALER_CROP_REGION, crop, 4);
    }

    uint8_t ae_mode = c->flash == CAMD_FLASH_AUTO ? ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH
                    : c->flash == CAMD_FLASH_ALWAYS ? ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH
                    : ANDROID_CONTROL_AE_MODE_ON;
    if (!in_u8_list(chars, ANDROID_CONTROL_AE_AVAILABLE_MODES, ae_mode)) {
        ae_mode = ANDROID_CONTROL_AE_MODE_ON;
    }
    uint8_t flash_mode = c->flash == CAMD_FLASH_TORCH ? ANDROID_FLASH_MODE_TORCH : ANDROID_FLASH_MODE_OFF;
    uint8_t ae_trig = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
    set_meta_entry(m, ANDROID_CONTROL_AE_MODE, &ae_mode, 1);
    set_meta_entry(m, ANDROID_FLASH_MODE, &flash_mode, 1);
    set_meta_entry(m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &ae_trig, 1);

    uint8_t af_mode = c->focus == CAMD_FOCUS_CONTINUOUS ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE
                                                        : ANDROID_CONTROL_AF_MODE_AUTO;
    if (in_u8_list(chars, ANDROID_CONTROL_AF_AVAILABLE_MODES, af_mode)) {
        set_meta_entry(m, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
        set_meta_entry(m, ANDROID_CONTROL_AF_TRIGGER, &af_trigger, 1);
    }

    if (chars && g_meta.find_ro(chars, ANDROID_CONTROL_AE_COMPENSATION_RANGE, &e) == 0 && e.count == 2) {
        int32_t comp = c->exposure_comp;
        if (comp < e.data.i32[0]) comp = e.data.i32[0];
        if (comp > e.data.i32[1]) comp = e.data.i32[1];
        set_meta_entry(m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &comp, 1);
    }

    if (c->fps[1] > 0 && chars &&
        g_meta.find_ro(chars, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        for (size_t i = 0; i + 1 < e.count; i += 2) {
            if (e.data.i32[i] == c->fps[0] && e.data.i32[i + 1] == c->fps[1]) {
                set_meta_entry(m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, c->fps, 2);
                break;
            }
        }
    }

    if (still_opt) {
        uint8_t q = static_cast<uint8_t>(still_opt->quality < 1 ? 85 : (still_opt->quality > 100 ? 100 : still_opt->quality));
        int32_t orient = ((still_opt->orientation % 360) + 360) % 360;
        set_meta_entry(m, ANDROID_JPEG_QUALITY, &q, 1);
        set_meta_entry(m, ANDROID_JPEG_ORIENTATION, &orient, 1);
    }

    g_meta.sort(m);
    return m;
}

/* ------------------------------------------------------------------ buffer management */

static bool alloc_ion_buf(int fmt, int w, int h, uint64_t buf_id, CamBuf *out, camd_buffer *layout) {
    uint8_t param[256];
    memset(param, 0, sizeof(param));
    *reinterpret_cast<int32_t *>(param + 0x00) = fmt;
    *reinterpret_cast<int32_t *>(param + 0x04) = w;
    *reinterpret_cast<int32_t *>(param + 0x08) = h;
    *reinterpret_cast<uint64_t *>(param + 0x10) = 0x06000033ULL; /* SW_RW | HW_CAMERA_RW */
    param[29] = 1; /* contiguous planes in one single DMA-BUF fd */
    *reinterpret_cast<uint64_t *>(param + 0x48) = 64; /* strideAlignInPixel */
    *reinterpret_cast<uint64_t *>(param + 0x50) = 64; /* strideAlignInByte */

    LegacyBuf leg = g_mtk.conv_legacy(param);
    cxx_sptr_t hp = g_mtk.ion_create("tetris_camd", "buf", leg.d, param, 1);
    if (!hp.ptr) return false;

    void *base = upcast_heap(hp.ptr);
    if (g_mtk.lock_buf) g_mtk.lock_buf(base, "tetris_camd", 0x33);
    int fd = g_mtk.get_heap_id(base, 0);
    if (g_mtk.unlock_buf) g_mtk.unlock_buf(base, "tetris_camd");
    if (fd < 0) {
        release_sptr(hp);
        return false;
    }

    size_t st0 = g_mtk.get_stride(base, 0);
    size_t sz0 = g_mtk.get_size(base, 0);
    size_t st1 = (fmt == HAL_PIXEL_FORMAT_BLOB) ? 0 : g_mtk.get_stride(base, 1);
    size_t sz1 = (fmt == HAL_PIXEL_FORMAT_BLOB) ? 0 : g_mtk.get_size(base, 1);
    off_t fsz = lseek(fd, 0, SEEK_END);
    size_t total = (fsz > 0) ? static_cast<size_t>(fsz) : (sz0 + sz1);

    out->heap = hp;
    hp.ptr = nullptr;
    hp.ctrl = nullptr;
    out->fd = fd;
    out->state = BUF_FREE;
    out->buf_id = buf_id;
    out->length = total;
    out->map = nullptr;

    memset(&out->handle, 0, sizeof(out->handle));
    out->handle.version = 12;
    out->handle.numFds = 1;
    out->handle.numInts = 0;
    out->handle.data[0] = fd;
    out->handle.magic = SHIM_MAGIC;
    out->handle.raw_ptr = out->heap.ptr;
    out->handle.ctrl_ptr = out->heap.ctrl;

    if (fmt == HAL_PIXEL_FORMAT_BLOB) {
        void *m = mmap(nullptr, total, PROT_READ, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) {
            release_sptr(out->heap);
            out->fd = -1;
            return false;
        }
        out->map = static_cast<uint8_t *>(m);
    }

    if (layout) {
        layout->length = static_cast<uint32_t>(total);
        layout->stride = static_cast<uint32_t>(st0);
        layout->chroma_offset = (fmt == HAL_PIXEL_FORMAT_BLOB) ? 0 : static_cast<uint32_t>(sz0);
        layout->chroma_stride = static_cast<uint32_t>(st1);
        layout->cr_first = (fmt == HAL_PIXEL_FORMAT_NV21) ? 1 : 0;
    }
    return true;
}

static void free_streams_locked() {
    for (int i = 0; i < g_n_streams; i++) {
        for (int k = 0; k < g_streams[i].count; k++) {
            CamBuf &b = g_streams[i].bufs[k];
            if (b.map) {
                munmap(b.map, b.length);
                b.map = nullptr;
            }
            release_sptr(b.heap);
            b.fd = -1;
            b.state = BUF_FREE;
        }
        g_streams[i].count = 0;
    }
    g_n_streams = 0;
    g_n_repeat = 0;
}

/* ------------------------------------------------------------------ request pump */

static bool pump_ready_locked() {
    if (!g_pump_running) return true;
    if (g_device_error || !g_sess.ptr) return false;
    if (!g_streaming && !g_pending_still) return false;
    if (g_in_flight >= MAX_IN_FLIGHT) return false;
    if (g_pending_still) {
        for (int i = 0; i < g_n_streams; i++) {
            if (g_streams[i].id == g_still_req.stream) {
                for (int k = 0; k < g_streams[i].count; k++) {
                    if (g_streams[i].bufs[k].state == BUF_FREE) return true;
                }
                return false;
            }
        }
        return true;
    }
    if (g_streaming && g_n_repeat > 0) {
        for (int r = 0; r < g_n_repeat; r++) {
            CamStream &st = g_streams[g_repeat_idx[r]];
            for (int k = 0; k < st.count; k++) {
                if (st.bufs[k].state == BUF_FREE) return true;
            }
        }
    }
    return false;
}

static void *pump_loop(void *) {
    while (true) {
        MStreamBuffer bufs[CAMD_MAX_STREAMS];
        int nbuf = 0;
        uint32_t frame = 0;
        camera_metadata_t *req_meta = nullptr;
        void *sess_ptr = nullptr;
        int still_stream = -1;
        bool is_still = false;

        pthread_mutex_lock(&g_lock);
        while (!pump_ready_locked()) {
            pthread_cond_wait(&g_cv, &g_lock);
        }

        if (!g_pump_running) {
            pthread_mutex_unlock(&g_lock);
            break;
        }
        if (g_device_error || !g_sess.ptr) {
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        camd_still still_copy = {};
        if (g_pending_still) {
            is_still = true;
            still_copy = g_still_req;
            still_stream = still_copy.stream;
            g_pending_still = false;
        }

        /* Pick 1 free buffer for each active repeat stream */
        for (int r = 0; r < g_n_repeat && nbuf < CAMD_MAX_STREAMS; r++) {
            CamStream &st = g_streams[g_repeat_idx[r]];
            for (int k = 0; k < st.count; k++) {
                if (st.bufs[k].state == BUF_FREE) {
                    st.bufs[k].state = BUF_HAL;
                    bufs[nbuf] = MStreamBuffer{};
                    bufs[nbuf].streamId = st.id;
                    bufs[nbuf].bufferId = st.bufs[k].buf_id;
                    bufs[nbuf].buffer = &st.bufs[k].handle;
                    nbuf++;
                    break;
                }
            }
        }

        /* Attach JPEG buffer if taking a still */
        if (is_still && nbuf < CAMD_MAX_STREAMS) {
            bool got_jpg = false;
            for (int i = 0; i < g_n_streams; i++) {
                if (g_streams[i].id != still_stream) continue;
                CamStream &st = g_streams[i];
                for (int k = 0; k < st.count; k++) {
                    if (st.bufs[k].state == BUF_FREE) {
                        st.bufs[k].state = BUF_HAL;
                        bufs[nbuf] = MStreamBuffer{};
                        bufs[nbuf].streamId = st.id;
                        bufs[nbuf].bufferId = st.bufs[k].buf_id;
                        bufs[nbuf].buffer = &st.bufs[k].handle;
                        nbuf++;
                        got_jpg = true;
                        break;
                    }
                }
                break;
            }
            if (!got_jpg) {
                camd_error err = { CAMD_ERROR_STILL, still_stream, 0 };
                pthread_mutex_unlock(&g_lock);
                send_msg(CAMD_ERROR, 0, 0, &err, sizeof(err), -1);
                continue;
            }
        }

        if (nbuf == 0) {
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        frame = ++g_frame_num;
        uint8_t af_trig = ANDROID_CONTROL_AF_TRIGGER_IDLE;
        if (g_controls.focus == CAMD_FOCUS_AUTO && g_controls.focus_trigger != g_focus_trigger_done) {
            af_trig = ANDROID_CONTROL_AF_TRIGGER_START;
            g_focus_trigger_done = g_controls.focus_trigger;
        }
        const camera_metadata_t *tpl = is_still ? g_still_tpl : g_preview_tpl;
        req_meta = build_request_meta(tpl, g_chars[g_open_cam], &g_controls, af_trig,
                                      is_still ? &still_copy : nullptr);

        FrameTrack &ft = g_frames[frame & 63];
        ft.frame = frame;
        ft.remaining = nbuf;
        ft.shutter_ns = 0;
        ft.is_still = is_still;
        ft.still_stream = still_stream;
        g_in_flight++;
        sess_ptr = g_sess.ptr;
        pthread_mutex_unlock(&g_lock);

        MCaptureRequest req;
        req.frameNumber = frame;
        req.settings = req_meta;
        req.outputBuffers.begin = bufs;
        req.outputBuffers.end = bufs + nbuf;
        req.outputBuffers.cap = bufs + nbuf;
        cxx_vec_t<MCaptureRequest> reqs = { &req, &req + 1, &req + 1 };
        cxx_vec_t<uint8_t> empty_cache = {};
        uint32_t num_proc = 0;

        void **svt = *reinterpret_cast<void ***>(sess_ptr);
        auto proc_fn = reinterpret_cast<int (*)(void *, const cxx_vec_t<MCaptureRequest> *,
                                                const cxx_vec_t<uint8_t> *, uint32_t *)>(svt[4]);
        int rc = proc_fn(sess_ptr, &reqs, &empty_cache, &num_proc);
        if (req_meta) g_meta.free_meta(req_meta);

        if (rc != 0 || num_proc == 0) {
            say("processCaptureRequest frame %u failed: rc=%d num_proc=%u", frame, rc, num_proc);
            pthread_mutex_lock(&g_lock);
            for (int bi = 0; bi < nbuf; bi++) {
                for (int si = 0; si < g_n_streams; si++) {
                    if (g_streams[si].id != bufs[bi].streamId) continue;
                    for (int k = 0; k < g_streams[si].count; k++) {
                        if (g_streams[si].bufs[k].buf_id == bufs[bi].bufferId) {
                            g_streams[si].bufs[k].state = BUF_FREE;
                        }
                    }
                }
            }
            FrameTrack *ft2 = find_frame_locked(frame);
            if (ft2 && ft2->remaining > 0) {
                ft2->remaining = 0;
                if (g_in_flight > 0) g_in_flight--;
            }
            pthread_cond_broadcast(&g_cv);
            pthread_mutex_unlock(&g_lock);
            usleep(20000);
        }
    }
    return nullptr;
}

static void stop_streaming() {
    void *sess_ptr = nullptr;
    bool join_pump = false;
    pthread_mutex_lock(&g_lock);
    g_streaming = false;
    g_pending_still = false;
    g_n_repeat = 0;
    sess_ptr = g_sess.ptr;
    if (g_pump_created) {
        g_pump_running = false;
        join_pump = true;
    }
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);

    if (join_pump) {
        pthread_join(g_pump_thread, nullptr);
        pthread_mutex_lock(&g_lock);
        g_pump_created = false;
        pthread_mutex_unlock(&g_lock);
    }

    if (sess_ptr && g_mtk.sess_flush) {
        pthread_mutex_lock(&g_lock);
        bool need_flush = (g_in_flight > 0);
        pthread_mutex_unlock(&g_lock);
        if (need_flush) {
            g_mtk.sess_flush(sess_ptr);
        }
    }
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;
    pthread_mutex_lock(&g_lock);
    while (g_in_flight > 0) {
        if (pthread_cond_timedwait(&g_cv, &g_lock, &dl) == ETIMEDOUT) break;
    }
    g_in_flight = 0;
    for (int i = 0; i < g_n_streams; i++) {
        for (int k = 0; k < g_streams[i].count; k++) {
            if (g_streams[i].bufs[k].state == BUF_HAL) {
                g_streams[i].bufs[k].state = BUF_FREE;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
}

/* ------------------------------------------------------------------ command handlers */

static void add_size(camd_size *list, uint32_t *n, int w, int h) {
    for (uint32_t i = 0; i < *n; i++) {
        if (list[i].width == w && list[i].height == h) return;
    }
    if (*n < CAMD_MAX_SIZES && w > 0 && h > 0 && w < 65536 && h < 65536) {
        list[*n].width = static_cast<uint16_t>(w);
        list[*n].height = static_cast<uint16_t>(h);
        (*n)++;
    }
}

static uint8_t copy_modes(const camera_metadata_t *m, uint32_t tag, uint8_t *out) {
    camera_metadata_ro_entry_t e = {};
    uint8_t n = 0;
    if (g_meta.find_ro(m, tag, &e) == 0) {
        for (size_t i = 0; i < e.count && n < CAMD_MAX_MODES; i++) {
            out[n++] = e.data.u8[i];
        }
    }
    return n;
}

static int do_info(int id, camd_info *out) {
    memset(out, 0, sizeof(*out));
    if (id < 0 || id >= EXPOSED_CAMERAS || !g_chars[id]) return -EINVAL;
    const camera_metadata_t *m = g_chars[id];
    camera_metadata_ro_entry_t e = {};

    out->facing = (id == 0) ? CAMD_FACING_BACK : CAMD_FACING_FRONT;
    if (g_meta.find_ro(m, ANDROID_LENS_FACING, &e) == 0 && e.count == 1) {
        out->facing = (e.data.u8[0] == ANDROID_LENS_FACING_BACK) ? CAMD_FACING_BACK
                    : (e.data.u8[0] == ANDROID_LENS_FACING_FRONT) ? CAMD_FACING_FRONT
                    : CAMD_FACING_OTHER;
    }
    if (g_meta.find_ro(m, ANDROID_SENSOR_ORIENTATION, &e) == 0 && e.count == 1) {
        out->orientation = ((e.data.i32[0] % 360) + 360) % 360;
    } else {
        out->orientation = (id == 0) ? 90 : 270;
    }
    out->max_zoom = 1.0f;

    if (g_meta.find_ro(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4)
        memcpy(out->active_array, e.data.i32, sizeof(out->active_array));
    if (g_meta.find_ro(m, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, &e) == 0 && e.count == 2)
        memcpy(out->sensor_size, e.data.f, sizeof(out->sensor_size));
    if (g_meta.find_ro(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e) == 0 && e.count >= 1)
        out->focal_length = e.data.f[0];
    if (g_meta.find_ro(m, ANDROID_LENS_INFO_AVAILABLE_APERTURES, &e) == 0 && e.count >= 1)
        out->aperture = e.data.f[0];
    if (g_meta.find_ro(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &e) == 0 && e.count == 1)
        out->min_focus_distance = e.data.f[0];
    if (g_meta.find_ro(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1)
        out->max_zoom = e.data.f[0];
    if (g_meta.find_ro(m, ANDROID_FLASH_INFO_AVAILABLE, &e) == 0 && e.count == 1)
        out->has_flash = e.data.u8[0];
    if (g_meta.find_ro(m, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1)
        out->jpeg_max_bytes = e.data.i32[0];
    if (out->jpeg_max_bytes <= 0) out->jpeg_max_bytes = 8 * 1024 * 1024;
    if (g_meta.find_ro(m, ANDROID_CONTROL_AE_COMPENSATION_RANGE, &e) == 0 && e.count == 2)
        memcpy(out->exposure_comp, e.data.i32, sizeof(out->exposure_comp));
    if (g_meta.find_ro(m, ANDROID_CONTROL_AE_COMPENSATION_STEP, &e) == 0 && e.count == 1) {
        out->exposure_comp_step[0] = e.data.r[0].numerator;
        out->exposure_comp_step[1] = e.data.r[0].denominator;
    }
    if (g_meta.find_ro(m, ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, &e) == 0 && e.count == 2)
        memcpy(out->iso, e.data.i32, sizeof(out->iso));
    if (g_meta.find_ro(m, ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, &e) == 0 && e.count == 2)
        memcpy(out->exposure_ns, e.data.i64, sizeof(out->exposure_ns));
    if (g_meta.find_ro(m, ANDROID_CONTROL_MAX_REGIONS, &e) == 0 && e.count == 3)
        memcpy(out->max_regions, e.data.i32, sizeof(out->max_regions));
    if (g_meta.find_ro(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        for (size_t i = 0; i + 1 < e.count && out->n_fps < CAMD_MAX_FPS; i += 2) {
            out->fps[out->n_fps][0] = e.data.i32[i];
            out->fps[out->n_fps][1] = e.data.i32[i + 1];
            out->n_fps++;
        }
    }

    if (g_meta.find_ro(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == 0) {
        /* First pass: prefer common preview/photo sizes so they are never truncated */
        static const uint16_t pref[][2] = {
            {4000, 3000}, {4096, 3072}, {3840, 2160}, {3264, 2448},
            {2560, 1920}, {1920, 1080}, {1440, 1080}, {1280, 960},
            {1280, 720},  {1080, 1080}, {1200, 1200}, {960, 720},
            {640, 480},   {320, 240},
        };
        for (size_t p = 0; p < sizeof(pref) / sizeof(pref[0]); p++) {
            for (size_t i = 0; i + 3 < e.count; i += 4) {
                if (e.data.i32[i + 3] != 0) continue;
                int fmt = e.data.i32[i], w = e.data.i32[i + 1], h = e.data.i32[i + 2];
                if (w != pref[p][0] || h != pref[p][1]) continue;
                if (fmt == HAL_PIXEL_FORMAT_YCbCr_420_888) add_size(out->yuv, &out->n_yuv, w, h);
                else if (fmt == HAL_PIXEL_FORMAT_BLOB) add_size(out->jpeg, &out->n_jpeg, w, h);
            }
        }
        /* Second pass: remaining supported sizes */
        for (size_t i = 0; i + 3 < e.count; i += 4) {
            if (e.data.i32[i + 3] != 0) continue;
            int fmt = e.data.i32[i], w = e.data.i32[i + 1], h = e.data.i32[i + 2];
            if (fmt == HAL_PIXEL_FORMAT_YCbCr_420_888) add_size(out->yuv, &out->n_yuv, w, h);
            else if (fmt == HAL_PIXEL_FORMAT_BLOB) add_size(out->jpeg, &out->n_jpeg, w, h);
        }
    }

    out->n_af_modes = copy_modes(m, ANDROID_CONTROL_AF_AVAILABLE_MODES, out->af_modes);
    out->n_ae_modes = copy_modes(m, ANDROID_CONTROL_AE_AVAILABLE_MODES, out->ae_modes);
    out->n_awb_modes = copy_modes(m, ANDROID_CONTROL_AWB_AVAILABLE_MODES, out->awb_modes);
    say("info cam %d: facing=%d orient=%d active=%dx%d yuv=%u jpeg=%u flash=%d",
        id, out->facing, out->orientation, out->active_array[2], out->active_array[3],
        out->n_yuv, out->n_jpeg, out->has_flash);
    return 0;
}

static void do_close() {
    stop_streaming();
    cxx_sptr_t sess_to_close;
    pthread_mutex_lock(&g_lock);
    free_streams_locked();
    sess_to_close = g_sess;
    g_sess.ptr = nullptr;
    g_sess.ctrl = nullptr;
    g_open_cam = -1;
    g_preview_tpl = nullptr;
    g_still_tpl = nullptr;
    g_device_error = false;
    pthread_mutex_unlock(&g_lock);
    if (sess_to_close.ptr) {
        if (g_mtk.sess_close) g_mtk.sess_close(sess_to_close.ptr);
        release_sptr(sess_to_close);
    }
}

static int do_open(int id) {
    if (id < 0 || id >= EXPOSED_CAMERAS || !g_devs[id].ptr) return -EINVAL;
    do_close();

    cxx_sptr_t cb_sptr;
    cb_sptr.ptr = &g_cb_obj;
    cb_sptr.ctrl = &g_cb_ctrl;
    cxx_sptr_t sess;
    int rc = g_mtk.dev_open(g_devs[id].ptr, &cb_sptr, &sess);
    if (rc != 0 || !sess.ptr) {
        say("open cam %d failed: rc=%d", id, rc);
        return -EIO;
    }

    void **svt = *reinterpret_cast<void ***>(sess.ptr);
    auto tpl_fn = reinterpret_cast<int (*)(void *, uint32_t, const camera_metadata_t **)>(svt[2]);
    const camera_metadata_t *p_tpl = nullptr;
    const camera_metadata_t *s_tpl = nullptr;
    if (tpl_fn(sess.ptr, 1 /* PREVIEW */, &p_tpl) != 0 || !p_tpl) {
        say("cam %d: preview template failed", id);
        if (g_mtk.sess_close) g_mtk.sess_close(sess.ptr);
        release_sptr(sess);
        return -EIO;
    }
    if (tpl_fn(sess.ptr, 2 /* STILL_CAPTURE */, &s_tpl) != 0 || !s_tpl) {
        s_tpl = p_tpl;
    }

    pthread_mutex_lock(&g_lock);
    g_open_cam = id;
    g_sess = sess;
    sess.ptr = nullptr;
    sess.ctrl = nullptr;
    g_preview_tpl = p_tpl;
    g_still_tpl = s_tpl;
    g_device_error = false;
    g_frame_num = 0;
    memset(&g_controls, 0, sizeof(g_controls));
    g_controls.zoom = 1.0f;
    g_focus_trigger_done = 0;
    memset(g_frames, 0, sizeof(g_frames));
    pthread_mutex_unlock(&g_lock);
    say("opened cam %d", id);
    return 0;
}

static uint32_t calc_jpeg_buf_size(const camera_metadata_t *m, int w, int h) {
    uint32_t max_sz = 8 * 1024 * 1024;
    camera_metadata_ro_entry_t e = {};
    if (m && g_meta.find_ro(m, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1 && e.data.i32[0] > 0) {
        max_sz = static_cast<uint32_t>(e.data.i32[0]);
    }
    uint64_t est = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (est < 4 * 1024 * 1024ULL) est = 4 * 1024 * 1024ULL;
    if (est > max_sz) est = max_sz;
    return static_cast<uint32_t>((est + 4095) & ~4095ULL);
}

static int do_configure(const camd_configure *cfg_in) {
    if (!cfg_in || cfg_in->count == 0 || cfg_in->count > CAMD_MAX_STREAMS) return -EINVAL;
    stop_streaming();

    void *sess_ptr = nullptr;
    const camera_metadata_t *chars = nullptr;
    pthread_mutex_lock(&g_lock);
    if (!g_sess.ptr || g_open_cam < 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENODEV;
    }
    free_streams_locked();
    sess_ptr = g_sess.ptr;
    chars = g_chars[g_open_cam];
    pthread_mutex_unlock(&g_lock);

    MStream mstreams[CAMD_MAX_STREAMS];
    for (uint32_t i = 0; i < cfg_in->count; i++) {
        const camd_stream &cs = cfg_in->streams[i];
        mstreams[i] = MStream{};
        mstreams[i].id = cs.id;
        mstreams[i].streamType = 0;
        mstreams[i].width = static_cast<uint32_t>(cs.width);
        mstreams[i].height = static_cast<uint32_t>(cs.height);
        if (cs.kind == CAMD_JPEG) {
            mstreams[i].format = HAL_PIXEL_FORMAT_BLOB;
            mstreams[i].usage = 0x033;
            mstreams[i].dataSpace = HAL_DATASPACE_V0_JFIF;
            mstreams[i].bufferSize = calc_jpeg_buf_size(chars, cs.width, cs.height);
        } else {
            mstreams[i].format = HAL_PIXEL_FORMAT_YCbCr_420_888;
            mstreams[i].usage = 0x033;
            mstreams[i].dataSpace = 0;
        }
    }

    MStreamConfiguration mcfg;
    mcfg.streams.begin = mstreams;
    mcfg.streams.end = mstreams + cfg_in->count;
    mcfg.streams.cap = mstreams + cfg_in->count;
    mcfg.streamConfigCounter = ++g_config_counter;

    MHalStreamConfiguration hal_cfg = {};
    void **svt = *reinterpret_cast<void ***>(sess_ptr);
    auto cfg_fn = reinterpret_cast<int (*)(void *, const MStreamConfiguration *, MHalStreamConfiguration *)>(svt[3]);
    int rc = cfg_fn(sess_ptr, &mcfg, &hal_cfg);
    if (hal_cfg.streams.begin) {
        ::operator delete(hal_cfg.streams.begin);
    }
    if (rc != 0) {
        say("configureStreams failed: rc=%d", rc);
        return -EINVAL;
    }

    uint32_t gen = 0;
    pthread_mutex_lock(&g_lock);
    gen = ++g_generation;
    g_n_streams = static_cast<int>(cfg_in->count);
    uint64_t next_buf_id = 1;
    for (int i = 0; i < g_n_streams; i++) {
        const camd_stream &cs = cfg_in->streams[i];
        CamStream &st = g_streams[i];
        st.id = cs.id;
        st.kind = cs.kind;
        st.width = cs.width;
        st.height = cs.height;
        st.jpeg_buf_sz = mstreams[i].bufferSize;
        int nbuf = (cs.kind == CAMD_JPEG) ? JPEG_BUFFERS : YUV_BUFFERS;
        st.count = 0;
        for (int k = 0; k < nbuf; k++) {
            int fmt = (cs.kind == CAMD_JPEG) ? HAL_PIXEL_FORMAT_BLOB : HAL_PIXEL_FORMAT_NV21;
            int aw = (cs.kind == CAMD_JPEG) ? static_cast<int>(st.jpeg_buf_sz) : cs.width;
            int ah = (cs.kind == CAMD_JPEG) ? 1 : cs.height;
            camd_buffer layout = {};
            if (!alloc_ion_buf(fmt, aw, ah, next_buf_id++, &st.bufs[k], &layout)) {
                say("alloc_ion_buf failed stream=%d slot=%d", st.id, k);
                free_streams_locked();
                pthread_mutex_unlock(&g_lock);
                return -ENOMEM;
            }
            st.layout = layout;
            st.count++;
        }
    }
    pthread_mutex_unlock(&g_lock);

    /* Send CAMD_BUFFER with DMA-BUF fd for every allocated slot BEFORE reply */
    for (int i = 0; i < g_n_streams; i++) {
        CamStream &st = g_streams[i];
        for (int k = 0; k < st.count; k++) {
            camd_buffer b = st.layout;
            b.generation = gen;
            b.stream = st.id;
            b.slot = k;
            if (send_msg(CAMD_BUFFER, 0, 0, &b, sizeof(b), st.bufs[k].fd) != 0) {
                say("send CAMD_BUFFER failed stream=%d slot=%d", st.id, k);
                pthread_mutex_lock(&g_lock);
                free_streams_locked();
                pthread_mutex_unlock(&g_lock);
                return -EPIPE;
            }
        }
    }

    say("configured %u stream(s), gen=%u", cfg_in->count, gen);
    return 0;
}

static int do_start(const camd_start *st_in) {
    if (!st_in || st_in->count > CAMD_MAX_STREAMS) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    if (!g_sess.ptr || g_n_streams == 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENODEV;
    }
    if (g_device_error) {
        pthread_mutex_unlock(&g_lock);
        return -EIO;
    }

    g_n_repeat = 0;
    for (uint32_t i = 0; i < st_in->count; i++) {
        for (int s = 0; s < g_n_streams; s++) {
            if (g_streams[s].id == st_in->streams[i] && g_streams[s].kind == CAMD_YUV) {
                g_repeat_idx[g_n_repeat++] = s;
                break;
            }
        }
    }
    g_streaming = (g_n_repeat > 0);
    if (!g_pump_created) {
        g_pump_running = true;
        if (pthread_create(&g_pump_thread, nullptr, pump_loop, nullptr) == 0) {
            g_pump_created = true;
        } else {
            g_pump_running = false;
        }
    }
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int do_still(const camd_still *req) {
    if (!req) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    if (!g_sess.ptr || g_n_streams == 0) {
        pthread_mutex_unlock(&g_lock);
        return -ENODEV;
    }
    if (g_device_error) {
        pthread_mutex_unlock(&g_lock);
        return -EIO;
    }
    bool found = false;
    for (int i = 0; i < g_n_streams; i++) {
        if (g_streams[i].id == req->stream && g_streams[i].kind == CAMD_JPEG) {
            found = true;
            break;
        }
    }
    if (!found) {
        pthread_mutex_unlock(&g_lock);
        return -EINVAL;
    }
    g_still_req = *req;
    g_pending_still = true;
    if (!g_pump_created) {
        g_pump_running = true;
        if (pthread_create(&g_pump_thread, nullptr, pump_loop, nullptr) == 0) {
            g_pump_created = true;
        } else {
            g_pump_running = false;
        }
    }
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static int do_controls(const camd_controls *c) {
    if (!c) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    g_controls = *c;
    if (g_controls.zoom < 1.0f) g_controls.zoom = 1.0f;
    pthread_mutex_unlock(&g_lock);
    return 0;
}

static void do_release(const camd_release *r) {
    if (!r) return;
    pthread_mutex_lock(&g_lock);
    if (r->generation == g_generation) {
        for (int i = 0; i < g_n_streams; i++) {
            if (g_streams[i].id == r->stream && r->slot >= 0 && r->slot < g_streams[i].count) {
                if (g_streams[i].bufs[r->slot].state == BUF_CLIENT) {
                    g_streams[i].bufs[r->slot].state = BUF_FREE;
                    pthread_cond_broadcast(&g_cv);
                }
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static int do_torch(const camd_torch *t) {
    if (!t || t->camera < 0 || t->camera >= EXPOSED_CAMERAS || !g_devs[t->camera].ptr) return -EINVAL;
    pthread_mutex_lock(&g_lock);
    bool busy = (g_open_cam == t->camera);
    pthread_mutex_unlock(&g_lock);
    if (busy) return -EBUSY;
    if (!g_mtk.dev_set_torch) return -ENOSYS;
    int rc = g_mtk.dev_set_torch(g_devs[t->camera].ptr, t->on ? 1u : 0u);
    return rc == 0 ? 0 : -EIO;
}

/* ------------------------------------------------------------------ HAL init */

static bool init_mtk_hal() {
    void *hcpp = dlopen("libc++.so", RTLD_NOW | RTLD_GLOBAL);
    if (hcpp) {
        g_release_weak = reinterpret_cast<void (*)(void *)>(
            dlsym(hcpp, "_ZNSt3__119__shared_weak_count14__release_weakEv"));
    }

    void *hmeta = dlopen("libcamera_metadata.so", RTLD_NOW | RTLD_GLOBAL);
    if (!hmeta) {
        say("dlopen libcamera_metadata.so failed: %s", dlerror());
        return false;
    }
    g_meta.allocate = reinterpret_cast<decltype(g_meta.allocate)>(dlsym(hmeta, "allocate_camera_metadata"));
    g_meta.free_meta = reinterpret_cast<decltype(g_meta.free_meta)>(dlsym(hmeta, "free_camera_metadata"));
    g_meta.append = reinterpret_cast<decltype(g_meta.append)>(dlsym(hmeta, "append_camera_metadata"));
    g_meta.sort = reinterpret_cast<decltype(g_meta.sort)>(dlsym(hmeta, "sort_camera_metadata"));
    g_meta.entry_count = reinterpret_cast<decltype(g_meta.entry_count)>(dlsym(hmeta, "get_camera_metadata_entry_count"));
    g_meta.data_count = reinterpret_cast<decltype(g_meta.data_count)>(dlsym(hmeta, "get_camera_metadata_data_count"));
    g_meta.find_ro = reinterpret_cast<decltype(g_meta.find_ro)>(dlsym(hmeta, "find_camera_metadata_ro_entry"));
    g_meta.find = reinterpret_cast<decltype(g_meta.find)>(dlsym(hmeta, "find_camera_metadata_entry"));
    g_meta.add = reinterpret_cast<decltype(g_meta.add)>(dlsym(hmeta, "add_camera_metadata_entry"));
    g_meta.update = reinterpret_cast<decltype(g_meta.update)>(dlsym(hmeta, "update_camera_metadata_entry"));
    if (!g_meta.find_ro || !g_meta.allocate || !g_meta.append || !g_meta.add || !g_meta.update) {
        say("missing required libcamera_metadata.so symbols");
        return false;
    }

    static char ulog_obj[128] = {};
    static char sr_obj[128] = {};
    static char ndd_obj[128] = {};
    void *hulog = dlopen("libmtkcam_ulog.so", RTLD_NOW | RTLD_GLOBAL);
    if (hulog) {
        auto fn = reinterpret_cast<void (*)(void *)>(dlsym(hulog, "_ZN5NSCam5Utils4ULog15ULogInitializerC1Ev"));
        if (fn) fn(ulog_obj);
    }
    void *htune = dlopen("libmtkcam_tuning_utils.so", RTLD_NOW | RTLD_GLOBAL);
    if (htune) {
        auto f1 = reinterpret_cast<void (*)(void *)>(dlsym(htune, "_ZN5NSCam11TuningUtils16scenariorecorder27ScenarioRecorderInitializerC1Ev"));
        auto f2 = reinterpret_cast<void (*)(void *)>(dlsym(htune, "_ZN5NSCam11TuningUtils14NddInitializerC1Ev"));
        if (f1) f1(sr_obj);
        if (f2) f2(ndd_obj);
    }

    void *himg = dlopen("libmtkcam_imgbuf_v2.so", RTLD_NOW | RTLD_GLOBAL);
    if (!himg) {
        say("dlopen libmtkcam_imgbuf_v2.so failed: %s", dlerror());
        return false;
    }
    g_mtk.conv_legacy = reinterpret_cast<decltype(g_mtk.conv_legacy)>(
        dlsym(himg, "_ZN5NSCam26ImageBufferHeapFactoryImpl19convert2LegacyParamERKN4mcam21IImageBufferAllocator8ImgParamE"));
    g_mtk.ion_create = reinterpret_cast<decltype(g_mtk.ion_create)>(
        dlsym(himg, "_ZN5NSCam19IIonImageBufferHeap9createPtrEPKcS2_RKNS_14LegacyImgParamERKN4mcam21IImageBufferAllocator8ImgParamEi"));
    g_mtk.lock_buf = reinterpret_cast<decltype(g_mtk.lock_buf)>(
        dlsym(himg, "_ZTv0_n312_N5NSCam17NSImageBufferHeap19BaseImageBufferHeap7lockBufEPKci"));
    g_mtk.unlock_buf = reinterpret_cast<decltype(g_mtk.unlock_buf)>(
        dlsym(himg, "_ZTv0_n320_N5NSCam17NSImageBufferHeap19BaseImageBufferHeap9unlockBufEPKc"));
    g_mtk.get_heap_id = reinterpret_cast<decltype(g_mtk.get_heap_id)>(
        dlsym(himg, "_ZTv0_n208_NK5NSCam17NSImageBufferHeap19BaseImageBufferHeap9getHeapIDEm"));
    g_mtk.get_stride = reinterpret_cast<decltype(g_mtk.get_stride)>(
        dlsym(himg, "_ZTv0_n240_NK5NSCam17NSImageBufferHeap19BaseImageBufferHeap20getBufStridesInBytesEm"));
    g_mtk.get_size = reinterpret_cast<decltype(g_mtk.get_size)>(
        dlsym(himg, "_ZTv0_n232_NK5NSCam17NSImageBufferHeap19BaseImageBufferHeap17getBufSizeInBytesEm"));
    if (!g_mtk.conv_legacy || !g_mtk.ion_create || !g_mtk.get_heap_id || !g_mtk.get_stride || !g_mtk.get_size) {
        say("missing required libmtkcam_imgbuf_v2.so symbols");
        return false;
    }

    void *hdev = dlopen("libmtkcam_hal_android_device.so", RTLD_NOW | RTLD_GLOBAL);
    void *hprov = dlopen("libmtkcam_hal_android_provider.so", RTLD_NOW | RTLD_GLOBAL);
    if (!hdev || !hprov) {
        say("dlopen mtkcam provider/device failed: %s", dlerror());
        return false;
    }
    g_mtk.get_provider = reinterpret_cast<decltype(g_mtk.get_provider)>(
        dlsym(hprov, "_Z27getIACameraProviderInstancePK22IACameraProviderParams"));
    g_mtk.dev_get_chars = reinterpret_cast<decltype(g_mtk.dev_get_chars)>(
        dlsym(hdev, "_ZN4mcam7android13ACameraDevice24getCameraCharacteristicsERPK15camera_metadata"));
    g_mtk.dev_set_torch = reinterpret_cast<decltype(g_mtk.dev_set_torch)>(
        dlsym(hdev, "_ZN4mcam7android13ACameraDevice12setTorchModeENS0_9TorchModeE"));
    g_mtk.dev_open = reinterpret_cast<decltype(g_mtk.dev_open)>(
        dlsym(hdev, "_ZN4mcam7android13ACameraDevice4openERKNSt3__110shared_ptrINS0_22IACameraDeviceCallbackEEERNS3_INS0_21IACameraDeviceSessionEEE"));
    g_mtk.sess_flush = reinterpret_cast<decltype(g_mtk.sess_flush)>(
        dlsym(hdev, "_ZN4mcam7android20ACameraDeviceSession5flushEv"));
    g_mtk.sess_close = reinterpret_cast<decltype(g_mtk.sess_close)>(
        dlsym(hdev, "_ZN4mcam7android20ACameraDeviceSession5closeEv"));
    if (!g_mtk.get_provider || !g_mtk.dev_get_chars || !g_mtk.dev_open || !g_mtk.sess_close) {
        say("missing required mtkcam_hal_android symbols");
        return false;
    }

    cxx_string_t pname;
    make_sso_string(&pname, "internal/0");
    g_prov = g_mtk.get_provider(&pname);
    if (!g_prov.ptr) {
        say("getIACameraProviderInstance(internal/0) returned NULL");
        return false;
    }

    void **pvt = *reinterpret_cast<void ***>(g_prov.ptr);
    auto get_dev = reinterpret_cast<int (*)(void *, int, cxx_sptr_t *)>(pvt[6]);
    for (int i = 0; i < EXPOSED_CAMERAS; i++) {
        int rc = get_dev(g_prov.ptr, i, &g_devs[i]);
        if (rc != 0 || !g_devs[i].ptr) {
            say("getDeviceInterface(%d) failed: rc=%d", i, rc);
            return false;
        }
        rc = g_mtk.dev_get_chars(g_devs[i].ptr, &g_chars[i]);
        if (rc != 0 || !g_chars[i]) {
            say("getCameraCharacteristics(%d) failed: rc=%d", i, rc);
            return false;
        }
    }
    say("MediaTek ISP7SP ready: exposing %d camera(s) (Back Main + Front)", EXPOSED_CAMERAS);
    return true;
}

/* ------------------------------------------------------------------ client loop */

static bool allowed_peer(int fd, const uid_t *uids, int n) {
    struct ucred peer = {};
    socklen_t len = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) != 0) return false;
    for (int i = 0; i < n; i++) {
        if (peer.uid == uids[i]) return true;
    }
    say("refused connection from uid %u", static_cast<unsigned>(peer.uid));
    return false;
}

static void serve_client(int fd) {
    pthread_mutex_lock(&g_send_lock);
    g_client = fd;
    pthread_mutex_unlock(&g_send_lock);
    struct {
        camd_head head;
        char payload[CAMD_MAX_PAYLOAD];
    } pkt;

    while (true) {
        ssize_t n = recv(fd, &pkt, sizeof(pkt), 0);
        if (n <= 0) break;
        if (static_cast<size_t>(n) < sizeof(pkt.head) ||
            sizeof(pkt.head) + pkt.head.size != static_cast<size_t>(n)) {
            send_msg(CAMD_REPLY, pkt.head.seq, -EINVAL, nullptr, 0, -1);
            continue;
        }
        uint32_t seq = pkt.head.seq;
        switch (pkt.head.type) {
            case CAMD_HELLO: {
                camd_hello_reply rep = { CAMD_VERSION, EXPOSED_CAMERAS };
                send_msg(CAMD_REPLY, seq, 0, &rep, sizeof(rep), -1);
                break;
            }
            case CAMD_INFO: {
                if (pkt.head.size != sizeof(camd_camera)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_camera *>(pkt.payload);
                camd_info info = {};
                int rc = do_info(q->camera, &info);
                send_msg(CAMD_REPLY, seq, rc, rc == 0 ? &info : nullptr, rc == 0 ? sizeof(info) : 0, -1);
                break;
            }
            case CAMD_OPEN: {
                if (pkt.head.size != sizeof(camd_camera)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_camera *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_open(q->camera), nullptr, 0, -1);
                break;
            }
            case CAMD_CONFIGURE: {
                if (pkt.head.size != sizeof(camd_configure)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_configure *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_configure(q), nullptr, 0, -1);
                break;
            }
            case CAMD_START: {
                if (pkt.head.size != sizeof(camd_start)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_start *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_start(q), nullptr, 0, -1);
                break;
            }
            case CAMD_STOP: {
                stop_streaming();
                send_msg(CAMD_REPLY, seq, 0, nullptr, 0, -1);
                break;
            }
            case CAMD_STILL: {
                if (pkt.head.size != sizeof(camd_still)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_still *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_still(q), nullptr, 0, -1);
                break;
            }
            case CAMD_CONTROLS: {
                if (pkt.head.size != sizeof(camd_controls)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_controls *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_controls(q), nullptr, 0, -1);
                break;
            }
            case CAMD_RELEASE: {
                if (pkt.head.size == sizeof(camd_release)) {
                    do_release(reinterpret_cast<const camd_release *>(pkt.payload));
                }
                break;
            }
            case CAMD_CLOSE: {
                do_close();
                send_msg(CAMD_REPLY, seq, 0, nullptr, 0, -1);
                break;
            }
            case CAMD_TORCH: {
                if (pkt.head.size != sizeof(camd_torch)) {
                    send_msg(CAMD_REPLY, seq, -EINVAL, nullptr, 0, -1);
                    break;
                }
                const auto *q = reinterpret_cast<const camd_torch *>(pkt.payload);
                send_msg(CAMD_REPLY, seq, do_torch(q), nullptr, 0, -1);
                break;
            }
            default:
                send_msg(CAMD_REPLY, seq, -ENOSYS, nullptr, 0, -1);
                break;
        }
    }

    do_close();
    pthread_mutex_lock(&g_send_lock);
    g_client = -1;
    pthread_mutex_unlock(&g_send_lock);
    close(fd);
    say("client disconnected");
}

int main(int argc, char **argv) {
    const char *sock_name = CAMD_SOCKET;
    uid_t uids[8] = { 0 };
    int n_uids = 1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uid") && i + 1 < argc && n_uids < 8) {
            uids[n_uids++] = static_cast<uid_t>(atoi(argv[++i]));
        } else if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
            sock_name = argv[++i];
        } else {
            say("usage: tetris-camd [--uid N]... [--socket NAME]");
            return 2;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, 0);
        dup2(devnull, 1);
        close(devnull);
    }

    if (!init_mtk_hal()) {
        return 1;
    }

    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    size_t slen = strlen(sock_name);
    if (slen + 1 > sizeof(addr.sun_path) - 1) return 2;
    memcpy(addr.sun_path + 1, sock_name, slen);

    int srv = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (srv < 0 ||
        bind(srv, reinterpret_cast<struct sockaddr *>(&addr),
             static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + slen)) != 0 ||
        listen(srv, 2) != 0) {
        say("listen @%s failed: %s", sock_name, strerror(errno));
        return 1;
    }
    say("listening on @%s", sock_name);

    while (true) {
        int cfd = accept4(srv, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        if (!allowed_peer(cfd, uids, n_uids)) {
            close(cfd);
            continue;
        }
        say("client connected");
        serve_client(cfd);
    }
    return 0;
}
