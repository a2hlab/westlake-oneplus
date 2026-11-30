/*
 * camprobe: drive the N30's Android camera library directly and report what comes out.
 *
 *   camprobe --list                        the cameras and what they can deliver
 *   camprobe --cam ID [--size WxH] [--frames N] [--jpeg WxH] [--grid] [--log]
 *            [--close] [--repeat N]
 *
 * Runs inside the Android root directory (larry-android-root.sh), linked against the
 * phone's own bionic.  It loads /vendor/lib64/hw/camera.qcom.so the way Android's camera
 * provider does (the legacy HAL3 module interface), gives it buffers from the phone's
 * gralloc core (gralloc_shim.cpp) and keeps a preview stream running for N frames.
 *
 * No picture leaves the process.  For every frame it prints numbers only: the range and
 * mean of the brightness, the mean of the two colour channels, how many bytes of the
 * buffer are not zero, and (--grid) the mean brightness of a 4 x 3 grid.  --jpeg takes
 * one still at the end and prints its size and dimensions.
 *
 * Without --close the camera is not closed at the end: the process exits with it open and
 * the kernel driver releases everything.  --close closes it properly; --repeat N runs N
 * sessions in the one process ("--cam 1,0" alternates between two cameras).
 *
 * Stand-ins take the place of what the library expects around it and is not there, or
 * is not wanted: see hal_env.c (service lookup), thermal_stub.c and cvface_stub.c, and
 * camrun.sh for how the two libraries are put in place.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/dma-buf.h>
#include <hardware/camera3.h>
#include <hardware/gralloc.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

int gr_alloc(int, int, int, uint64_t, const native_handle_t **);
int gr_free(const native_handle_t *);
int gr_lock(const native_handle_t *, uint64_t);
int gr_unlock(const native_handle_t *);
int gr_ycbcr(const native_handle_t *, struct android_ycbcr *);

#define MAX_BUFS 8
struct pbuf {
    buffer_handle_t handle;
    int busy;
    uint8_t *map;          /* our own mapping of the buffer's first file descriptor */
    size_t size;
};

static struct pbuf pool[MAX_BUFS];
static int pool_n;
static struct pbuf jpeg_buf;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int frames_ok, frames_bad, jpeg_done, want_grid, jpeg_cap, jpeg_largest;
static camera3_stream_t preview, still;
static struct timespec t0;

static double ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0.tv_sec) * 1e3 + (t.tv_nsec - t0.tv_nsec) / 1e6;
}

static int own_map(struct pbuf *b)
{
    const native_handle_t *h = b->handle;
    if (!h || h->numFds < 1) {
        return -1;
    }
    off_t size = lseek(h->data[0], 0, SEEK_END);
    if (size <= 0) {
        return -1;
    }
    void *p = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, h->data[0], 0);
    if (p == MAP_FAILED) {
        return -1;
    }
    b->map = p;
    b->size = (size_t)size;
    return 0;
}

static void cpu_access(const struct pbuf *b, int start)
{
    struct dma_buf_sync s = {.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ};
    ioctl(b->handle->data[0], DMA_BUF_IOCTL_SYNC, &s);
}

/* Numbers about one preview frame; the pixels themselves go nowhere. */
static void frame_stats(struct pbuf *b, uint32_t frame)
{
    unsigned w = preview.width, h = preview.height;
    struct android_ycbcr yuv = {0};
    int lrc = gr_lock(b->handle, GRALLOC_USAGE_SW_READ_OFTEN);
    int prc = lrc ? -1 : gr_ycbcr(b->handle, &yuv);
    printf("frame %3u at %7.1f ms:", frame, ms_now());
    if (lrc || prc || !yuv.y) {
        printf(" lock %d planes %d\n", lrc, prc);
    } else {
        unsigned lo = 255, hi = 0;
        unsigned long long sum = 0, grid[12] = {0};
        for (unsigned y = 0; y < h; y++) {
            const uint8_t *row = (const uint8_t *)yuv.y + (size_t)y * yuv.ystride;
            for (unsigned x = 0; x < w; x++) {
                unsigned v = row[x];
                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
                sum += v;
                grid[(y * 3 / h) * 4 + x * 4 / w] += v;
            }
        }
        unsigned long long cb = 0, cr = 0;
        for (unsigned y = 0; y < h / 2; y++) {
            const uint8_t *u = (const uint8_t *)yuv.cb + (size_t)y * yuv.cstride;
            const uint8_t *v = (const uint8_t *)yuv.cr + (size_t)y * yuv.cstride;
            for (unsigned x = 0; x < w / 2; x++) {
                cb += u[x * yuv.chroma_step];
                cr += v[x * yuv.chroma_step];
            }
        }
        double n = (double)w * h;
        printf(" Y %u..%u mean %.1f  Cb %.1f Cr %.1f", lo, hi, sum / n, cb / (n / 4), cr / (n / 4));
        if (frame == 1) {
            printf("  [stride %zu/%zu step %zu, Cb at Y+%td, Cr at Y+%td]", yuv.ystride, yuv.cstride, yuv.chroma_step,
                   (const uint8_t *)yuv.cb - (const uint8_t *)yuv.y, (const uint8_t *)yuv.cr - (const uint8_t *)yuv.y);
        }
        if (want_grid) {
            printf("  grid");
            for (int i = 0; i < 12; i++) {
                printf("%s%.0f", i % 4 ? " " : " | ", grid[i] / (n / 12));
            }
        }
        if (b->map) {      /* the same buffer through a mapping of our own */
            size_t nz = 0;
            cpu_access(b, 1);
            for (size_t i = 0; i < b->size; i++) {
                nz += b->map[i] != 0;
            }
            cpu_access(b, 0);
            printf("  nonzero %zu of %zu", nz, b->size);
        }
        printf("\n");
    }
    if (!lrc) {
        gr_unlock(b->handle);
    }
}

static void jpeg_stats(struct pbuf *b)
{
    if (!b->map) {
        printf("still: buffer not mapped\n");
        return;
    }
    cpu_access(b, 1);
    const uint8_t *p = b->map;
    /* The size of the JPEG is in a small record at the end of the buffer, where "the end"
     * is the size the buffer was asked for (jpeg_buffer_size()).  The other two places
     * are looked at only to say so if the library puts it somewhere else. */
    size_t ends[3] = {(size_t)jpeg_cap, (size_t)jpeg_largest, b->size}, size = 0, where = 0;
    for (int k = 0; k < 3 && !size; k++) {
        struct camera3_jpeg_blob tail;
        if (ends[k] < sizeof(tail) || ends[k] > b->size) {
            continue;
        }
        memcpy(&tail, p + ends[k] - sizeof(tail), sizeof(tail));
        if (tail.jpeg_blob_id == CAMERA3_JPEG_BLOB_ID && tail.jpeg_size <= ends[k] - sizeof(tail)) {
            size = tail.jpeg_size;
            where = ends[k];
        }
    }
    int w = 0, h = 0;
    for (size_t i = 2; size > 4 && i + 9 < size && p[i] == 0xff;) {      /* walk the segments to SOF0/SOF2 */
        unsigned len = (unsigned)p[i + 2] << 8 | p[i + 3];
        if (p[i + 1] == 0xc0 || p[i + 1] == 0xc2) {
            h = p[i + 5] << 8 | p[i + 6];
            w = p[i + 7] << 8 | p[i + 8];
            break;
        }
        i += 2 + len;
    }
    size_t nz = 0;
    for (size_t i = 0; i < b->size; i++) {
        nz += p[i] != 0;
    }
    printf("still at %.1f ms: %zu bytes (size record at the end of %zu), starts %02x%02x, ends %02x%02x, picture %d x %d; "
           "%zu of the buffer's %zu bytes are not zero\n", ms_now(), size, where, p[0], p[1], size > 1 ? p[size - 2] : 0,
           size > 1 ? p[size - 1] : 0, w, h, nz, b->size);
    cpu_access(b, 0);
}

static void on_result(const camera3_callback_ops_t *cb, const camera3_capture_result_t *r)
{
    (void)cb;
    if (r->result) {
        camera_metadata_ro_entry_t e;
        if (find_camera_metadata_ro_entry(r->result, ANDROID_SENSOR_EXPOSURE_TIME, &e) == 0 && e.count == 1) {
            long long exposure = e.data.i64[0];
            int iso = -1, ae = -1, awb = -1, af = -1;
            float g[4] = {0, 0, 0, 0};
            if (find_camera_metadata_ro_entry(r->result, ANDROID_SENSOR_SENSITIVITY, &e) == 0 && e.count == 1) {
                iso = e.data.i32[0];
            }
            if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AE_STATE, &e) == 0 && e.count == 1) {
                ae = e.data.u8[0];
            }
            if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AWB_STATE, &e) == 0 && e.count == 1) {
                awb = e.data.u8[0];
            }
            if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AF_STATE, &e) == 0 && e.count == 1) {
                af = e.data.u8[0];
            }
            if (find_camera_metadata_ro_entry(r->result, ANDROID_COLOR_CORRECTION_GAINS, &e) == 0 && e.count == 4) {
                memcpy(g, e.data.f, sizeof(g));
            }
            printf("meta  %3u: exposure %.2f ms, iso %d, ae %d awb %d af %d, gains %.2f %.2f %.2f %.2f\n", r->frame_number,
                   exposure / 1e6, iso, ae, awb, af, g[0], g[1], g[2], g[3]);
        }
    }
    for (uint32_t i = 0; i < r->num_output_buffers; i++) {
        const camera3_stream_buffer_t *sb = &r->output_buffers[i];
        int status = sb->status;
        if (sb->release_fence >= 0) {
            struct pollfd fd = {.fd = sb->release_fence, .events = POLLIN};
            int ready;
            do {
                ready = poll(&fd, 1, 3000);
            } while (ready < 0 && errno == EINTR);
            close(fd.fd);
            if (ready != 1) {
                status = CAMERA3_BUFFER_STATUS_ERROR;
            }
        }
        if (sb->buffer == &jpeg_buf.handle) {
            if (status == CAMERA3_BUFFER_STATUS_OK) {
                jpeg_stats(&jpeg_buf);
            } else {
                printf("still: buffer came back with an error\n");
            }
            pthread_mutex_lock(&lock);
            jpeg_done = 1;
            pthread_cond_broadcast(&cond);
            pthread_mutex_unlock(&lock);
            continue;
        }
        for (int k = 0; k < pool_n; k++) {
            if (sb->buffer != &pool[k].handle) {
                continue;
            }
            if (status == CAMERA3_BUFFER_STATUS_OK) {
                frame_stats(&pool[k], r->frame_number);
            } else {
                printf("frame %3u: buffer came back with an error\n", r->frame_number);
            }
            pthread_mutex_lock(&lock);
            pool[k].busy = 0;
            if (status == CAMERA3_BUFFER_STATUS_OK) {
                frames_ok++;
            } else {
                frames_bad++;
            }
            pthread_cond_broadcast(&cond);
            pthread_mutex_unlock(&lock);
        }
    }
}

static void on_notify(const camera3_callback_ops_t *cb, const camera3_notify_msg_t *msg)
{
    (void)cb;
    if (msg->type == CAMERA3_MSG_ERROR) {
        printf("error %d for frame %u\n", msg->message.error.error_code, msg->message.error.frame_number);
    }
}

/*
 * How large a buffer for a JPEG of w x h has to be: Android's camera service scales the
 * camera's largest JPEG (ANDROID_JPEG_MAX_SIZE) by the picture area, with a floor of
 * 256 kB plus the size record, and asks gralloc for a buffer that many bytes "wide" and
 * 1 high.  The library works out the same number to find the end of the buffer, so the
 * arithmetic here is Android's, single precision included.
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

static struct pbuf *take_buffer(int seconds)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += seconds;
    struct pbuf *b = NULL;
    pthread_mutex_lock(&lock);
    for (;;) {
        for (int k = 0; k < pool_n && !b; k++) {
            if (!pool[k].busy) {
                b = &pool[k];
            }
        }
        if (b || pthread_cond_timedwait(&cond, &lock, &until)) {
            break;
        }
    }
    if (b) {
        b->busy = 1;
    }
    pthread_mutex_unlock(&lock);
    return b;
}

static const char *format_name(int f)
{
    switch (f) {
    case 0x20: return "RAW16";
    case 0x21: return "BLOB (JPEG)";
    case 0x22: return "IMPLEMENTATION_DEFINED";
    case 0x23: return "YCbCr_420_888";
    case 0x24: return "RAW_OPAQUE";
    case 0x25: return "RAW10";
    case 0x26: return "RAW12";
    default: return "other";
    }
}

static void print_static(int id, const struct camera_info *info)
{
    const camera_metadata_t *m = info->static_camera_characteristics;
    camera_metadata_ro_entry_t e;
    printf("camera %d: facing %s, mounted at %d degrees, device version %x\n", id,
           info->facing == CAMERA_FACING_BACK ? "back" : info->facing == CAMERA_FACING_FRONT ? "front" : "external",
           info->orientation, info->device_version);
    if (!m) {
        return;
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, &e) == 0 && e.count == 2) {
        printf("  pixel array %d x %d\n", e.data.i32[0], e.data.i32[1]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4) {
        printf("  active array %d,%d %d x %d\n", e.data.i32[0], e.data.i32[1], e.data.i32[2], e.data.i32[3]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &e) == 0 && e.count == 1) {
        printf("  hardware level %d\n", e.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, &e) == 0) {
        printf("  capabilities");
        for (size_t i = 0; i < e.count; i++) {
            printf(" %d", e.data.u8[i]);
        }
        printf("\n");
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &e) == 0 && e.count == 1) {
        printf("  pipeline depth %d\n", e.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &e) == 0 && e.count == 1) {
        printf("  partial results %d\n", e.data.i32[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1) {
        printf("  largest JPEG %d bytes\n", e.data.i32[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &e) == 0 && e.count == 1) {
        printf("  flash %d\n", e.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &e) == 0 && e.count == 1) {
        printf("  minimum focus distance %.2f dioptres (0 = fixed focus)\n", e.data.f[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e) == 0 && e.count >= 1) {
        printf("  focal length %.2f mm\n", e.data.f[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1) {
        printf("  digital zoom up to %.1f\n", e.data.f[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AF_AVAILABLE_MODES, &e) == 0) {
        printf("  focus modes");
        for (size_t i = 0; i < e.count; i++) {
            printf(" %d", e.data.u8[i]);
        }
        printf("\n");
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e) == 0) {
        printf("  frame rate ranges");
        for (size_t i = 0; i + 1 < e.count; i += 2) {
            printf(" %d-%d", e.data.i32[i], e.data.i32[i + 1]);
        }
        printf("\n");
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == 0) {
        static const int formats[] = {0x23, 0x22, 0x21, 0x20, 0x25, 0x24, 0x26};
        for (size_t f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
            int n = 0;
            for (size_t i = 0; i + 3 < e.count; i += 4) {
                if (e.data.i32[i] == formats[f] && e.data.i32[i + 3] == 0) {
                    if (n++ == 0) {
                        printf("  %s:", format_name(formats[f]));
                    }
                    printf(" %dx%d", e.data.i32[i + 1], e.data.i32[i + 2]);
                }
            }
            if (n) {
                printf("\n");
            }
        }
    }
}

static void *watchdog(void *arg)
{
    sleep((unsigned)(uintptr_t)arg);
    printf("watchdog: still running after %u s, leaving\n", (unsigned)(uintptr_t)arg);
    fflush(stdout);
    _exit(3);
}

static unsigned pw = 640, ph = 480;
static int frames = 30, jw, jh, do_close;

/* One camera session: open, configure, N preview frames, optionally a still, flush,
 * optionally close.  Returns the number of good frames. */
static int session(camera_module_t *module, const char *cam)
{
    static const camera3_callback_ops_t cb = {.process_capture_result = on_result, .notify = on_notify};
    struct camera_info info = {0};
    module->get_camera_info(atoi(cam), &info);
    camera_metadata_ro_entry_t e;
    int jpeg_max = 0;
    if (info.static_camera_characteristics &&
        find_camera_metadata_ro_entry(info.static_camera_characteristics, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1) {
        jpeg_max = e.data.i32[0];
    }
    frames_ok = frames_bad = jpeg_done = 0;
    memset(&preview, 0, sizeof(preview));
    memset(&still, 0, sizeof(still));
    hw_device_t *hw = NULL;
    double t = ms_now();
    int rc = module->common.methods->open(&module->common, cam, &hw);
    printf("open camera %s: %d, took %.0f ms (now %.0f ms)\n", cam, rc, ms_now() - t, ms_now());
    if (rc || !hw) {
        return 0;
    }
    camera3_device_t *dev = (camera3_device_t *)hw;
    rc = dev->ops->initialize(dev, &cb);
    if (rc) {
        printf("initialize: %d\n", rc);
        return 0;
    }
    preview.stream_type = CAMERA3_STREAM_OUTPUT;
    preview.width = pw;
    preview.height = ph;
    preview.format = HAL_PIXEL_FORMAT_YCbCr_420_888;
    preview.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    preview.rotation = CAMERA3_STREAM_ROTATION_0;
    still.stream_type = CAMERA3_STREAM_OUTPUT;
    still.width = (uint32_t)jw;
    still.height = (uint32_t)jh;
    still.format = HAL_PIXEL_FORMAT_BLOB;
    still.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    still.data_space = HAL_DATASPACE_V0_JFIF;
    still.rotation = CAMERA3_STREAM_ROTATION_0;
    camera3_stream_t *streams[2] = {&preview, &still};
    camera3_stream_configuration_t config = {.num_streams = jw ? 2u : 1u, .streams = streams};
    t = ms_now();
    rc = dev->ops->configure_streams(dev, &config);
    printf("configure %ux%u YUV%s: %d, took %.0f ms; preview usage 0x%x, up to %u buffers", pw, ph, jw ? " + JPEG" : "", rc,
           ms_now() - t, preview.usage, preview.max_buffers);
    if (jw) {
        printf("; still %dx%d usage 0x%x, up to %u buffers, largest JPEG %d", jw, jh, still.usage, still.max_buffers, jpeg_max);
    }
    printf("\n");
    if (rc) {
        return 0;
    }
    pool_n = preview.max_buffers > 4 ? 4 : (int)preview.max_buffers;
    for (int k = 0; k < pool_n; k++) {
        memset(&pool[k], 0, sizeof(pool[k]));
        rc = gr_alloc((int)pw, (int)ph, preview.format, preview.usage, &pool[k].handle);
        if (rc || !pool[k].handle) {
            printf("no buffer %d: %d\n", k, rc);
            return 0;
        }
        own_map(&pool[k]);
    }
    printf("%d preview buffers of %zu bytes, %d file descriptors and %d numbers in a handle\n", pool_n, pool[0].size,
           pool[0].handle->numFds, pool[0].handle->numInts);

    const camera_metadata_t *settings = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    uint32_t seq = 0;
    for (int i = 0; i < frames && settings; i++) {
        struct pbuf *b = take_buffer(10);
        if (!b) {
            printf("no buffer came back within 10 s\n");
            break;
        }
        camera3_stream_buffer_t sb = {.stream = &preview, .buffer = &b->handle, .status = CAMERA3_BUFFER_STATUS_OK,
            .acquire_fence = -1, .release_fence = -1};
        camera3_capture_request_t req = {.frame_number = ++seq, .settings = i ? NULL : settings,
            .num_output_buffers = 1, .output_buffers = &sb};
        rc = dev->ops->process_capture_request(dev, &req);
        if (rc) {
            printf("request %u refused: %d\n", seq, rc);
            break;
        }
    }
    if (jw && !rc) {
        jpeg_largest = jpeg_max;
        jpeg_cap = jpeg_buffer_size(info.static_camera_characteristics, jw, jh);
        memset(&jpeg_buf, 0, sizeof(jpeg_buf));
        rc = gr_alloc(jpeg_cap, 1, HAL_PIXEL_FORMAT_BLOB, still.usage, &jpeg_buf.handle);
        if (rc || !jpeg_buf.handle || own_map(&jpeg_buf)) {
            printf("no buffer for the still: %d\n", rc);
        } else {
            const camera_metadata_t *shot = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_STILL_CAPTURE);
            struct pbuf *b = take_buffer(10);
            if (b && shot) {
                camera3_stream_buffer_t sb[2] = {
                    {.stream = &preview, .buffer = &b->handle, .acquire_fence = -1, .release_fence = -1},
                    {.stream = &still, .buffer = &jpeg_buf.handle, .acquire_fence = -1, .release_fence = -1}};
                camera3_capture_request_t req = {.frame_number = ++seq, .settings = shot, .num_output_buffers = 2,
                    .output_buffers = sb};
                t = ms_now();
                rc = dev->ops->process_capture_request(dev, &req);
                printf("still requested as frame %u at %.1f ms: %d\n", seq, t, rc);
                struct timespec until;
                clock_gettime(CLOCK_REALTIME, &until);
                until.tv_sec += 15;
                pthread_mutex_lock(&lock);
                while (!rc && !jpeg_done && !pthread_cond_timedwait(&cond, &lock, &until)) {
                }
                if (!jpeg_done) {
                    printf("still: nothing came back within 15 s\n");
                }
                pthread_mutex_unlock(&lock);
            }
        }
    }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 5;
    pthread_mutex_lock(&lock);
    while (frames_ok + frames_bad < (int)seq && !pthread_cond_timedwait(&cond, &lock, &until)) {
    }
    int good = frames_ok;
    printf("%d frames delivered, %d with errors, of %u requested (now %.0f ms)\n", frames_ok, frames_bad, seq, ms_now());
    pthread_mutex_unlock(&lock);
    t = ms_now();
    rc = dev->ops->flush(dev);
    printf("flush: %d, took %.0f ms\n", rc, ms_now() - t);
    if (do_close) {
        t = ms_now();
        rc = hw->close(hw);
        printf("close: %d, took %.0f ms (now %.0f ms)\n", rc, ms_now() - t, ms_now());
        for (int k = 0; k < pool_n; k++) {
            if (pool[k].map) {
                munmap(pool[k].map, pool[k].size);
            }
            gr_free(pool[k].handle);
        }
        if (jpeg_buf.handle) {
            if (jpeg_buf.map) {
                munmap(jpeg_buf.map, jpeg_buf.size);
            }
            gr_free(jpeg_buf.handle);
            memset(&jpeg_buf, 0, sizeof(jpeg_buf));
        }
        pool_n = 0;
    }
    return good;
}

int main(int argc, char **argv)
{
    const char *cam = NULL;
    int list = 0, log = 0, repeat = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--list")) {
            list = 1;
        } else if (!strcmp(argv[i], "--log")) {
            log = 1;
        } else if (!strcmp(argv[i], "--grid")) {
            want_grid = 1;
        } else if (!strcmp(argv[i], "--close")) {
            do_close = 1;

        } else if (!strcmp(argv[i], "--cam") && i + 1 < argc) {
            cam = argv[++i];
        } else if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            frames = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) {
            repeat = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--size") && i + 1 < argc && sscanf(argv[i + 1], "%ux%u", &pw, &ph) == 2) {
            i++;
        } else if (!strcmp(argv[i], "--jpeg") && i + 1 < argc && sscanf(argv[i + 1], "%dx%d", &jw, &jh) == 2) {
            i++;
        } else {
            fprintf(stderr, "usage: camprobe --list | --cam ID[,ID] [--size WxH] [--frames N] [--jpeg WxH] [--grid] [--log]\n"
                            "                [--close] [--repeat N]\n");
            return 2;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_t wd;
    pthread_create(&wd, NULL, watchdog, (void *)(uintptr_t)(40 + repeat * (12 + frames / 5)));

    if (log) {             /* there is no logd here: send the library's log to stderr */
        void *liblog = dlopen("liblog.so", RTLD_NOW);
        void (*set_logger)(void *) = liblog ? dlsym(liblog, "__android_log_set_logger") : NULL;
        void *to_stderr = liblog ? dlsym(liblog, "__android_log_stderr_logger") : NULL;
        if (set_logger && to_stderr) {
            set_logger(to_stderr);
        }
    }
    void *lib = dlopen("/vendor/lib64/hw/camera.qcom.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    camera_module_t *module = dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR);
    if (!module || module->common.tag != HARDWARE_MODULE_TAG || !module->get_number_of_cameras) {
        fprintf(stderr, "no camera module in the library\n");
        return 1;
    }
    if (module->init && module->init()) {
        fprintf(stderr, "module init failed\n");
        return 1;
    }
    int count = module->get_number_of_cameras();
    printf("module version %04x, %d cameras, ready at %.0f ms\n", module->common.module_api_version, count, ms_now());
    for (int id = 0; id < count; id++) {
        struct camera_info info = {0};
        if (module->get_camera_info(id, &info)) {
            printf("camera %d: no information\n", id);
        } else if (list) {
            print_static(id, &info);
        }
    }
    int good = 0;
    if (cam) {             /* "--cam 0,1" alternates between the two */
        char first[8] = {0}, second[8] = {0};
        sscanf(cam, "%7[0-9],%7[0-9]", first, second);
        for (int r = 0; r < repeat; r++) {
            printf("--- session %d\n", r + 1);
            good = session(module, (r & 1) && second[0] ? second : first);
            if (!good || !do_close) {
                break;
            }
        }
    }
    fflush(stdout);
    _exit(!cam || good > 0 ? 0 : 1);
}
