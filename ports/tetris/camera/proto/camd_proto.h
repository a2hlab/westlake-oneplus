/*
 * Wire protocol between CMF Phone 1 (tetris / MT6878) camera daemon and its
 * OpenHarmony client (camera_host VDI or camd-test).
 *
 * The daemon (android/tetris_camd.cpp) is an Android bionic program running inside
 * the Android chroot; it loads /odm/lib64/hw/camera.oemlayer.so (Qualcomm CamX
 * HAL3.7). The client is OpenHarmony's camera driver host (vdi/). They share
 * only the Linux kernel and communicate over an abstract SOCK_SEQPACKET UNIX
 * socket, passing dmabuf file descriptors once via SCM_RIGHTS.
 */
#ifndef TETRIS_CAMD_PROTO_H
#define TETRIS_CAMD_PROTO_H

#include <stdint.h>

#define CAMD_SOCKET "tetris-camd"   /* abstract UNIX socket name after leading NUL */
#define CAMD_VERSION 1
#define CAMD_MAX_STREAMS 4
#define CAMD_MAX_SLOTS 8           /* buffers per stream */
#define CAMD_MAX_SIZES 48
#define CAMD_MAX_FPS 12
#define CAMD_MAX_MODES 8
#define CAMD_MAX_PAYLOAD 2048

enum camd_type {
    /* Client to daemon. Each is answered by CAMD_REPLY with the same seq,
     * except CAMD_RELEASE which has no reply. */
    CAMD_HELLO = 1,     /* camd_hello            -> camd_hello_reply */
    CAMD_INFO,          /* camd_camera           -> camd_info */
    CAMD_OPEN,          /* camd_camera */
    CAMD_CONFIGURE,     /* camd_configure; CAMD_BUFFER messages arrive before reply */
    CAMD_START,         /* camd_start: keep delivering frames of these streams */
    CAMD_STOP,          /* nothing: stop delivering; accepted still finishes first */
    CAMD_STILL,         /* camd_still: one picture on a JPEG stream */
    CAMD_CONTROLS,      /* camd_controls: all of them, every time */
    CAMD_RELEASE,       /* camd_release */
    CAMD_CLOSE,         /* nothing */
    CAMD_TORCH,         /* camd_torch: flashlight without a camera open */

    /* Daemon to client. */
    CAMD_REPLY = 64,
    CAMD_BUFFER,        /* camd_buffer, with dmabuf fd attached via SCM_RIGHTS */
    CAMD_FRAME,         /* camd_frame */
    CAMD_RESULT,        /* camd_result */
    CAMD_SHUTTER,       /* camd_shutter: exposure of a still has begun */
    CAMD_ERROR,         /* camd_error */
};

struct camd_head {
    uint32_t type;
    uint32_t seq;
    int32_t status;
    uint32_t size;
};

struct camd_hello {
    uint32_t version;
};

struct camd_hello_reply {
    uint32_t version;
    uint32_t cameras;
};

struct camd_camera {
    int32_t camera;
};

enum { CAMD_FACING_BACK = 0, CAMD_FACING_FRONT = 1, CAMD_FACING_OTHER = 2 };

struct camd_size {
    uint16_t width, height;
};

struct camd_info {
    int32_t facing;
    int32_t orientation;            /* degrees clockwise to stand upright */
    int32_t active_array[4];        /* left, top, width, height in sensor pixels */
    float sensor_size[2];           /* mm */
    float focal_length;             /* mm */
    float aperture;                 /* f-number */
    float min_focus_distance;       /* dioptres; 0 = fixed focus */
    float max_zoom;
    int32_t has_flash;
    int32_t jpeg_max_bytes;
    int32_t exposure_comp[2];       /* lowest and highest step */
    int32_t exposure_comp_step[2];  /* EV numerator, denominator */
    int32_t iso[2];
    int64_t exposure_ns[2];
    int32_t max_regions[3];         /* AE, AWB, AF regions */
    uint32_t n_fps;
    int32_t fps[CAMD_MAX_FPS][2];
    uint32_t n_yuv, n_jpeg;
    struct camd_size yuv[CAMD_MAX_SIZES];
    struct camd_size jpeg[CAMD_MAX_SIZES];
    uint8_t n_af_modes, n_ae_modes, n_awb_modes, pad;
    uint8_t af_modes[CAMD_MAX_MODES], ae_modes[CAMD_MAX_MODES], awb_modes[CAMD_MAX_MODES];
};

enum { CAMD_YUV = 0, CAMD_JPEG = 1 };

struct camd_stream {
    int32_t id;
    int32_t kind;
    int32_t width, height;
};

struct camd_configure {
    uint32_t count;
    struct camd_stream streams[CAMD_MAX_STREAMS];
};

struct camd_start {
    uint32_t count;
    int32_t streams[CAMD_MAX_STREAMS];
};

struct camd_still {
    int32_t stream;
    int32_t quality;        /* 1..100 */
    int32_t orientation;    /* 0, 90, 180 or 270 clockwise */
};

enum { CAMD_FLASH_OFF = 0, CAMD_FLASH_AUTO, CAMD_FLASH_ALWAYS, CAMD_FLASH_TORCH };
enum { CAMD_FOCUS_CONTINUOUS = 0, CAMD_FOCUS_AUTO, CAMD_FOCUS_LOCKED };

struct camd_controls {
    float zoom;
    int32_t flash;
    int32_t focus;
    uint32_t focus_trigger;
    int32_t has_point;
    float point[2];
    int32_t exposure_comp;
    int32_t fps[2];
};

struct camd_release {
    uint32_t generation;
    int32_t stream, slot;
};

struct camd_torch {
    int32_t camera;
    int32_t on;
};

struct camd_buffer {
    uint32_t generation;
    int32_t stream, slot;
    uint32_t length;
    uint32_t stride;
    uint32_t chroma_offset;
    uint32_t chroma_stride;
    uint32_t cr_first;      /* 1: NV21 (Cr, Cb), 0: NV12 (Cb, Cr) */
};

struct camd_frame {
    uint32_t generation;
    int32_t stream, slot;
    uint32_t frame;
    uint32_t bytes;         /* JPEG size; 0 for YUV */
    uint32_t pad;
    int64_t timestamp;      /* exposure start, ns */
};

enum {
    CAMD_HAS_EXPOSURE = 1 << 0,
    CAMD_HAS_AE = 1 << 1,
    CAMD_HAS_AF = 1 << 2,
    CAMD_HAS_AWB = 1 << 3,
    CAMD_HAS_FLASH = 1 << 4,
    CAMD_HAS_FOCUS_DISTANCE = 1 << 5,
};

struct camd_result {
    uint32_t frame;
    uint32_t valid;
    int64_t exposure_ns;
    int32_t iso;
    uint8_t ae_state, af_state, awb_state, flash_state;
    float focus_distance;
    uint32_t pad;
};

struct camd_shutter {
    uint32_t frame;
    int32_t stream;
    int64_t timestamp;
};

enum {
    CAMD_ERROR_DEVICE = 1,
    CAMD_ERROR_STILL = 2,
};

struct camd_error {
    int32_t code;
    int32_t stream;
    uint32_t frame;
};

#endif
