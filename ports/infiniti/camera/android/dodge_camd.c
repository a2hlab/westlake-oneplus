/*
 * dodge-camd: OnePlus 13 (dodge / SM8750) cameras for OpenHarmony.
 *
 *   dodge-camd [--uid N]... [--socket NAME] [--service-manager] [--hal-log]
 *
 * Self-contained Android bionic executable compiled with the OpenHarmony native
 * Clang SDK against stock phone bionic/vendor libraries (zero Android NDK).
 * Runs inside the Android slot-B chroot (/vendor/android/system) with a private
 * binderfs namespace, loads /odm/lib64/hw/camera.oemlayer.so (SM8750 CamX
 * HAL3.7 with HAL Buffer Management), and serves one OpenHarmony client at a
 * time over an abstract SOCK_SEQPACKET UNIX socket (@dodge-camd).
 *
 * Logical camera mapping:
 *   client camera 0 -> HAL camera 2 (Back Main 50MP Sony LYT-808)
 *   client camera 1 -> HAL camera 1 (Front 32MP Sony IMX615)
 * (HAL camera 0 is OPLUS's logical multi-camera requiring proprietary
 * MultiCameraPlugin vendor tags; physical cameras 2 and 1 operate directly with
 * standard HAL3 requests.)
 *
 * --service-manager launches private instances of /system/bin/servicemanager,
 * /vendor/bin/vndservicemanager, and Qualcomm's SnapAlloc
 * vendor.qti.hardware.display.allocator-service as children bound to this
 * process via PR_SET_PDEATHSIG(SIGKILL).
 */
#include "bionic_cam_abi.h"
#include "camd_proto.h"

__attribute__((used)) const void *const g_bionic_structors[4] = { 0, 0, 0, 0 };
int main(int argc, char **argv);

__attribute__((naked, used)) void _start(void)
{
    __asm__ volatile(
        "mov x0, sp\n"
        "mov x1, #0\n"
        "adrp x2, main\n"
        "add  x2, x2, :lo12:main\n"
        "adrp x3, g_bionic_structors\n"
        "add  x3, x3, :lo12:g_bionic_structors\n"
        "b __libc_init\n"
    );
}

#define YUV_BUFFERS 8           /* per stream; SM8750 CamX asks for max_buffers=8 */
#define MAX_IN_FLIGHT 4         /* max concurrent preview requests in CamX pipeline */
#define STILL_WAIT_S 6          /* how long a stop waits for an in-flight still */

enum { FREE = 0, WITH_LIBRARY = 1, WITH_CLIENT = 2 };

struct buf {
    buffer_handle_t handle;
    int state;
    uint8_t *map;               /* JPEG only: to read camera3_jpeg_blob trailer */
    size_t length;
};

struct stream {
    int id, kind;
    camera3_stream_t hal;
    int count;
    struct buf bufs[CAMD_MAX_SLOTS];
    int capacity;               /* JPEG: requested buffer capacity */
    int jpeg_largest;           /* JPEG: ANDROID_JPEG_MAX_SIZE fallback */
    struct camd_buffer layout;
};

static camera_module_t *module;
static int raw_cameras;
static int cam_map[8];          /* client camera index -> HAL camera id */
static int cameras;             /* number of exposed client cameras */

static bionic_mutex_t lock;
static bionic_cond_t changed;
static bionic_mutex_t send_lock;
static int client = -1;                 /* guarded by send_lock */

/* Guarded by "lock". */
static camera3_device_t *dev;
static int dev_id = -1;                 /* client camera id */
static const camera_metadata_t *chars;
static struct stream sets[2][CAMD_MAX_STREAMS];
static struct stream *streams = sets[0];
static int n_streams, which_set;
static uint32_t generation;
static int streaming, submitting, device_error;
static int in_flight;
static int repeat[CAMD_MAX_STREAMS], n_repeat;
static struct camd_controls controls;
static int settings_stale;
static uint32_t focus_trigger_done;
static uint32_t frame_number;
static int still_stage;                 /* 0 none, 1 start metering, 2 metering, 3 take it */
static struct camd_still still;
static uint32_t still_frame;
static uint32_t meter_frame;
static time_t meter_deadline;
static uint32_t ae_frame;
static int ae_state, ae_was_metering;
static struct {
    uint32_t frame;
    int64_t ns;
} shutters[64];

static void say(const char *format, ...)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    char body[400];
    char out[460];
    va_list ap;
    va_start(ap, format);
    vsnprintf(body, sizeof(body), format, ap);
    va_end(ap);
    int n = snprintf(out, sizeof(out), "%6ld.%03ld dodge-camd: %s\n",
                     (long)t.tv_sec, (long)(t.tv_nsec / 1000000), body);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(out) ? (size_t)n : sizeof(out) - 1;
        (void)write(2, out, len);
    }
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
    packet.head.type = type;
    packet.head.seq = seq;
    packet.head.status = status;
    packet.head.size = (uint32_t)size;
    if (size) {
        memcpy(packet.payload, payload, size);
    }
    struct iovec iov = {.iov_base = &packet, .iov_len = sizeof(packet.head) + size};
    union {
        char space[BIONIC_CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } control;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd >= 0) {
        memset(&control, 0, sizeof(control));
        msg.msg_control = control.space;
        msg.msg_controllen = sizeof(control.space);
        struct cmsghdr *c = (struct cmsghdr *)control.space;
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = BIONIC_CMSG_LEN(sizeof(int));
        memcpy((char *)c + BIONIC_CMSG_ALIGN(sizeof(struct cmsghdr)), &fd, sizeof(int));
    }
    int rc = -1;
    pthread_mutex_lock(&send_lock);
    if (client >= 0) {
        ssize_t n;
        do {
            n = sendmsg(client, &msg, MSG_NOSIGNAL);
        } while (n < 0 && bionic_errno == EINTR);
        rc = n < 0 ? -1 : 0;
        if (rc) {
            say("message %u not sent (%s), dropping client", type, strerror(bionic_errno));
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
    int rc = find_camera_metadata_entry(m, tag, &e) == 0
                 ? update_camera_metadata_entry(m, e.index, data, count, NULL)
                 : add_camera_metadata_entry(m, tag, data, count);
    if (rc) {
        say("setting %#x not taken: %d", tag, rc);
    }
}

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
    if (!(zoom >= 1.0f)) {
        zoom = 1.0f;
    }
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

    uint8_t af_mode = c->focus == CAMD_FOCUS_CONTINUOUS ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE
                                                        : ANDROID_CONTROL_AF_MODE_AUTO;
    if (in_list(ANDROID_CONTROL_AF_AVAILABLE_MODES, af_mode)) {
        set_entry(m, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
        set_entry(m, ANDROID_CONTROL_AF_TRIGGER, &af_trigger, 1);
    }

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
        double x = crop[0] + (crop[2] - w) / 2.0 + c->point[0] * w;
        double y = crop[1] + (crop[3] - h) / 2.0 + c->point[1] * h;
        double half = w / 20.0;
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
    if (c->fps[1] > 0 && chars &&
        find_camera_metadata_ro_entry(chars, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        for (size_t i = 0; i + 1 < e.count; i += 2) {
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

static int jpeg_buffer_size(const camera_metadata_t *m, int w, int h, int *out_largest)
{
    camera_metadata_ro_entry_t e;
    if (!m || find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) || e.count != 1) {
        if (out_largest) *out_largest = 0;
        return 0;
    }
    long largest = e.data.i32[0];
    if (out_largest) *out_largest = (int)largest;
    long floor_size = 256 * 1024 + (long)sizeof(camera3_jpeg_blob_t);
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

static int make_buffers(struct stream *s)
{
    int jpeg = s->kind == CAMD_JPEG;
    int max_b = (int)s->hal.max_buffers;
    if (jpeg) {
        s->count = 1;
    } else {
        if (max_b <= 0 || max_b > YUV_BUFFERS) max_b = YUV_BUFFERS;
        if (max_b > CAMD_MAX_SLOTS) max_b = CAMD_MAX_SLOTS;
        s->count = max_b;
    }
    uint64_t usage = (uint64_t)s->hal.usage | GRALLOC_USAGE_SW_READ_OFTEN;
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
            b->map = (uint8_t *)p;
        }
    }
    s->layout.stream = s->id;
    s->layout.length = (uint32_t)s->bufs[0].length;
    if (!jpeg) {
        struct android_ycbcr yuv;
        memset(&yuv, 0, sizeof(yuv));
        if (gr_lock(s->bufs[0].handle, GRALLOC_USAGE_SW_READ_OFTEN)) {
            return -EIO;
        }
        int rc = gr_ycbcr(s->bufs[0].handle, &yuv);
        gr_unlock(s->bufs[0].handle);
        const uint8_t *y = (const uint8_t *)yuv.y;
        const uint8_t *cb = (const uint8_t *)yuv.cb;
        const uint8_t *cr = (const uint8_t *)yuv.cr;
        if (rc || !y || !cb || !cr || yuv.chroma_step != 2 || (cb != cr + 1 && cr != cb + 1)) {
            say("stream %d: unsupported YUV layout (rc=%d step=%zu)", s->id, rc, yuv.chroma_step);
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

static int count_free(const struct stream *s)
{
    int n = 0;
    for (int k = 0; k < s->count; k++) {
        if (s->bufs[k].state == FREE) n++;
    }
    return n;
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
    struct timespec t = {.tv_sec = deadline, .tv_nsec = 0};
    pthread_cond_timedwait(&changed, &lock, &t);
}

static void *request_thread(void *arg)
{
    (void)arg;
    static buffer_handle_t null_handle = NULL;
    camera_metadata_t *preview = NULL, *shot = NULL;
    camera3_device_t *made_for = NULL;
    uint32_t made_at = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        if (dev != made_for || generation != made_at) {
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
        if (still_stage == 2) {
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
        if (streaming && n_repeat > 0) {
            if (in_flight >= MAX_IN_FLIGHT) {
                ready = 0;
            }
            for (int i = 0; ready && i < n_repeat; i++) {
                /* Ensure at least 1 free buffer remains for HAL buffer request callbacks. */
                if (count_free(&streams[repeat[i]]) < 1) {
                    ready = 0;
                }
            }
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
            submitting = 1;
            pthread_mutex_unlock(&lock);
            const camera_metadata_t *t = d->ops->construct_default_request_settings(d, CAMERA3_TEMPLATE_PREVIEW);
            const camera_metadata_t *u = d->ops->construct_default_request_settings(d, CAMERA3_TEMPLATE_STILL_CAPTURE);
            pthread_mutex_lock(&lock);
            submitting = 0;
            pthread_cond_broadcast(&changed);
            preview = roomy_copy(t);
            shot = roomy_copy(u ? u : t);
            if (!preview || !shot) {
                say("camera gave no default settings");
                free_camera_metadata(preview);
                free_camera_metadata(shot);
                preview = shot = NULL;
                device_error = 1;
            }
            continue;
        }

        camera3_stream_buffer_t out[CAMD_MAX_STREAMS + 1];
        memset(out, 0, sizeof(out));
        uint32_t n = 0;
        for (int i = 0; streaming && i < n_repeat; i++) {
            struct stream *s = &streams[repeat[i]];
            out[n].stream = &s->hal;
            out[n].buffer = &null_handle;   /* HAL3.5+ HAL buffer management */
            out[n].status = CAMERA3_BUFFER_STATUS_OK;
            out[n].acquire_fence = -1;
            out[n].release_fence = -1;
            n++;
        }
        const camera_metadata_t *settings = NULL;
        uint32_t frame = ++frame_number;
        if (js) {
            out[n].stream = &js->hal;
            out[n].buffer = &null_handle;
            out[n].status = CAMERA3_BUFFER_STATUS_OK;
            out[n].acquire_fence = -1;
            out[n].release_fence = -1;
            n++;
            apply_controls(shot, &controls, ANDROID_CONTROL_AF_TRIGGER_IDLE, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
            uint8_t quality = (uint8_t)(still.quality < 1 ? 1 : still.quality > 100 ? 100 : still.quality);
            int32_t turn = still.orientation;
            set_entry(shot, ANDROID_JPEG_QUALITY, &quality, 1);
            set_entry(shot, ANDROID_JPEG_ORIENTATION, &turn, 1);
            settings = shot;
            settings_stale = 1;
            still_stage = 0;
            still_frame = frame;
        } else {
            uint8_t af = ANDROID_CONTROL_AF_TRIGGER_IDLE;
            uint8_t ae = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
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
                settings_stale = once;
            }
        }

        int counted = (streaming && n_repeat > 0);
        if (counted) in_flight++;

        camera3_capture_request_t request;
        memset(&request, 0, sizeof(request));
        request.frame_number = frame;
        request.settings = settings;
        request.num_output_buffers = n;
        request.output_buffers = out;

        camera3_device_t *d = dev;
        submitting = 1;
        pthread_mutex_unlock(&lock);
        int rc = d->ops->process_capture_request(d, &request);
        pthread_mutex_lock(&lock);
        submitting = 0;
        if (rc) {
            say("request %u refused: %d", frame, rc);
            if (counted && in_flight > 0) in_flight--;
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

/* ------------------------------------------------------------------ HAL3.5+ callbacks */

static int64_t shutter_time(uint32_t frame)
{
    return shutters[frame % 64].frame == frame ? shutters[frame % 64].ns : 0;
}

static int on_request_stream_buffers(const camera3_callback_ops_t *cb,
                                     uint32_t num_buffer_reqs,
                                     const camera3_buffer_request_t *buffer_reqs,
                                     uint32_t *num_returned_buf_reqs,
                                     camera3_stream_buffer_ret_t *returned_buf_reqs)
{
    (void)cb;
    uint32_t ret_n = 0;
    int any_err = 0;
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < num_buffer_reqs; i++) {
        camera3_stream_t *st = buffer_reqs[i].stream;
        uint32_t want = buffer_reqs[i].num_buffers_requested;
        camera3_stream_buffer_ret_t *r = &returned_buf_reqs[i];
        r->src_stream = st;
        r->status = 0;
        r->num_output_buffers = 0;

        struct stream *s = NULL;
        for (int j = 0; j < n_streams; j++) {
            if (&streams[j].hal == st) {
                s = &streams[j];
                break;
            }
        }
        if (s) {
            for (uint32_t k = 0; k < want; k++) {
                struct buf *b = free_buffer(s);
                if (!b) break;
                b->state = WITH_LIBRARY;
                camera3_stream_buffer_t *sb = &r->output_buffers[r->num_output_buffers++];
                memset(sb, 0, sizeof(*sb));
                sb->stream = &s->hal;
                sb->buffer = &b->handle;
                sb->status = CAMERA3_BUFFER_STATUS_OK;
                sb->acquire_fence = -1;
                sb->release_fence = -1;
            }
        }
        if (r->num_output_buffers == 0) {
            r->status = 3;
            any_err = 1;
        }
        ret_n++;
    }
    pthread_mutex_unlock(&lock);
    if (num_returned_buf_reqs) *num_returned_buf_reqs = ret_n;
    return any_err ? 2 : 0;
}

static void on_return_stream_buffers(const camera3_callback_ops_t *cb,
                                     uint32_t num_buffers,
                                     const camera3_stream_buffer_t *const *buffers)
{
    (void)cb;
    pthread_mutex_lock(&lock);
    for (uint32_t i = 0; i < num_buffers; i++) {
        const camera3_stream_buffer_t *sb = buffers[i];
        if (!sb) continue;
        for (int j = 0; j < n_streams; j++) {
            for (int k = 0; k < streams[j].count; k++) {
                if (sb->buffer == &streams[j].bufs[k].handle) {
                    streams[j].bufs[k].state = FREE;
                }
            }
        }
    }
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static void on_result(const camera3_callback_ops_t *ops, const camera3_capture_result_t *r)
{
    (void)ops;
    if (r->result) {
        struct camd_result out;
        memset(&out, 0, sizeof(out));
        out.frame = r->frame_number;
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
        if (!sb->buffer || !*sb->buffer) {
            /* Aborted request whose buffer CamX never requested via HAL buffer management. */
            if (sb->release_fence >= 0) close(sb->release_fence);
            pthread_mutex_lock(&lock);
            if (in_flight > 0) in_flight--;
            if (still_frame == r->frame_number) still_frame = 0;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
            continue;
        }
        int ok = sb->status == CAMERA3_BUFFER_STATUS_OK;
        if (sb->release_fence >= 0) {
            struct pollfd fd = {.fd = sb->release_fence, .events = POLLIN};
            int ready;
            do {
                ready = poll(&fd, 1, 3000);
            } while (ready < 0 && bionic_errno == EINTR);
            close(fd.fd);
            ok = ok && ready == 1;
        }
        pthread_mutex_lock(&lock);
        struct stream *s = NULL;
        struct buf *b = NULL;
        int stream_idx = -1;
        for (int j = 0; j < n_streams && !b; j++) {
            for (int k = 0; k < streams[j].count; k++) {
                if (sb->buffer == &streams[j].bufs[k].handle) {
                    s = &streams[j];
                    b = &streams[j].bufs[k];
                    stream_idx = j;
                    break;
                }
            }
        }
        if (!b) {
            pthread_mutex_unlock(&lock);
            say("unknown buffer returned (frame %u)", r->frame_number);
            continue;
        }
        if (n_repeat > 0 && stream_idx == repeat[0] && in_flight > 0) {
            in_flight--;
        }
        struct camd_frame f;
        memset(&f, 0, sizeof(f));
        f.generation = generation;
        f.stream = s->id;
        f.slot = (int32_t)(b - s->bufs);
        f.frame = r->frame_number;
        f.timestamp = shutter_time(r->frame_number);

        int is_still = s->kind == CAMD_JPEG;
        if (is_still) {
            if (ok && b->map) {
                size_t ends[3] = {(size_t)s->capacity, (size_t)s->jpeg_largest, b->length};
                size_t found = 0;
                sync_for_read(b->handle->data[0], 1);
                for (int k = 0; k < 3 && !found; k++) {
                    camera3_jpeg_blob_t tail;
                    if (ends[k] < sizeof(tail) || ends[k] > b->length) continue;
                    memcpy(&tail, b->map + ends[k] - sizeof(tail), sizeof(tail));
                    if (tail.jpeg_blob_id == CAMERA3_JPEG_BLOB_ID &&
                        tail.jpeg_size > 4 && tail.jpeg_size <= ends[k] - sizeof(tail)) {
                        found = tail.jpeg_size;
                    }
                }
                sync_for_read(b->handle->data[0], 0);
                ok = found > 0;
                f.bytes = (uint32_t)found;
            } else {
                ok = 0;
            }
            if (still_frame == r->frame_number) {
                still_frame = 0;
            }
        } else {
            ok = ok && streaming;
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
            say("still frame %u failed", r->frame_number);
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
            say("camera device error (frame %u)", msg->message.error.frame_number);
            pthread_mutex_lock(&lock);
            device_error = 1;
            streaming = 0;
            in_flight = 0;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
            struct camd_error e = {.code = CAMD_ERROR_DEVICE, .stream = -1, .frame = msg->message.error.frame_number};
            send_msg(CAMD_ERROR, 0, 0, &e, sizeof(e), -1);
        } else if (code == 2 /* ERROR_REQUEST */) {
            pthread_mutex_lock(&lock);
            if (in_flight > 0) in_flight--;
            pthread_cond_broadcast(&changed);
            pthread_mutex_unlock(&lock);
        }
    }
}

static const camera3_callback_ops_t callbacks = {
    .process_capture_result = on_result,
    .notify = on_notify,
    .request_stream_buffers = on_request_stream_buffers,
    .return_stream_buffers = on_return_stream_buffers,
};

/* ------------------------------------------------------------------ commands */

static void stop_locked(void)
{
    time_t deadline = time(NULL) + STILL_WAIT_S;
    while (dev && !device_error && (still_stage || still_frame) && time(NULL) < deadline) {
        wait_until(time(NULL) + 1);
    }
    streaming = 0;
    still_stage = 0;
    pthread_cond_broadcast(&changed);
    while (submitting) {
        pthread_cond_wait(&changed, &lock);
    }
    if (dev && (with_library() || in_flight)) {
        camera3_device_t *d = dev;
        pthread_mutex_unlock(&lock);
        int rc = d->ops->flush(d);
        pthread_mutex_lock(&lock);
        deadline = time(NULL) + 4;
        while (with_library() && time(NULL) < deadline) {
            wait_until(time(NULL) + 1);
        }
        if (with_library()) {
            say("flush %d left %d buffers with HAL", rc, with_library());
            device_error = 1;
        }
    }
    in_flight = 0;
    still_frame = 0;
}

static void close_locked(void)
{
    if (!dev) {
        return;
    }
    stop_locked();
    camera3_device_t *d = dev;
    int old_id = dev_id;
    pthread_mutex_unlock(&lock);
    int rc = d->common.close(&d->common);
    pthread_mutex_lock(&lock);
    say("camera %d (HAL %d) closed: %d", old_id, old_id >= 0 && old_id < cameras ? cam_map[old_id] : -1, rc);
    dev = NULL;
    dev_id = -1;
    chars = NULL;
    free_set(sets[0]);
    free_set(sets[1]);
    n_streams = n_repeat = 0;
    in_flight = 0;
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

    int hal_id = cam_map[id];
    struct camera_info info;
    memset(&info, 0, sizeof(info));
    char name[12];
    snprintf(name, sizeof(name), "%d", hal_id);
    hw_device_t *hw = NULL;
    int rc = module->get_camera_info(hal_id, &info);
    rc = rc ? rc : module->common.methods->open(&module->common, name, &hw);
    if (rc || !hw) {
        say("camera %d (HAL %d) open failed: %d", id, hal_id, rc);
        return rc < 0 ? rc : -EIO;
    }
    camera3_device_t *d = (camera3_device_t *)hw;
    rc = d->ops->initialize(d, &callbacks);
    if (rc) {
        say("camera %d (HAL %d) initialize failed: %d", id, hal_id, rc);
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
    in_flight = 0;
    ae_frame = meter_frame = 0;
    memset(&controls, 0, sizeof(controls));
    controls.zoom = 1.0f;
    focus_trigger_done = 0;
    memset(shutters, 0, sizeof(shutters));
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    say("camera %d (HAL %d) open", id, hal_id);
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
        s->hal.physical_camera_id = "";
        if (s->kind == CAMD_JPEG) {
            s->capacity = jpeg_buffer_size(chars, c->streams[i].width, c->streams[i].height, &s->jpeg_largest);
        }
        list[i] = &s->hal;
    }
    camera3_device_t *d = dev;
    pthread_mutex_unlock(&lock);

    camera_metadata_t *sess_params = allocate_camera_metadata(8, 128);
    camera3_stream_configuration_t config = {
        .num_streams = c->count,
        .streams = list,
        .operation_mode = 0,
        .session_parameters = sess_params,
    };
    int rc = d->ops->configure_streams(d, &config);
    if (sess_params) free_camera_metadata(sess_params);

    for (uint32_t i = 0; !rc && i < c->count; i++) {
        rc = make_buffers(&set[i]);
    }

    pthread_mutex_lock(&lock);
    if (rc) {
        say("configure_streams rejected: %d", rc);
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
        if (streaming) {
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
    int rc = !dev || device_error ? -ENODEV
             : !jpeg_stream(c->stream) ? -EINVAL
             : (still_stage || still_frame) ? -EBUSY
             : 0;
    if (!rc) {
        still = *c;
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
    struct camera_info info;
    memset(&info, 0, sizeof(info));
    memset(out, 0, sizeof(*out));
    if (id < 0 || id >= cameras) return -EINVAL;
    int hal_id = cam_map[id];
    if (module->get_camera_info(hal_id, &info) || !info.static_camera_characteristics) {
        return -EINVAL;
    }
    const camera_metadata_t *m = info.static_camera_characteristics;
    camera_metadata_ro_entry_t e;
    int described;
    out->facing = info.facing == CAMERA_FACING_BACK ? CAMD_FACING_BACK
                  : info.facing == CAMERA_FACING_FRONT ? CAMD_FACING_FRONT
                  : CAMD_FACING_OTHER;
    out->orientation = orientation_of(&info, &described);
    out->max_zoom = 1.0f;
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
            if (e.data.i32[i + 3]) continue;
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
        reply(h, h->size >= sizeof(struct camd_configure) ? do_configure((const struct camd_configure *)p) : -EINVAL, NULL, 0);
        break;
    case CAMD_START:
        reply(h, h->size >= sizeof(struct camd_start) ? do_start((const struct camd_start *)p) : -EINVAL, NULL, 0);
        break;
    case CAMD_STOP:
        pthread_mutex_lock(&lock);
        stop_locked();
        pthread_mutex_unlock(&lock);
        reply(h, 0, NULL, 0);
        break;
    case CAMD_STILL:
        reply(h, h->size >= sizeof(struct camd_still) ? do_still((const struct camd_still *)p) : -EINVAL, NULL, 0);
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
            do_release((const struct camd_release *)p);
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
            const struct camd_torch *t = (const struct camd_torch *)p;
            if (t->camera >= 0 && t->camera < cameras) {
                char name[12];
                snprintf(name, sizeof(name), "%d", cam_map[t->camera]);
                rc = module->set_torch_mode(name, t->on != 0);
            }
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
    say("HAL camera %d: status %d", camera, status);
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
    while (waitpid(pid, &status, 0) < 0 && bionic_errno == EINTR) {
    }
    say("helper child pid=%d exited (status %#x): restarting daemon", (int)pid, status);
    _exit(1);
}

static pid_t spawn_helper(const char *path, const char *arg0, const char *arg1)
{
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(0);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0);
            dup2(null, 1);
            dup2(null, 2);
            close(null);
        }
        if (arg1) execl(path, arg0, arg1, (char *)NULL);
        else execl(path, arg0, (char *)NULL);
        _exit(127);
    }
    return pid;
}

/* Before any other thread exists. Starts private servicemanager,
 * vndservicemanager, and Qualcomm SnapAlloc allocator-service. */
static int start_service_managers(void)
{
    pid_t p_sm = spawn_helper("/system/bin/servicemanager", "servicemanager", NULL);
    pid_t p_vnd = spawn_helper("/vendor/bin/vndservicemanager", "vndservicemanager", "/dev/vndbinder");
    if (p_sm < 0 || p_vnd < 0) {
        say("failed to fork binder service managers");
        return -1;
    }
    usleep(400 * 1000);
    pid_t p_alloc = spawn_helper("/vendor/bin/hw/vendor.qti.hardware.display.allocator-service",
                                 "vendor.qti.hardware.display.allocator-service", NULL);
    if (p_alloc < 0) {
        say("failed to fork SnapAlloc allocator-service");
        return -1;
    }
    usleep(800 * 1000);
    pid_t pids[3] = {p_sm, p_vnd, p_alloc};
    const char *names[3] = {"servicemanager", "vndservicemanager", "allocator-service"};
    for (int i = 0; i < 3; i++) {
        int status = 0;
        if (waitpid(pids[i], &status, WNOHANG) == pids[i]) {
            say("%s exited prematurely (status %#x)", names[i], status);
            return -1;
        }
        pthread_t t;
        if (pthread_create(&t, NULL, watch_child, (void *)(intptr_t)pids[i])) {
            return -1;
        }
    }
    return 0;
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
    say("connection from uid %u refused", (unsigned)peer.uid);
    return 0;
}

int main(int argc, char **argv)
{
    static const camera_module_callbacks_t module_callbacks = {
        .camera_device_status_change = status_changed,
        .torch_mode_status_change = torch_changed,
    };
    static vendor_tag_ops_t vendor_tags;
    const char *name = CAMD_SOCKET;
    const char *libpath = "/odm/lib64/hw/camera.oemlayer.v2.so";
    uid_t uids[8] = {0};
    int n_uids = 1, hal_log = 0, service_manager = 0;

    pthread_mutex_init(&lock, NULL);
    pthread_cond_init(&changed, NULL);
    pthread_mutex_init(&send_lock, NULL);
    controls.zoom = 1.0f;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uid") && i + 1 < argc && n_uids < 8) {
            uids[n_uids++] = (uid_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--socket") && i + 1 < argc) {
            name = argv[++i];
        } else if (!strcmp(argv[i], "--lib") && i + 1 < argc) {
            libpath = argv[++i];
        } else if (!strcmp(argv[i], "--hal-log")) {
            hal_log = 1;
        } else if (!strcmp(argv[i], "--service-manager")) {
            service_manager = 1;
        } else {
            say("usage: dodge-camd [--uid N]... [--socket NAME] [--service-manager] [--hal-log]");
            return 2;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
        dup2(null, 0);
        dup2(null, 1);
        close(null);
    }
    if (hal_log) {
        void *liblog = dlopen("liblog.so", RTLD_NOW);
        void (*set_logger)(void *) = liblog ? (void (*)(void *))dlsym(liblog, "__android_log_set_logger") : NULL;
        void *to_stderr = liblog ? dlsym(liblog, "__android_log_stderr_logger") : NULL;
        if (set_logger && to_stderr) {
            set_logger(to_stderr);
        }
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t len = strlen(name);
    if (len + 1 > sizeof(addr.sun_path) - 1) {
        return 2;
    }
    memcpy(addr.sun_path + 1, name, len);
    int server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&addr,
                           (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len))) {
        say("socket \"%s\": %s", name, strerror(bionic_errno));
        return 1;
    }

    if (service_manager && start_service_managers()) {
        return 1;
    }

    void *lib = dlopen(libpath, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        say("dlopen %s failed: %s", libpath, dlerror());
        return 1;
    }
    module = (camera_module_t *)dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR);
    if (!module || module->common.tag != HARDWARE_MODULE_TAG || !module->get_number_of_cameras) {
        say("no camera module HMI in %s", libpath);
        return 1;
    }
    if (module->init && module->init()) {
        say("camera module init failed");
        return 1;
    }
    if (module->get_vendor_tag_ops) {
        memset(&vendor_tags, 0, sizeof(vendor_tags));
        module->get_vendor_tag_ops(&vendor_tags);
        if (vendor_tags.get_tag_count) {
            set_camera_metadata_vendor_ops(&vendor_tags);
        }
    }
    raw_cameras = module->get_number_of_cameras();
    if (module->set_callbacks) {
        module->set_callbacks(&module_callbacks);
    }

    /* Prime HAL metadata for all reported cameras and select standard physical
     * Back Main (HAL 2 on SM8750) + Front (HAL 1) so OpenHarmony sees
     * camera 0 = back main, camera 1 = front without OPLUS multi-camera vendor tags. */
    int back_hal = -1, front_hal = -1;
    for (int id = 0; id < raw_cameras; id++) {
        struct camera_info info;
        memset(&info, 0, sizeof(info));
        int described;
        if (module->get_camera_info(id, &info) == 0) {
            int turn = orientation_of(&info, &described);
            say("HAL camera %d: %s, turn=%d (meta=%d info=%d)", id,
                info.facing == CAMERA_FACING_BACK ? "back"
                : info.facing == CAMERA_FACING_FRONT ? "front" : "other",
                turn, described, info.orientation);
            if (info.facing == CAMERA_FACING_BACK) {
                /* Prefer physical back main (id=2) over logical multi-cam (id=0). */
                if (id == 2 || back_hal < 0) back_hal = id;
            } else if (info.facing == CAMERA_FACING_FRONT && front_hal < 0) {
                front_hal = id;
            }
        }
    }
    cameras = 0;
    if (back_hal >= 0) cam_map[cameras++] = back_hal;
    if (front_hal >= 0) cam_map[cameras++] = front_hal;

    pthread_t t;
    if (pthread_create(&t, NULL, request_thread, NULL) || listen(server, 2)) {
        say("cannot start listener: %s", strerror(bionic_errno));
        return 1;
    }
    say("ready: %d client cameras (back=HAL %d, front=HAL %d) of %d HAL cameras, socket \"%s\"",
        cameras, back_hal, front_hal, raw_cameras, name);

    for (;;) {
        struct pollfd fds[2] = {{.fd = server, .events = POLLIN}, {.fd = client, .events = POLLIN}};
        if (poll(fds, client >= 0 ? 2 : 1, -1) < 0) {
            if (bionic_errno == EINTR) {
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
            if (n < 0 && bionic_errno == EINTR) {
                continue;
            }
            if (n >= (ssize_t)sizeof(packet.head) && packet.head.size == (size_t)n - sizeof(packet.head)) {
                handle(&packet.head, packet.payload);
            } else {
                gone = 1;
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
        if (client >= 0 && (gone || next >= 0)) {
            say("client disconnected");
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
            struct timeval patience = {.tv_sec = 2, .tv_usec = 0};
            setsockopt(next, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof(patience));
            pthread_mutex_lock(&send_lock);
            client = next;
            pthread_mutex_unlock(&send_lock);
            say("client connected");
        }
    }
}
