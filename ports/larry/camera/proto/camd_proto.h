/*
 * What goes over the socket between the N30's camera daemon and its one client.
 *
 * The daemon (android/larry_camd.c) is an Android program inside the Android root
 * directory; it runs the phone's own camera library.  The client is OpenHarmony's camera
 * driver host (vdi/), an OpenHarmony program.  They share the kernel and nothing else, so
 * they talk over an abstract UNIX socket of type SOCK_SEQPACKET: one message per packet,
 * a camd_head followed by the structure that belongs to the message type.
 *
 * Pictures do not travel through the socket.  The daemon hands the client the file
 * descriptor of each camera buffer once (CAMD_BUFFER), and afterwards only says which
 * buffer holds a new frame (CAMD_FRAME).  The client copies the frame out and gives the
 * buffer back (CAMD_RELEASE); until then the daemon does not reuse it.
 *
 * Both ends run on the same phone: the structures are sent as they are in memory.
 */
#ifndef LARRY_CAMD_PROTO_H
#define LARRY_CAMD_PROTO_H

#include <stdint.h>

#define CAMD_SOCKET "larry-camd"   /* the socket's name, after the leading zero byte */
#define CAMD_VERSION 1
#define CAMD_MAX_STREAMS 4
#define CAMD_MAX_SLOTS 8           /* buffers per stream */
#define CAMD_MAX_SIZES 48
#define CAMD_MAX_FPS 12
#define CAMD_MAX_MODES 8
#define CAMD_MAX_PAYLOAD 2048

enum camd_type {
    /* Client to daemon.  Each is answered by a CAMD_REPLY with the same seq, except
     * CAMD_RELEASE, which is not answered. */
    CAMD_HELLO = 1,     /* camd_hello            -> camd_hello_reply */
    CAMD_INFO,          /* camd_camera           -> camd_info */
    CAMD_OPEN,          /* camd_camera */
    CAMD_CONFIGURE,     /* camd_configure; the buffers arrive (CAMD_BUFFER) before the reply */
    CAMD_START,         /* camd_start: keep delivering frames of these streams */
    CAMD_STOP,          /* nothing: stop delivering; an accepted still is finished first */
    CAMD_STILL,         /* camd_still: one picture on a JPEG stream */
    CAMD_CONTROLS,      /* camd_controls: all of them, every time */
    CAMD_RELEASE,       /* camd_release */
    CAMD_CLOSE,         /* nothing */
    CAMD_TORCH,         /* camd_torch: the light without a camera open */

    /* Daemon to client. */
    CAMD_REPLY = 64,
    CAMD_BUFFER,        /* camd_buffer, with the buffer's file descriptor attached */
    CAMD_FRAME,         /* camd_frame */
    CAMD_RESULT,        /* camd_result */
    CAMD_SHUTTER,       /* camd_shutter: the exposure of a still has begun */
    CAMD_ERROR,         /* camd_error */
};

struct camd_head {
    uint32_t type;      /* enum camd_type */
    uint32_t seq;       /* requests: the client's choice; the reply repeats it */
    int32_t status;     /* replies: 0 or a negative errno value */
    uint32_t size;      /* bytes that follow this header */
};

struct camd_hello {
    uint32_t version;
};

struct camd_hello_reply {
    uint32_t version;
    uint32_t cameras;   /* they are numbered from 0 */
};

struct camd_camera {
    int32_t camera;
};

enum { CAMD_FACING_BACK = 0, CAMD_FACING_FRONT = 1, CAMD_FACING_OTHER = 2 };

struct camd_size {
    uint16_t width, height;
};

/* What a camera is and can do.  Mode numbers are Android's (ANDROID_CONTROL_AF_MODE_*
 * and so on); the client translates. */
struct camd_info {
    int32_t facing;
    int32_t orientation;            /* degrees to turn the picture clockwise to stand it upright */
    int32_t active_array[4];        /* left, top, width, height in sensor pixels */
    float sensor_size[2];           /* mm */
    float focal_length;             /* mm */
    float aperture;                 /* f-number */
    float min_focus_distance;       /* dioptres; 0: the focus is fixed */
    float max_zoom;
    int32_t has_flash;
    int32_t jpeg_max_bytes;
    int32_t exposure_comp[2];       /* lowest and highest step */
    int32_t exposure_comp_step[2];  /* one step in EV, as numerator and denominator */
    int32_t iso[2];
    int64_t exposure_ns[2];
    int32_t max_regions[3];         /* metering areas: exposure, white balance, focus */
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
    int32_t id;         /* the client's number for the stream */
    int32_t kind;       /* CAMD_YUV or CAMD_JPEG */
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
    int32_t quality;        /* JPEG quality, 1..100 */
    int32_t orientation;    /* 0, 90, 180 or 270: how far to turn the picture clockwise */
};

enum { CAMD_FLASH_OFF = 0, CAMD_FLASH_AUTO, CAMD_FLASH_ALWAYS, CAMD_FLASH_TORCH };
enum { CAMD_FOCUS_CONTINUOUS = 0, CAMD_FOCUS_AUTO, CAMD_FOCUS_LOCKED };

struct camd_controls {
    float zoom;                 /* 1: the whole picture */
    int32_t flash;              /* CAMD_FLASH_* */
    int32_t focus;              /* CAMD_FOCUS_* */
    uint32_t focus_trigger;     /* CAMD_FOCUS_AUTO: every change of this number focuses once */
    int32_t has_point;          /* focus and expose for a point instead of the whole picture */
    float point[2];             /* 0..1 across and down the picture as the sensor delivers it */
    int32_t exposure_comp;      /* in the camera's steps */
    int32_t fps[2];             /* 0, 0: leave it to the camera */
};

struct camd_release {
    uint32_t generation;
    int32_t stream, slot;
};

struct camd_torch {
    int32_t camera;
    int32_t on;
};

/* One camera buffer.  YUV: rows of brightness from offset 0, then at chroma_offset rows of
 * colour pairs, one pair for every 2 x 2 pixels.  JPEG: the picture starts at offset 0. */
struct camd_buffer {
    uint32_t generation;    /* counts the CAMD_CONFIGUREs; buffers of older ones are gone */
    int32_t stream, slot;
    uint32_t length;        /* bytes to map */
    uint32_t stride;        /* bytes from one brightness row to the next */
    uint32_t chroma_offset;
    uint32_t chroma_stride;
    uint32_t cr_first;      /* 1: each colour pair is Cr, Cb (NV21); 0: Cb, Cr (NV12) */
};

struct camd_frame {
    uint32_t generation;
    int32_t stream, slot;
    uint32_t frame;         /* the daemon's count of requests since the camera was opened */
    uint32_t bytes;         /* JPEG: the size of the picture; YUV: 0 */
    uint32_t pad;
    int64_t timestamp;      /* start of exposure, ns */
};

/* What the camera reported with a frame.  Only the fields named in "valid" are set. */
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
    uint8_t ae_state, af_state, awb_state, flash_state;     /* Android's numbers */
    float focus_distance;   /* dioptres */
    uint32_t pad;
};

struct camd_shutter {
    uint32_t frame;
    int32_t stream;
    int64_t timestamp;
};

enum {
    CAMD_ERROR_DEVICE = 1,  /* the camera is unusable until it is closed and opened again */
    CAMD_ERROR_STILL = 2,   /* the still that was asked for will not come */
};

struct camd_error {
    int32_t code;
    int32_t stream;
    uint32_t frame;
};

#endif
