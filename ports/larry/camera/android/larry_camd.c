/*
 * larry-camd: the N30's cameras for OpenHarmony.
 *
 *     larry-camd [--uid N]... [--socket NAME] [--service-manager] [--hal-log]
 *
 * An Android program: it runs inside the Android root directory (larry-android-root.sh),
 * linked against the phone's own bionic, and loads the phone's camera library
 * /vendor/lib64/hw/camera.qcom.so the way Android's camera provider does (the HAL3 module
 * interface).  It serves one client at a time over an abstract UNIX socket; the client is
 * OpenHarmony's camera driver host.  proto/camd_proto.h describes what they say to each
 * other.
 *
 * The client is the only one allowed in: a connection is accepted from root and from the
 * user ids given with --uid, and from nobody else.  An abstract socket has no file
 * permissions, and whoever can talk to this program can take pictures.
 *
 * Threads: the main thread serves the socket; one thread hands requests to the camera
 * library; the library calls back with results on threads of its own.  One mutex guards
 * all state, and no call into the library or into the socket is made while holding it.
 *
 * Stand-ins take the place of what the library expects around it and is not there, or is
 * not wanted: hal_env.c (service lookup), thermal_stub.c, cvface_stub.c.
 *
 * --service-manager: the library asks Android's service manager for helper services.
 * None of them exist here, but with nobody answering each question waits for ever, so
 * this program starts the phone's vendor service manager as a child of its own (it
 * answers "no such service") and ends with it.  larry-camd.sh gives the two of them binder
 * devices that nothing else on the phone can see.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/dma-buf.h>
#include <hardware/camera3.h>
#include <hardware/gralloc.h>
#include <system/camera_metadata.h>
#include <system/camera_vendor_tags.h>
#include <system/graphics.h>
#include "camd_proto.h"

int gr_alloc(int, int, int, uint64_t, const native_handle_t **);
int gr_free(const native_handle_t *);
int gr_lock(const native_handle_t *, uint64_t);
int gr_unlock(const native_handle_t *);
int gr_ycbcr(const native_handle_t *, struct android_ycbcr *);
int set_camera_metadata_vendor_ops(const vendor_tag_ops_t *);

#define YUV_BUFFERS 6           /* per stream; the library accepts up to 8 */
#define STILL_WAIT_S 6          /* how long a stop waits for a still that is on its way */

enum { FREE, WITH_LIBRARY, WITH_CLIENT };

struct buf {
    buffer_handle_t handle;
    int state;
    uint8_t *map;               /* JPEG only: to read the size the library wrote */
    size_t length;
};

struct stream {
    int id, kind;
    camera3_stream_t hal;
    int count;
    struct buf bufs[CAMD_MAX_SLOTS];
    int capacity;               /* JPEG: the size the buffer was asked for */
    struct camd_buffer layout;
};

static camera_module_t *module;
static int cameras;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t send_lock = PTHREAD_MUTEX_INITIALIZER;
static int client = -1;                 /* guarded by send_lock */

/* Guarded by "lock". */
static camera3_device_t *dev;
static int dev_id = -1;
static const camera_metadata_t *chars;  /* what the open camera can do */
static struct stream sets[2][CAMD_MAX_STREAMS];
static struct stream *streams = sets[0];
static int n_streams, which_set;
static uint32_t generation;
static int streaming, submitting, device_error;
static int repeat[CAMD_MAX_STREAMS], n_repeat;      /* indices into streams */
static struct camd_controls controls = {.zoom = 1};
static int settings_stale;              /* the next request has to carry settings */
static uint32_t focus_trigger_done;
static uint32_t frame_number;
static int still_stage;                 /* 0 none, 1 start metering, 2 metering, 3 take it */
static struct camd_still still;
static uint32_t still_frame;            /* the request that carries the still, 0: none */
static uint32_t meter_frame;            /* the request that started the metering */
static time_t meter_deadline;
static uint32_t ae_frame;               /* the newest frame an exposure state came for */
static int ae_state, ae_was_metering;
static struct {
    uint32_t frame;
    int64_t ns;
} shutters[64];

static void say(const char *format, ...)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    char line[400];
    va_list ap;
    va_start(ap, format);
    vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    fprintf(stderr, "%6ld.%03ld camd: %s\n", (long)t.tv_sec, t.tv_nsec / 1000000, line);
}

/* ------------------------------------------------------------------ the socket */

static int send_msg(uint32_t type, uint32_t seq, int32_t status, const void *payload, size_t size, int fd)
{
    struct {
        struct camd_head head;
        char payload[CAMD_MAX_PAYLOAD];
    } packet;
    if (size > sizeof(packet.payload)) {
        return -1;
    }
    packet.head = (struct camd_head){.type = type, .seq = seq, .status = status, .size = (uint32_t)size};
    if (size) {
        memcpy(packet.payload, payload, size);
    }
    struct iovec iov = {.iov_base = &packet, .iov_len = sizeof(packet.head) + size};
    union {
        char space[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } control;
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1};
    if (fd >= 0) {
        memset(&control, 0, sizeof(control));
        msg.msg_control = control.space;
        msg.msg_controllen = sizeof(control.space);
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof(int));
    }
    int rc = -1;
    pthread_mutex_lock(&send_lock);
    if (client >= 0) {
        ssize_t n;
        do {
            n = sendmsg(client, &msg, MSG_NOSIGNAL);
        } while (n < 0 && errno == EINTR);
        rc = n < 0 ? -1 : 0;
        if (rc) {       /* a client that does not take its messages is treated as gone */
            say("message %u not sent (%s), dropping the client", type, strerror(errno));
            shutdown(client, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&send_lock);
    return rc;
}

static void reply(const struct camd_head *to, int status, const void *payload, size_t size)
{
    send_msg(CAMD_REPLY, to->seq, status, payload, size, -1);
}

/* ------------------------------------------------------------------ settings */

static void set_entry(camera_metadata_t *m, uint32_t tag, const void *data, size_t count)
{
    camera_metadata_entry_t e;
    int rc = find_camera_metadata_entry(m, tag, &e) == 0 ? update_camera_metadata_entry(m, e.index, data, count, NULL)
                                                         : add_camera_metadata_entry(m, tag, data, count);
    if (rc) {
        say("setting %#x not taken: %d", tag, rc);
    }
}

/* A copy of the library's settings with room for the entries added here. */
static camera_metadata_t *roomy_copy(const camera_metadata_t *from)
{
    if (!from) {
        return NULL;
    }
    camera_metadata_t *m = allocate_camera_metadata(get_camera_metadata_entry_count(from) + 32,
                                                    get_camera_metadata_data_count(from) + 1024);
    if (m && append_camera_metadata(m, from)) {
        free_camera_metadata(m);
        m = NULL;
    }
    return m;
}

static int in_list(uint32_t tag, uint8_t value)
{
    camera_metadata_ro_entry_t e;
    if (chars && find_camera_metadata_ro_entry(chars, tag, &e) == 0) {
        for (size_t i = 0; i < e.count; i++) {
            if (e.data.u8[i] == value) {
                return 1;
            }
        }
    }
    return 0;
}

/* The client's controls, written into settings for the library.  af_trigger and
 * ae_trigger are for this one request. */
static void apply_controls(camera_metadata_t *m, const struct camd_controls *c, uint8_t af_trigger, uint8_t ae_trigger)
{
    camera_metadata_ro_entry_t e;
    int32_t aw = 0, ah = 0;
    if (chars && find_camera_metadata_ro_entry(chars, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4) {
        aw = e.data.i32[2];
        ah = e.data.i32[3];
    }
    float zoom = c->zoom;
    if (chars && find_camera_metadata_ro_entry(chars, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1 &&
        zoom > e.data.f[0]) {
        zoom = e.data.f[0];
    }
    if (!(zoom >= 1)) {
        zoom = 1;
    }
    /* Zoom is a window in the middle of the sensor. */
    int32_t crop[4] = {0, 0, aw, ah};
    if (aw && ah) {
        crop[2] = (int32_t)(aw / zoom);
        crop[3] = (int32_t)(ah / zoom);
        crop[0] = (aw - crop[2]) / 2;
        crop[1] = (ah - crop[3]) / 2;
        set_entry(m, ANDROID_SCALER_CROP_REGION, crop, 4);
    }

    uint8_t ae_mode = c->flash == CAMD_FLASH_AUTO     ? ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH
                      : c->flash == CAMD_FLASH_ALWAYS ? ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH
                                                      : ANDROID_CONTROL_AE_MODE_ON;
    if (!in_list(ANDROID_CONTROL_AE_AVAILABLE_MODES, ae_mode)) {
        ae_mode = ANDROID_CONTROL_AE_MODE_ON;
    }
    uint8_t flash_mode = c->flash == CAMD_FLASH_TORCH ? ANDROID_FLASH_MODE_TORCH : ANDROID_FLASH_MODE_OFF;
    set_entry(m, ANDROID_CONTROL_AE_MODE, &ae_mode, 1);
    set_entry(m, ANDROID_FLASH_MODE, &flash_mode, 1);
    set_entry(m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &ae_trigger, 1);

    uint8_t af_mode = c->focus == CAMD_FOCUS_CONTINUOUS ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE : ANDROID_CONTROL_AF_MODE_AUTO;
    if (in_list(ANDROID_CONTROL_AF_AVAILABLE_MODES, af_mode)) {        /* a fixed lens has neither */
        set_entry(m, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
        set_entry(m, ANDROID_CONTROL_AF_TRIGGER, &af_trigger, 1);
    }

    /* A point to focus and expose for: a square a tenth of the picture wide around it.
     * The picture is the zoom window cut to the shape of the first running stream. */
    int32_t area[5] = {0, 0, 0, 0, 0};
    if (c->has_point && aw && ah && n_repeat) {
        const struct stream *s = &streams[repeat[0]];
        double shape = (double)s->hal.width / (double)s->hal.height;
        double w = crop[2], h = crop[3];
        if (w / h > shape) {
            w = h * shape;
        } else {
            h = w / shape;
        }
        double x = crop[0] + (crop[2] - w) / 2 + c->point[0] * w, y = crop[1] + (crop[3] - h) / 2 + c->point[1] * h;
        double half = w / 20;
        area[0] = (int32_t)(x - half < 0 ? 0 : x - half);
        area[1] = (int32_t)(y - half < 0 ? 0 : y - half);
        area[2] = (int32_t)(x + half > aw - 1 ? aw - 1 : x + half);
        area[3] = (int32_t)(y + half > ah - 1 ? ah - 1 : y + half);
        area[4] = 1000;
    }
    if (chars && find_camera_metadata_ro_entry(chars, ANDROID_CONTROL_MAX_REGIONS, &e) == 0 && e.count == 3) {
        if (e.data.i32[0] > 0) {
            set_entry(m, ANDROID_CONTROL_AE_REGIONS, area, 5);
        }
        if (e.data.i32[2] > 0) {
            set_entry(m, ANDROID_CONTROL_AF_REGIONS, area, 5);
        }
    }

    int32_t comp = c->exposure_comp;
    if (chars && find_camera_metadata_ro_entry(chars, ANDROID_CONTROL_AE_COMPENSATION_RANGE, &e) == 0 && e.count == 2) {
        comp = comp < e.data.i32[0] ? e.data.i32[0] : comp > e.data.i32[1] ? e.data.i32[1] : comp;
        set_entry(m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &comp, 1);
    }
    if (c->fps[1] > 0 && chars && find_camera_metadata_ro_entry(chars, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        for (size_t i = 0; i + 1 < e.count; i += 2) {      /* only a range the camera lists */
            if (e.data.i32[i] == c->fps[0] && e.data.i32[i + 1] == c->fps[1]) {
                set_entry(m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, c->fps, 2);
                break;
            }
        }
    }
}

/* ------------------------------------------------------------------ buffers */

static void sync_for_read(int fd, int start)
{
    struct dma_buf_sync s = {.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ};
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

/*
 * How large a buffer for a JPEG of w x h has to be.  Android's camera service scales the
 * camera's largest JPEG by the picture's area, with a floor of 256 kB plus the size
 * record, and asks for a buffer that many bytes "wide" and 1 high.  The library works out
 * the same number to find the end of the buffer, where it writes the size of the picture:
 * with any other size it writes that record somewhere else.  So the arithmetic here is
 * Android's (Camera3Device::getJpegBufferSize), single precision included.
 */
static int jpeg_buffer_size(const camera_metadata_t *m, int w, int h)
{
    camera_metadata_ro_entry_t e;
    if (!m || find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) || e.count != 1) {
        return 0;
    }
    long largest = e.data.i32[0], floor_size = 256 * 1024 + (long)sizeof(struct camera3_jpeg_blob);
    long max_area = 0;
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == 0) {
        for (size_t i = 0; i + 3 < e.count; i += 4) {
            long area = (long)e.data.i32[i + 1] * e.data.i32[i + 2];
            if (e.data.i32[i] == HAL_PIXEL_FORMAT_BLOB && e.data.i32[i + 3] == 0 && area > max_area) {
                max_area = area;
            }
        }
    }
    if (!max_area || largest <= floor_size) {
        return (int)largest;
    }
    float scale = (float)((long)w * h) / (float)max_area;
    long size = (long)(scale * (float)(largest - floor_size) + (float)floor_size);
    return (int)(size > largest ? largest : size);
}

static void free_set(struct stream *set)
{
    for (int i = 0; i < CAMD_MAX_STREAMS; i++) {
        for (int k = 0; k < set[i].count; k++) {
            struct buf *b = &set[i].bufs[k];
            if (b->map) {
                munmap(b->map, b->length);
            }
            if (b->handle) {
                gr_free(b->handle);
            }
        }
    }
    memset(set, 0, sizeof(sets[0]));
}

/* Buffers for a stream the library has just accepted.  Returns 0 or a negative errno. */
static int make_buffers(struct stream *s)
{
    int jpeg = s->kind == CAMD_JPEG;
    s->count = jpeg ? 1 : (int)(s->hal.max_buffers && s->hal.max_buffers < YUV_BUFFERS ? s->hal.max_buffers : YUV_BUFFERS);
    uint64_t usage = s->hal.usage | GRALLOC_USAGE_SW_READ_OFTEN;
    for (int k = 0; k < s->count; k++) {
        struct buf *b = &s->bufs[k];
        int rc = jpeg ? gr_alloc(s->capacity, 1, HAL_PIXEL_FORMAT_BLOB, usage, &b->handle)
                      : gr_alloc((int)s->hal.width, (int)s->hal.height, s->hal.format, usage, &b->handle);
        if (rc || !b->handle || b->handle->numFds < 1) {
            say("no buffer %d for stream %d: %d", k, s->id, rc);
            return -ENOMEM;
        }
        off_t length = lseek(b->handle->data[0], 0, SEEK_END);
        if (length <= 0) {
            return -EIO;
        }
        b->length = (size_t)length;
        b->state = FREE;
        if (jpeg) {
            void *p = mmap(NULL, b->length, PROT_READ, MAP_SHARED, b->handle->data[0], 0);
            if (p == MAP_FAILED || (size_t)s->capacity > b->length) {
                return -EIO;
            }
            b->map = p;
        }
    }
    s->layout.stream = s->id;
    s->layout.length = (uint32_t)s->bufs[0].length;
    if (!jpeg) {        /* where the planes are; the same for every buffer of the stream */
        struct android_ycbcr yuv = {0};
        if (gr_lock(s->bufs[0].handle, GRALLOC_USAGE_SW_READ_OFTEN)) {
            return -EIO;
        }
        int rc = gr_ycbcr(s->bufs[0].handle, &yuv);
        gr_unlock(s->bufs[0].handle);
        const uint8_t *y = yuv.y, *cb = yuv.cb, *cr = yuv.cr;
        if (rc || !y || !cb || !cr || yuv.chroma_step != 2 || (cb != cr + 1 && cr != cb + 1)) {
            say("stream %d: a buffer layout this program does not handle (step %zu)", s->id, yuv.chroma_step);
            return -ENOTSUP;
        }
        s->layout.stride = (uint32_t)yuv.ystride;
        s->layout.chroma_stride = (uint32_t)yuv.cstride;
        s->layout.cr_first = cr < cb;
        s->layout.chroma_offset = (uint32_t)((cr < cb ? cr : cb) - y);
    }
    return 0;
}

static struct buf *free_buffer(struct stream *s)
{
    for (int k = 0; k < s->count; k++) {
        if (s->bufs[k].state == FREE) {
            return &s->bufs[k];
        }
    }
    return NULL;
}

static int with_library(void)
{
    int n = 0;
    for (int i = 0; i < n_streams; i++) {
        for (int k = 0; k < streams[i].count; k++) {
            n += streams[i].bufs[k].state == WITH_LIBRARY;
        }
    }
    return n;
}

static struct stream *jpeg_stream(int id)
{
    for (int i = 0; i < n_streams; i++) {
        if (streams[i].kind == CAMD_JPEG && (id < 0 || streams[i].id == id)) {
            return &streams[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ requests */

static void wait_until(time_t deadline)
{
    struct timespec t = {.tv_sec = deadline};
    pthread_cond_timedwait(&changed, &lock, &t);
}

/*
 * The one thread that hands requests to the library.  While frames are wanted it keeps
 * as many requests under way as there are free buffers; the library takes them at the
 * sensor's pace.  A still goes in between as one request with the JPEG buffer added.
 * With the flash enabled the still waits for the exposure metering the library needs for
 * it (Android's "precapture" sequence).
 */
static void *request_thread(void *arg)
{
    (void)arg;
    camera_metadata_t *preview = NULL, *shot = NULL;
    camera3_device_t *made_for = NULL;
    uint32_t made_at = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        if (dev != made_for || generation != made_at) {    /* another camera or other streams: start afresh */
            free_camera_metadata(preview);
            free_camera_metadata(shot);
            preview = shot = NULL;
            made_for = dev;
            made_at = generation;
            settings_stale = 1;
        }
        if (!dev || device_error || !(streaming || still_stage)) {
            pthread_cond_wait(&changed, &lock);
            continue;
        }
        if (still_stage == 2) {         /* metering: done when the exposure state says so */
            int done = ae_frame > meter_frame && ae_state != ANDROID_CONTROL_AE_STATE_PRECAPTURE &&
                       (ae_was_metering || ae_frame >= meter_frame + 10);
            if (done || time(NULL) >= meter_deadline || !streaming) {
                still_stage = 3;
            }
        }
        struct stream *js = still_stage == 3 ? jpeg_stream(still.stream) : NULL;
        if (still_stage == 3 && !js) {
            still_stage = 0;
            continue;
        }
        int ready = !js || free_buffer(js) != NULL;
        for (int i = 0; streaming && i < n_repeat; i++) {
            ready = ready && free_buffer(&streams[repeat[i]]) != NULL;
        }
        if (!ready) {
            if (still_stage == 2) {
                wait_until(time(NULL) + 1);
            } else {
                pthread_cond_wait(&changed, &lock);
            }
            continue;
        }
        if (!preview) {
            camera3_device_t *d = dev;
            submitting = 1;             /* keeps the camera open while the lock is not held */
            pthread_mutex_unlock(&lock);
            const camera_metadata_t *t = d->ops->construct_default_request_settings(d, CAMERA3_TEMPLATE_PREVIEW);
            const camera_metadata_t *u = d->ops->construct_default_request_settings(d, CAMERA3_TEMPLATE_STILL_CAPTURE);
            pthread_mutex_lock(&lock);
            submitting = 0;
            pthread_cond_broadcast(&changed);
            preview = roomy_copy(t);
            shot = roomy_copy(u ? u : t);
            if (!preview || !shot) {
                say("the camera gave no default settings");
                free_camera_metadata(preview);
                free_camera_metadata(shot);
                preview = shot = NULL;
                device_error = 1;
            }
            continue;                   /* things may have changed meanwhile: look again */
        }

        camera3_stream_buffer_t out[CAMD_MAX_STREAMS + 1];
        struct buf *taken[CAMD_MAX_STREAMS + 1];
        uint32_t n = 0;
        for (int i = 0; streaming && i < n_repeat; i++) {
            struct stream *s = &streams[repeat[i]];
            taken[n] = free_buffer(s);
            out[n] = (camera3_stream_buffer_t){.stream = &s->hal, .buffer = &taken[n]->handle, .acquire_fence = -1, .release_fence = -1};
            n++;
        }
        const camera_metadata_t *settings = NULL;
        uint32_t frame = ++frame_number;
        if (js) {
            taken[n] = free_buffer(js);
            out[n] = (camera3_stream_buffer_t){.stream = &js->hal, .buffer = &taken[n]->handle, .acquire_fence = -1, .release_fence = -1};
            n++;
            apply_controls(shot, &controls, ANDROID_CONTROL_AF_TRIGGER_IDLE, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
            uint8_t quality = (uint8_t)(still.quality < 1 ? 1 : still.quality > 100 ? 100 : still.quality);
            int32_t turn = still.orientation;
            set_entry(shot, ANDROID_JPEG_QUALITY, &quality, 1);
            set_entry(shot, ANDROID_JPEG_ORIENTATION, &turn, 1);
            settings = shot;
            settings_stale = 1;         /* the frames after it are preview frames again */
            still_stage = 0;
            still_frame = frame;
        } else {
            uint8_t af = ANDROID_CONTROL_AF_TRIGGER_IDLE, ae = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
            int once = 0;
            if (controls.focus == CAMD_FOCUS_AUTO && controls.focus_trigger != focus_trigger_done) {
                focus_trigger_done = controls.focus_trigger;
                af = ANDROID_CONTROL_AF_TRIGGER_START;
                once = 1;
            }
            if (still_stage == 1) {
                ae = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START;
                once = 1;
                still_stage = 2;
                meter_frame = frame;
                meter_deadline = time(NULL) + 4;
                ae_was_metering = 0;
            }
            if (settings_stale || once) {
                apply_controls(preview, &controls, af, ae);
                settings = preview;
                settings_stale = once;  /* a trigger is for one request: the next takes it back */
            }
        }
        for (uint32_t i = 0; i < n; i++) {
            taken[i]->state = WITH_LIBRARY;
        }
        camera3_capture_request_t request = {.frame_number = frame, .settings = settings, .num_output_buffers = n, .output_buffers = out};
        camera3_device_t *d = dev;
        submitting = 1;
        pthread_mutex_unlock(&lock);
        int rc = d->ops->process_capture_request(d, &request);
        pthread_mutex_lock(&lock);
        submitting = 0;
        if (rc) {
            say("request %u refused: %d", frame, rc);
            for (uint32_t i = 0; i < n; i++) {
                taken[i]->state = FREE;
            }
            int lost_still = still_frame == frame;
            if (lost_still) {
                still_frame = 0;
            }
            streaming = 0;
            device_error = 1;
            pthread_mutex_unlock(&lock);
            if (lost_still) {
                struct camd_error e = {.code = CAMD_ERROR_STILL, .stream = still.stream, .frame = frame};
                send_msg(CAMD_ERROR, 0, 0, &e, sizeof(e), -1);
            }
            struct camd_error e = {.code = CAMD_ERROR_DEVICE, .stream = -1, .frame = frame};
            send_msg(CAMD_ERROR, 0, 0, &e, sizeof(e), -1);
            pthread_mutex_lock(&lock);
        }
        pthread_cond_broadcast(&changed);
    }
    return NULL;
}

/* ------------------------------------------------------------------ what comes back */

static int64_t shutter_time(uint32_t frame)
{
    return shutters[frame % 64].frame == frame ? shutters[frame % 64].ns : 0;
}

static void on_result(const camera3_callback_ops_t *ops, const camera3_capture_result_t *r)
{
    (void)ops;
    if (r->result) {
        struct camd_result out = {.frame = r->frame_number};
        camera_metadata_ro_entry_t e;
        if (find_camera_metadata_ro_entry(r->result, ANDROID_SENSOR_EXPOSURE_TIME, &e) == 0 && e.count == 1) {
            out.exposure_ns = e.data.i64[0];
            out.valid |= CAMD_HAS_EXPOSURE;
            if (find_camera_metadata_ro_entry(r->result, ANDROID_SENSOR_SENSITIVITY, &e) == 0 && e.count == 1) {
                out.iso = e.data.i32[0];
            }
        }
        if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AE_STATE, &e) == 0 && e.count == 1) {
            out.ae_state = e.data.u8[0];
            out.valid |= CAMD_HAS_AE;
        }
        if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AF_STATE, &e) == 0 && e.count == 1) {
            out.af_state = e.data.u8[0];
            out.valid |= CAMD_HAS_AF;
        }
        if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AWB_STATE, &e) == 0 && e.count == 1) {
            out.awb_state = e.data.u8[0];
            out.valid |= CAMD_HAS_AWB;
        }
        if (find_camera_metadata_ro_entry(r->result, ANDROID_FLASH_STATE, &e) == 0 && e.count == 1) {
            out.flash_state = e.data.u8[0];
            out.valid |= CAMD_HAS_FLASH;
        }
        if (find_camera_metadata_ro_entry(r->result, ANDROID_LENS_FOCUS_DISTANCE, &e) == 0 && e.count == 1) {
            out.focus_distance = e.data.f[0];
            out.valid |= CAMD_HAS_FOCUS_DISTANCE;
        }
        if (out.valid & CAMD_HAS_AE) {
            pthread_mutex_lock(&lock);
            if (r->frame_number >= ae_frame) {
                ae_frame = r->frame_number;
                ae_state = out.ae_state;
                if (r->frame_number > meter_frame && out.ae_state == ANDROID_CONTROL_AE_STATE_PRECAPTURE) {
                    ae_was_metering = 1;
                }
                if (still_stage == 2) {
                    pthread_cond_broadcast(&changed);
                }
            }
            pthread_mutex_unlock(&lock);
        }
        if (out.valid) {
            send_msg(CAMD_RESULT, 0, 0, &out, sizeof(out), -1);
        }
    }
    for (uint32_t i = 0; i < r->num_output_buffers; i++) {
        const camera3_stream_buffer_t *sb = &r->output_buffers[i];
        int ok = sb->status == CAMERA3_BUFFER_STATUS_OK;
        if (sb->release_fence >= 0) {       /* the library is still writing: wait for it */
            struct pollfd fd = {.fd = sb->release_fence, .events = POLLIN};
            int ready;
            do {
                ready = poll(&fd, 1, 3000);
            } while (ready < 0 && errno == EINTR);
            close(fd.fd);
            ok = ok && ready == 1;
        }
        pthread_mutex_lock(&lock);
        struct stream *s = NULL;
        struct buf *b = NULL;
        for (int j = 0; j < n_streams && !b; j++) {
            for (int k = 0; k < streams[j].count; k++) {
                if (sb->buffer == &streams[j].bufs[k].handle) {
                    s = &streams[j];
                    b = &streams[j].bufs[k];
                    break;
                }
            }
        }
        if (!b) {
            pthread_mutex_unlock(&lock);
            say("a buffer came back that is not ours (frame %u)", r->frame_number);
            continue;
        }
        struct camd_frame f = {.generation = generation, .stream = s->id, .slot = (int32_t)(b - s->bufs),
            .frame = r->frame_number, .timestamp = shutter_time(r->frame_number)};
        int is_still = s->kind == CAMD_JPEG;
        if (is_still) {
            if (ok) {       /* the size is in a record at the end of the buffer */
                struct camera3_jpeg_blob tail;
                sync_for_read(b->handle->data[0], 1);
                memcpy(&tail, b->map + s->capacity - sizeof(tail), sizeof(tail));
                sync_for_read(b->handle->data[0], 0);
                ok = tail.jpeg_blob_id == CAMERA3_JPEG_BLOB_ID && tail.jpeg_size > 4 && tail.jpeg_size <= s->capacity - sizeof(tail);
                f.bytes = ok ? tail.jpeg_size : 0;
            }
            if (still_frame == r->frame_number) {
                still_frame = 0;
            }
        } else {
            ok = ok && streaming;       /* frames that arrive after a stop are not wanted */
        }
        b->state = ok ? WITH_CLIENT : FREE;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
        if (ok) {
            if (send_msg(CAMD_FRAME, 0, 0, &f, sizeof(f), -1)) {
                pthread_mutex_lock(&lock);
                if (f.generation == generation && b->state == WITH_CLIENT) {
                    b->state = FREE;
                    pthread_cond_broadcast(&changed);
                }
                pthread_mutex_unlock(&lock);
            }
        } else if (is_still) {
            say("the still of frame %u did not come out", r->frame_number);
            struct camd_error e = {.code = CAMD_ERROR_STILL, .stream = f.stream, .frame = r->frame_number};
            send_msg(CAMD_ERROR, 0, 0, &e, sizeof(e), -1);
        }
    }
}

static void on_notify(const camera3_callback_ops_t *ops, const camera3_notify_msg_t *msg)
{
    (void)ops;
    if (msg->type == CAMERA3_MSG_SHUTTER) {
        uint32_t frame = msg->message.shutter.frame_number;
        pthread_mutex_lock(&lock);
        shutters[frame % 64].frame = frame;
        shutters[frame % 64].ns = (int64_t)msg->message.shutter.timestamp;
        int is_still = frame == still_frame;
        int stream = still.stream;
        pthread_mutex_unlock(&lock);
        if (is_still) {
            struct camd_shutter s = {.frame = frame, .stream = stream, .timestamp = (int64_t)msg->message.shutter.timestamp};
            send_msg(CAMD_SHUTTER, 0, 0, &s, sizeof(s), -1);
        }
    } else if (msg->type == CAMERA3_MSG_ERROR) {
        int code = msg->message.error.error_code;
        if (code == CAMERA3_MSG_ERROR_DEVICE) {
            say("the library reports the camera as failed (frame %u)", msg->message.error.frame_number);
            pthread_mutex_lock(&lock);
            device_error = 1;
            streaming = 0;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
            struct camd_error e = {.code = CAMD_ERROR_DEVICE, .stream = -1, .frame = msg->message.error.frame_number};
            send_msg(CAMD_ERROR, 0, 0, &e, sizeof(e), -1);
        }
        /* Errors of one request or buffer: the buffers come back marked, see on_result. */
    }
}

static const camera3_callback_ops_t callbacks = {.process_capture_result = on_result, .notify = on_notify};

/* ------------------------------------------------------------------ commands */

/* Stops the frames and returns with no buffer in the library's hands.  Lock held. */
static void stop_locked(void)
{
    time_t deadline = time(NULL) + STILL_WAIT_S;
    while (dev && !device_error && (still_stage || still_frame) && time(NULL) < deadline) {
        wait_until(time(NULL) + 1);       /* a still that was accepted is finished first */
    }
    streaming = 0;
    still_stage = 0;
    pthread_cond_broadcast(&changed);
    while (submitting) {
        pthread_cond_wait(&changed, &lock);
    }
    if (dev && with_library()) {
        camera3_device_t *d = dev;
        pthread_mutex_unlock(&lock);
        int rc = d->ops->flush(d);
        pthread_mutex_lock(&lock);
        deadline = time(NULL) + 4;
        while (with_library() && time(NULL) < deadline) {
            wait_until(time(NULL) + 1);
        }
        if (with_library()) {
            say("flush %d left %d buffers with the library", rc, with_library());
            device_error = 1;
        }
    }
    still_frame = 0;
}

static void close_locked(void)
{
    if (!dev) {
        return;
    }
    stop_locked();
    camera3_device_t *d = dev;
    pthread_mutex_unlock(&lock);
    int rc = d->common.close(&d->common);
    pthread_mutex_lock(&lock);
    say("camera %d closed: %d", dev_id, rc);
    dev = NULL;
    dev_id = -1;
    chars = NULL;
    free_set(sets[0]);
    free_set(sets[1]);
    n_streams = n_repeat = 0;
    generation++;
    device_error = 0;
    pthread_cond_broadcast(&changed);
}

static int do_open(int id)
{
    if (id < 0 || id >= cameras) {
        return -EINVAL;
    }
    pthread_mutex_lock(&lock);
    if (dev && dev_id == id && !device_error) {
        pthread_mutex_unlock(&lock);
        return 0;
    }
    close_locked();
    pthread_mutex_unlock(&lock);

    struct camera_info info = {0};
    char name[12];
    snprintf(name, sizeof(name), "%d", id);
    hw_device_t *hw = NULL;
    int rc = module->get_camera_info(id, &info);
    rc = rc ? rc : module->common.methods->open(&module->common, name, &hw);
    if (rc || !hw) {
        say("camera %d does not open: %d", id, rc);
        return rc < 0 ? rc : -EIO;
    }
    camera3_device_t *d = (camera3_device_t *)hw;
    rc = d->ops->initialize(d, &callbacks);
    if (rc) {
        say("camera %d does not initialise: %d", id, rc);
        hw->close(hw);
        return rc < 0 ? rc : -EIO;
    }
    pthread_mutex_lock(&lock);
    dev = d;
    dev_id = id;
    chars = info.static_camera_characteristics;
    frame_number = 0;
    still_stage = 0;
    still_frame = 0;
    ae_frame = meter_frame = 0;
    controls = (struct camd_controls){.zoom = 1};
    focus_trigger_done = 0;
    memset(shutters, 0, sizeof(shutters));
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    say("camera %d open", id);
    return 0;
}

static int do_configure(const struct camd_configure *c)
{
    if (c->count < 1 || c->count > CAMD_MAX_STREAMS) {
        return -EINVAL;
    }
    pthread_mutex_lock(&lock);
    if (!dev || device_error) {
        pthread_mutex_unlock(&lock);
        return -ENODEV;
    }
    stop_locked();
    n_repeat = 0;
    struct stream *set = sets[!which_set];
    free_set(set);
    camera3_stream_t *list[CAMD_MAX_STREAMS];
    for (uint32_t i = 0; i < c->count; i++) {
        struct stream *s = &set[i];
        s->id = c->streams[i].id;
        s->kind = c->streams[i].kind;
        s->hal.stream_type = CAMERA3_STREAM_OUTPUT;
        s->hal.width = (uint32_t)c->streams[i].width;
        s->hal.height = (uint32_t)c->streams[i].height;
        s->hal.format = s->kind == CAMD_JPEG ? HAL_PIXEL_FORMAT_BLOB : HAL_PIXEL_FORMAT_YCbCr_420_888;
        s->hal.usage = GRALLOC_USAGE_SW_READ_OFTEN;
        s->hal.data_space = HAL_DATASPACE_V0_JFIF;
        s->hal.rotation = CAMERA3_STREAM_ROTATION_0;
        if (s->kind == CAMD_JPEG) {
            s->capacity = jpeg_buffer_size(chars, c->streams[i].width, c->streams[i].height);
        }
        list[i] = &s->hal;
    }
    camera3_device_t *d = dev;
    pthread_mutex_unlock(&lock);

    camera3_stream_configuration_t config = {.num_streams = c->count, .streams = list};
    int rc = d->ops->configure_streams(d, &config);
    for (uint32_t i = 0; !rc && i < c->count; i++) {
        rc = make_buffers(&set[i]);
    }

    pthread_mutex_lock(&lock);
    if (rc) {       /* the streams the camera had before are not to be trusted either */
        say("streams not accepted: %d", rc);
        free_set(set);
        free_set(streams);
        n_streams = 0;
        generation++;
        pthread_mutex_unlock(&lock);
        return rc < 0 ? rc : -EIO;
    }
    free_set(streams);
    streams = set;
    which_set = !which_set;
    n_streams = (int)c->count;
    generation++;
    for (int i = 0; i < n_streams; i++) {
        struct stream *s = &streams[i];
        s->layout.generation = generation;
        say("stream %d: %ux%u %s, %d buffers of %u bytes", s->id, s->hal.width, s->hal.height,
            s->kind == CAMD_JPEG ? "JPEG" : s->layout.cr_first ? "NV21" : "NV12", s->count, s->layout.length);
    }
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    /* Only this thread changes the set of streams, so it may be read here without the lock. */
    for (int i = 0; i < n_streams; i++) {
        for (int k = 0; k < streams[i].count; k++) {
            struct camd_buffer b = streams[i].layout;
            b.slot = k;
            send_msg(CAMD_BUFFER, 0, 0, &b, sizeof(b), streams[i].bufs[k].handle->data[0]);
        }
    }
    return 0;
}

static int do_start(const struct camd_start *c)
{
    if (c->count < 1 || c->count > CAMD_MAX_STREAMS) {
        return -EINVAL;
    }
    pthread_mutex_lock(&lock);
    int rc = !dev || device_error ? -ENODEV : 0;
    int list[CAMD_MAX_STREAMS];
    for (uint32_t i = 0; !rc && i < c->count; i++) {
        list[i] = -1;
        for (int j = 0; j < n_streams; j++) {
            if (streams[j].id == c->streams[i] && streams[j].kind == CAMD_YUV) {
                list[i] = j;
            }
        }
        rc = list[i] < 0 ? -EINVAL : 0;
    }
    if (!rc) {
        if (streaming) {        /* a different set of streams: no request may be half-way */
            streaming = 0;
            while (submitting) {
                pthread_cond_wait(&changed, &lock);
            }
        }
        memcpy(repeat, list, sizeof(list));
        n_repeat = (int)c->count;
        streaming = 1;
        settings_stale = 1;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static int do_still(const struct camd_still *c)
{
    pthread_mutex_lock(&lock);
    int rc = !dev || device_error ? -ENODEV : !jpeg_stream(c->stream) ? -EINVAL : still_stage || still_frame ? -EBUSY : 0;
    if (!rc) {
        still = *c;
        /* With the flash enabled the camera has to meter with it first, and that needs frames. */
        int meter = streaming && (controls.flash == CAMD_FLASH_AUTO || controls.flash == CAMD_FLASH_ALWAYS);
        still_stage = meter ? 1 : 3;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static void do_release(const struct camd_release *c)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; c->generation == generation && i < n_streams; i++) {
        if (streams[i].id == c->stream && c->slot >= 0 && c->slot < streams[i].count &&
            streams[i].bufs[c->slot].state == WITH_CLIENT) {
            streams[i].bufs[c->slot].state = FREE;
            pthread_cond_broadcast(&changed);
        }
    }
    pthread_mutex_unlock(&lock);
}

static void add_size(struct camd_size *list, uint32_t *n, int w, int h)
{
    for (uint32_t i = 0; i < *n; i++) {
        if (list[i].width == w && list[i].height == h) {
            return;
        }
    }
    if (*n < CAMD_MAX_SIZES && w > 0 && h > 0 && w < 65536 && h < 65536) {
        list[*n].width = (uint16_t)w;
        list[*n].height = (uint16_t)h;
        (*n)++;
    }
}

static uint8_t copy_modes(const camera_metadata_t *m, uint32_t tag, uint8_t *out)
{
    camera_metadata_ro_entry_t e;
    uint8_t n = 0;
    if (find_camera_metadata_ro_entry(m, tag, &e) == 0) {
        for (size_t i = 0; i < e.count && n < CAMD_MAX_MODES; i++) {
            out[n++] = e.data.u8[i];
        }
    }
    return n;
}

/* How far a camera's pictures have to be turned clockwise to stand upright on the phone
 * held upright.  The library says it twice: in the camera's description, which is what
 * Android goes by, and in the older camera_info.  The description counts. */
static int orientation_of(const struct camera_info *info, int *described)
{
    camera_metadata_ro_entry_t e;
    int turn = info->orientation;
    *described = -1;
    if (info->static_camera_characteristics &&
        find_camera_metadata_ro_entry(info->static_camera_characteristics, ANDROID_SENSOR_ORIENTATION, &e) == 0 && e.count == 1) {
        *described = e.data.i32[0];
        turn = *described;
    }
    return ((turn % 360) + 360) % 360;
}

static int do_info(int id, struct camd_info *out)
{
    struct camera_info info = {0};
    memset(out, 0, sizeof(*out));
    if (id < 0 || id >= cameras || module->get_camera_info(id, &info) || !info.static_camera_characteristics) {
        return -EINVAL;
    }
    const camera_metadata_t *m = info.static_camera_characteristics;
    camera_metadata_ro_entry_t e;
    int described;
    out->facing = info.facing == CAMERA_FACING_BACK ? CAMD_FACING_BACK : info.facing == CAMERA_FACING_FRONT ? CAMD_FACING_FRONT : CAMD_FACING_OTHER;
    out->orientation = orientation_of(&info, &described);
    out->max_zoom = 1;
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4) {
        memcpy(out->active_array, e.data.i32, sizeof(out->active_array));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, &e) == 0 && e.count == 2) {
        memcpy(out->sensor_size, e.data.f, sizeof(out->sensor_size));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e) == 0 && e.count >= 1) {
        out->focal_length = e.data.f[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_AVAILABLE_APERTURES, &e) == 0 && e.count >= 1) {
        out->aperture = e.data.f[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &e) == 0 && e.count == 1) {
        out->min_focus_distance = e.data.f[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1) {
        out->max_zoom = e.data.f[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &e) == 0 && e.count == 1) {
        out->has_flash = e.data.u8[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1) {
        out->jpeg_max_bytes = e.data.i32[0];
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_COMPENSATION_RANGE, &e) == 0 && e.count == 2) {
        memcpy(out->exposure_comp, e.data.i32, sizeof(out->exposure_comp));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_COMPENSATION_STEP, &e) == 0 && e.count == 1) {
        out->exposure_comp_step[0] = e.data.r[0].numerator;
        out->exposure_comp_step[1] = e.data.r[0].denominator;
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, &e) == 0 && e.count == 2) {
        memcpy(out->iso, e.data.i32, sizeof(out->iso));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, &e) == 0 && e.count == 2) {
        memcpy(out->exposure_ns, e.data.i64, sizeof(out->exposure_ns));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_MAX_REGIONS, &e) == 0 && e.count == 3) {
        memcpy(out->max_regions, e.data.i32, sizeof(out->max_regions));
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        for (size_t i = 0; i + 1 < e.count && out->n_fps < CAMD_MAX_FPS; i += 2) {
            out->fps[out->n_fps][0] = e.data.i32[i];
            out->fps[out->n_fps][1] = e.data.i32[i + 1];
            out->n_fps++;
        }
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == 0) {
        for (size_t i = 0; i + 3 < e.count; i += 4) {
            if (e.data.i32[i + 3]) {
                continue;       /* an input, not an output */
            }
            if (e.data.i32[i] == HAL_PIXEL_FORMAT_YCbCr_420_888) {
                add_size(out->yuv, &out->n_yuv, e.data.i32[i + 1], e.data.i32[i + 2]);
            } else if (e.data.i32[i] == HAL_PIXEL_FORMAT_BLOB) {
                add_size(out->jpeg, &out->n_jpeg, e.data.i32[i + 1], e.data.i32[i + 2]);
            }
        }
    }
    out->n_af_modes = copy_modes(m, ANDROID_CONTROL_AF_AVAILABLE_MODES, out->af_modes);
    out->n_ae_modes = copy_modes(m, ANDROID_CONTROL_AE_AVAILABLE_MODES, out->ae_modes);
    out->n_awb_modes = copy_modes(m, ANDROID_CONTROL_AWB_AVAILABLE_MODES, out->awb_modes);
    return 0;
}

static void handle(const struct camd_head *h, const void *p)
{
    switch (h->type) {
    case CAMD_HELLO: {
        struct camd_hello_reply r = {.version = CAMD_VERSION, .cameras = (uint32_t)cameras};
        reply(h, h->size >= sizeof(struct camd_hello) && ((const struct camd_hello *)p)->version == CAMD_VERSION ? 0 : -EPROTO,
              &r, sizeof(r));
        break;
    }
    case CAMD_INFO: {
        struct camd_info info;
        int rc = h->size >= sizeof(struct camd_camera) ? do_info(((const struct camd_camera *)p)->camera, &info) : -EINVAL;
        reply(h, rc, &info, rc ? 0 : sizeof(info));
        break;
    }
    case CAMD_OPEN:
        reply(h, h->size >= sizeof(struct camd_camera) ? do_open(((const struct camd_camera *)p)->camera) : -EINVAL, NULL, 0);
        break;
    case CAMD_CONFIGURE:
        reply(h, h->size >= sizeof(struct camd_configure) ? do_configure(p) : -EINVAL, NULL, 0);
        break;
    case CAMD_START:
        reply(h, h->size >= sizeof(struct camd_start) ? do_start(p) : -EINVAL, NULL, 0);
        break;
    case CAMD_STOP:
        pthread_mutex_lock(&lock);
        stop_locked();
        pthread_mutex_unlock(&lock);
        reply(h, 0, NULL, 0);
        break;
    case CAMD_STILL:
        reply(h, h->size >= sizeof(struct camd_still) ? do_still(p) : -EINVAL, NULL, 0);
        break;
    case CAMD_CONTROLS:
        if (h->size >= sizeof(struct camd_controls)) {
            pthread_mutex_lock(&lock);
            controls = *(const struct camd_controls *)p;
            settings_stale = 1;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
        }
        reply(h, h->size >= sizeof(struct camd_controls) ? 0 : -EINVAL, NULL, 0);
        break;
    case CAMD_RELEASE:
        if (h->size >= sizeof(struct camd_release)) {
            do_release(p);
        }
        break;
    case CAMD_CLOSE:
        pthread_mutex_lock(&lock);
        close_locked();
        pthread_mutex_unlock(&lock);
        reply(h, 0, NULL, 0);
        break;
    case CAMD_TORCH: {
        int rc = -EINVAL;
        if (h->size >= sizeof(struct camd_torch) && module->set_torch_mode) {
            const struct camd_torch *t = p;
            char name[12];
            snprintf(name, sizeof(name), "%d", t->camera);
            rc = module->set_torch_mode(name, t->on != 0);
        }
        reply(h, rc, NULL, 0);
        break;
    }
    default:
        reply(h, -ENOSYS, NULL, 0);
    }
}

/* ------------------------------------------------------------------ start-up */

static void status_changed(const struct camera_module_callbacks *cb, int camera, int status)
{
    (void)cb;
    say("camera %d: status %d", camera, status);
}

static void torch_changed(const struct camera_module_callbacks *cb, const char *camera, int status)
{
    (void)cb;
    (void)camera;
    (void)status;
}

static void *watch_child(void *arg)
{
    pid_t pid = (pid_t)(intptr_t)arg;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    say("the vendor service manager ended (status %#x): leaving, to be started again", status);
    _exit(1);
}

/* Before any other thread exists. */
static int start_service_manager(void)
{
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);       /* it must not outlive this program */
        if (getppid() != parent) {
            _exit(0);
        }
        execl("/vendor/bin/vndservicemanager", "vndservicemanager", "/dev/vndbinder", (char *)NULL);
        _exit(127);
    }
    usleep(700 * 1000);
    int status;
    if (waitpid(pid, &status, WNOHANG) == pid) {
        say("the vendor service manager did not stay up (status %#x)", status);
        return -1;
    }
    pthread_t t;
    return pthread_create(&t, NULL, watch_child, (void *)(intptr_t)pid);
}

static int allowed(int fd, const uid_t *uids, int n)
{
    struct ucred peer;
    socklen_t len = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len)) {
        return 0;
    }
    for (int i = 0; i < n; i++) {
        if (peer.uid == uids[i]) {
            return 1;
        }
    }
    say("connection from user %u refused", (unsigned)peer.uid);
    return 0;
}

int main(int argc, char **argv)
{
    static const camera_module_callbacks_t module_callbacks = {.camera_device_status_change = status_changed,
        .torch_mode_status_change = torch_changed};
    static vendor_tag_ops_t vendor_tags;
    const char *name = CAMD_SOCKET;
    uid_t uids[8] = {0};
    int n_uids = 1, hal_log = 0, service_manager = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uid") && i + 1 < argc && n_uids < 8) {
            uids[n_uids++] = (uid_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
            name = argv[++i];
        } else if (!strcmp(argv[i], "--hal-log")) {
            hal_log = 1;
        } else if (!strcmp(argv[i], "--service-manager")) {
            service_manager = 1;
        } else {
            fprintf(stderr, "usage: larry-camd [--uid N]... [--socket NAME] [--service-manager] [--hal-log]\n");
            return 2;
        }
    }
    setvbuf(stderr, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    int null = open("/dev/null", O_RDWR);       /* a vendor library prints on stdout */
    if (null >= 0) {
        dup2(null, 0);
        dup2(null, 1);
        close(null);
    }
    if (hal_log) {      /* there is no logd here: the library's log goes to stderr on request */
        void *liblog = dlopen("liblog.so", RTLD_NOW);
        void (*set_logger)(void *) = liblog ? dlsym(liblog, "__android_log_set_logger") : NULL;
        void *to_stderr = liblog ? dlsym(liblog, "__android_log_stderr_logger") : NULL;
        if (set_logger && to_stderr) {
            set_logger(to_stderr);
        }
    }

    /* The socket first: a second daemon must not load the camera library at all. */
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    size_t len = strlen(name);
    if (len + 1 > sizeof(addr.sun_path) - 1) {
        return 2;
    }
    memcpy(addr.sun_path + 1, name, len);
    int server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&addr, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len))) {
        say("socket \"%s\": %s", name, strerror(errno));
        return 1;
    }

    if (service_manager && start_service_manager()) {
        return 1;
    }

    void *lib = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        say("%s", dlerror());
        return 1;
    }
    module = dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR);
    if (!module || module->common.tag != HARDWARE_MODULE_TAG || !module->get_number_of_cameras) {
        say("no camera module in the library");
        return 1;
    }
    if (module->init && module->init()) {
        say("the camera module does not initialise");
        return 1;
    }
    if (module->get_vendor_tag_ops) {       /* the library's own settings: names and types */
        module->get_vendor_tag_ops(&vendor_tags);
        if (vendor_tags.get_tag_count) {
            set_camera_metadata_vendor_ops(&vendor_tags);
        }
    }
    cameras = module->get_number_of_cameras();
    if (module->set_callbacks) {
        module->set_callbacks(&module_callbacks);
    }
    for (int id = 0; id < cameras; id++) {      /* the library wants to be asked once before an open */
        struct camera_info info = {0};
        int described;
        if (module->get_camera_info(id, &info) == 0) {
            int turn = orientation_of(&info, &described);
            say("camera %d: %s, pictures stand upright after %d degrees clockwise (description: %d, camera_info: %d)", id,
                info.facing == CAMERA_FACING_BACK ? "back" : info.facing == CAMERA_FACING_FRONT ? "front" : "other", turn,
                described, info.orientation);
        }
    }
    pthread_t t;
    if (pthread_create(&t, NULL, request_thread, NULL) || listen(server, 2)) {
        say("cannot start: %s", strerror(errno));
        return 1;
    }
    say("ready: %d cameras, socket \"%s\"", cameras, name);

    for (;;) {
        struct pollfd fds[2] = {{.fd = server, .events = POLLIN}, {.fd = client, .events = POLLIN}};
        if (poll(fds, client >= 0 ? 2 : 1, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 1;
        }
        int gone = 0;
        if (client >= 0 && fds[1].revents) {
            struct {
                struct camd_head head;
                char payload[CAMD_MAX_PAYLOAD];
            } packet;
            ssize_t n = recv(client, &packet, sizeof(packet), 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n >= (ssize_t)sizeof(packet.head) && packet.head.size == (size_t)n - sizeof(packet.head)) {
                handle(&packet.head, packet.payload);
            } else {
                gone = 1;       /* closed, or not speaking our language */
            }
        }
        int next = -1;
        if (fds[0].revents & POLLIN) {
            next = accept4(server, NULL, NULL, SOCK_CLOEXEC);
            if (next >= 0 && !allowed(next, uids, n_uids)) {
                close(next);
                next = -1;
            }
        }
        if (client >= 0 && (gone || next >= 0)) {       /* a new client takes the place of the old one */
            say("the client is gone");
            pthread_mutex_lock(&send_lock);
            int old = client;
            client = -1;
            pthread_mutex_unlock(&send_lock);
            close(old);
            pthread_mutex_lock(&lock);
            close_locked();
            pthread_mutex_unlock(&lock);
        }
        if (next >= 0) {
            struct timeval patience = {.tv_sec = 2};
            setsockopt(next, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof(patience));
            pthread_mutex_lock(&send_lock);
            client = next;
            pthread_mutex_unlock(&send_lock);
            say("client connected");
        }
    }
}
