/*
 * camprobe: drive OnePlus 13 (SM8750) Android HAL3 camera library directly
 * inside the Android chroot and print camera capabilities + frame/JPEG stats.
 */
#include "bionic_cam_abi.h"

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

static void outf(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        (void)write(fd, buf, len);
    }
}

#define MAX_BUFS 8
struct pbuf {
    buffer_handle_t handle;
    int busy;
    uint8_t *map;
    size_t size;
};

static struct pbuf pool[MAX_BUFS];
static int pool_n;
static struct pbuf jpeg_buf;
static bionic_mutex_t lock;
static bionic_cond_t cond;
static int frames_ok, frames_bad, jpeg_done, jpeg_cap, jpeg_largest;
static camera3_stream_t preview, still;
static struct timespec t0;

static double ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - t0.tv_sec) * 1e3 + (double)(t.tv_nsec - t0.tv_nsec) / 1e6;
}

static int own_map(struct pbuf *b)
{
    const native_handle_t *h = b->handle;
    if (!h || h->numFds < 1) return -1;
    off_t size = lseek(h->data[0], 0, SEEK_END);
    if (size <= 0) return -1;
    void *p = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, h->data[0], 0);
    if (p == MAP_FAILED) return -1;
    b->map = (uint8_t *)p;
    b->size = (size_t)size;
    return 0;
}

static void cpu_access(const struct pbuf *b, int start)
{
    struct dma_buf_sync s = {
        .flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ
    };
    ioctl(b->handle->data[0], DMA_BUF_IOCTL_SYNC, &s);
}

static void frame_stats(struct pbuf *b, uint32_t frame)
{
    unsigned w = preview.width, h = preview.height;
    struct android_ycbcr yuv;
    memset(&yuv, 0, sizeof(yuv));
    int lrc = gr_lock(b->handle, GRALLOC_USAGE_SW_READ_OFTEN);
    int prc = lrc ? -1 : gr_ycbcr(b->handle, &yuv);
    if (lrc || prc || !yuv.y) {
        outf(1, "frame %3u at %7.1f ms: lock=%d planes=%d\n", frame, ms_now(), lrc, prc);
    } else {
        unsigned lo = 255, hi = 0;
        unsigned long long sum = 0;
        for (unsigned y = 0; y < h; y++) {
            const uint8_t *row = (const uint8_t *)yuv.y + (size_t)y * yuv.ystride;
            for (unsigned x = 0; x < w; x++) {
                unsigned v = row[x];
                if (v < lo) lo = v;
                if (v > hi) hi = v;
                sum += v;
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
        double n = (double)w * (double)h;
        if (frame == 1) {
            outf(1, "frame %3u at %7.1f ms: Y %u..%u mean %.1f Cb %.1f Cr %.1f "
                 "[stride %zu/%zu step %zu Cb+%td Cr+%td]\n",
                 frame, ms_now(), lo, hi, sum / n, cb / (n / 4.0), cr / (n / 4.0),
                 yuv.ystride, yuv.cstride, yuv.chroma_step,
                 (const uint8_t *)yuv.cb - (const uint8_t *)yuv.y,
                 (const uint8_t *)yuv.cr - (const uint8_t *)yuv.y);
        } else {
            outf(1, "frame %3u at %7.1f ms: Y %u..%u mean %.1f Cb %.1f Cr %.1f\n",
                 frame, ms_now(), lo, hi, sum / n, cb / (n / 4.0), cr / (n / 4.0));
        }
    }
    if (!lrc) gr_unlock(b->handle);
}

static void jpeg_stats(struct pbuf *b)
{
    if (!b->map) {
        outf(1, "still: buffer not mapped\n");
        return;
    }
    cpu_access(b, 1);
    const uint8_t *p = b->map;
    size_t ends[3] = { (size_t)jpeg_cap, (size_t)jpeg_largest, b->size };
    size_t size = 0, where = 0;
    for (int k = 0; k < 3 && !size; k++) {
        camera3_jpeg_blob_t tail;
        if (ends[k] < sizeof(tail) || ends[k] > b->size) continue;
        memcpy(&tail, p + ends[k] - sizeof(tail), sizeof(tail));
        if (tail.jpeg_blob_id == CAMERA3_JPEG_BLOB_ID && tail.jpeg_size <= ends[k] - sizeof(tail)) {
            size = tail.jpeg_size;
            where = ends[k];
        }
    }
    int w = 0, h = 0;
    for (size_t i = 2; size > 4 && i + 9 < size && p[i] == 0xff;) {
        unsigned len = ((unsigned)p[i + 2] << 8) | p[i + 3];
        if (p[i + 1] == 0xc0 || p[i + 1] == 0xc2) {
            h = (p[i + 5] << 8) | p[i + 6];
            w = (p[i + 7] << 8) | p[i + 8];
            break;
        }
        i += 2 + len;
    }
    outf(1, "still at %.1f ms: %zu bytes (blob@%zu) hdr=%02x%02x tail=%02x%02x %dx%d (buf %zu)\n",
         ms_now(), size, where, p[0], p[1],
         size > 1 ? p[size - 2] : 0, size > 1 ? p[size - 1] : 0, w, h, b->size);
    cpu_access(b, 0);
}

static void on_result(const camera3_callback_ops_t *cb, const camera3_capture_result_t *r)
{
    (void)cb;
    for (uint32_t i = 0; i < r->num_output_buffers; i++) {
        const camera3_stream_buffer_t *sb = &r->output_buffers[i];
        int status = sb->status;
        if (sb->release_fence >= 0) {
            struct pollfd fd = { .fd = sb->release_fence, .events = POLLIN };
            int ready;
            do {
                ready = poll(&fd, 1, 3000);
            } while (ready < 0 && bionic_errno == EINTR);
            close(fd.fd);
            if (ready != 1) status = CAMERA3_BUFFER_STATUS_ERROR;
        }
        if (sb->buffer == &jpeg_buf.handle) {
            if (status == CAMERA3_BUFFER_STATUS_OK) jpeg_stats(&jpeg_buf);
            else outf(1, "still: buffer error\n");
            pthread_mutex_lock(&lock);
            jpeg_buf.busy = 0;
            jpeg_done = 1;
            pthread_cond_broadcast(&cond);
            pthread_mutex_unlock(&lock);
            continue;
        }
        for (int k = 0; k < pool_n; k++) {
            if (sb->buffer != &pool[k].handle) continue;
            if (status == CAMERA3_BUFFER_STATUS_OK) frame_stats(&pool[k], r->frame_number);
            else outf(1, "frame %3u (buf=%d): buffer error\n", r->frame_number, k);
            pthread_mutex_lock(&lock);
            pool[k].busy = 0;
            if (status == CAMERA3_BUFFER_STATUS_OK) frames_ok++;
            else frames_bad++;
            pthread_cond_broadcast(&cond);
            pthread_mutex_unlock(&lock);
        }
    }
}

static void on_notify(const camera3_callback_ops_t *cb, const camera3_notify_msg_t *msg)
{
    (void)cb;
    if (msg->type == CAMERA3_MSG_ERROR) {
        outf(1, "notify error %d frame %u\n",
             msg->message.error.error_code, msg->message.error.frame_number);
    }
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
        if (st == &preview) {
            for (uint32_t j = 0; j < want; j++) {
                struct pbuf *b = NULL;
                for (int k = 0; k < pool_n; k++) {
                    if (!pool[k].busy) { b = &pool[k]; break; }
                }
                if (!b) break;
                b->busy = 1;
                camera3_stream_buffer_t *sb = &r->output_buffers[r->num_output_buffers++];
                memset(sb, 0, sizeof(*sb));
                sb->stream = &preview;
                sb->buffer = &b->handle;
                sb->status = CAMERA3_BUFFER_STATUS_OK;
                sb->acquire_fence = -1;
                sb->release_fence = -1;
            }
            if (r->num_output_buffers == 0) { r->status = 3; any_err = 1; }
        } else if (st == &still && jpeg_buf.handle && !jpeg_buf.busy) {
            jpeg_buf.busy = 1;
            camera3_stream_buffer_t *sb = &r->output_buffers[0];
            memset(sb, 0, sizeof(*sb));
            sb->stream = &still;
            sb->buffer = &jpeg_buf.handle;
            sb->status = CAMERA3_BUFFER_STATUS_OK;
            sb->acquire_fence = -1;
            sb->release_fence = -1;
            r->num_output_buffers = 1;
        } else {
            r->status = 3;
            any_err = 1;
        }
        ret_n++;
    }
    pthread_mutex_unlock(&lock);
    if (num_returned_buf_reqs) *num_returned_buf_reqs = ret_n;
    return any_err ? 2 /* FAILED_PARTIAL */ : 0 /* OK */;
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
        if (sb->buffer == &jpeg_buf.handle) jpeg_buf.busy = 0;
        for (int k = 0; k < pool_n; k++) {
            if (sb->buffer == &pool[k].handle) pool[k].busy = 0;
        }
    }
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

static int jpeg_buffer_size(const camera_metadata_t *m, int w, int h)
{
    camera_metadata_ro_entry_t e;
    if (!m || find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) || e.count != 1) return 0;
    long largest = e.data.i32[0];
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
    if (!max_area || largest <= floor_size) return (int)largest;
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
            if (!pool[k].busy) b = &pool[k];
        }
        if (b || pthread_cond_timedwait(&cond, &lock, &until)) break;
    }
    if (b) b->busy = 1;
    pthread_mutex_unlock(&lock);
    return b;
}

static void print_static(int id, const struct camera_info *info)
{
    const camera_metadata_t *m = info->static_camera_characteristics;
    camera_metadata_ro_entry_t e;
    int sens_ori = -1;
    if (m && find_camera_metadata_ro_entry(m, ANDROID_SENSOR_ORIENTATION, &e) == 0 && e.count == 1) {
        sens_ori = e.data.i32[0];
    }
    outf(1, "camera %d: facing=%s info_ori=%d meta_ori=%d dev_ver=%#x\n", id,
         info->facing == CAMERA_FACING_BACK ? "back" :
         info->facing == CAMERA_FACING_FRONT ? "front" : "external",
         info->orientation, sens_ori, info->device_version);
    if (!m) return;
    if (find_camera_metadata_ro_entry(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) == 0 && e.count == 4) {
        outf(1, "  active_array=%dx%d\n", e.data.i32[2], e.data.i32[3]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_JPEG_MAX_SIZE, &e) == 0 && e.count == 1) {
        outf(1, "  jpeg_max=%d\n", e.data.i32[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &e) == 0 && e.count == 1) {
        outf(1, "  flash=%u\n", e.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e) == 0 && e.count >= 1) {
        outf(1, "  focal_mm=%.2f\n", (double)e.data.f[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) == 0 && e.count == 1) {
        outf(1, "  max_zoom=%.1f\n", (double)e.data.f[0]);
    }
    if (find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e) == 0) {
        static const int fmts[2] = { HAL_PIXEL_FORMAT_YCbCr_420_888, HAL_PIXEL_FORMAT_BLOB };
        static const char *names[2] = { "YUV", "JPEG" };
        for (int f = 0; f < 2; f++) {
            int n = 0;
            for (size_t i = 0; i + 3 < e.count; i += 4) {
                if (e.data.i32[i] == fmts[f] && e.data.i32[i + 3] == 0) {
                    if (n == 0) outf(1, "  %s:", names[f]);
                    if (n < 24) outf(1, " %dx%d", e.data.i32[i + 1], e.data.i32[i + 2]);
                    n++;
                }
            }
            if (n) outf(1, " (%d total)\n", n);
        }
    }
}

static void *watchdog(void *arg)
{
    sleep((unsigned)(uintptr_t)arg);
    outf(1, "watchdog timeout after %u s\n", (unsigned)(uintptr_t)arg);
    _exit(3);
}

static unsigned pw = 640, ph = 480;
static int frames = 15, jw = 0, jh = 0, do_close = 0;

static int session(camera_module_t *module, const char *cam)
{
    static const camera3_callback_ops_t cb = {
        .process_capture_result = on_result,
        .notify = on_notify,
        .request_stream_buffers = on_request_stream_buffers,
        .return_stream_buffers = on_return_stream_buffers,
    };
    struct camera_info info;
    memset(&info, 0, sizeof(info));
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
    outf(1, "open camera %s: rc=%d (%.0f ms)\n", cam, rc, ms_now() - t);
    if (rc || !hw) return 0;
    camera3_device_t *dev = (camera3_device_t *)hw;
    rc = dev->ops->initialize(dev, &cb);
    if (rc) { outf(1, "initialize rc=%d\n", rc); return 0; }

    preview.stream_type = CAMERA3_STREAM_OUTPUT;
    preview.width = pw;
    preview.height = ph;
    preview.format = HAL_PIXEL_FORMAT_YCbCr_420_888;
    preview.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    preview.data_space = HAL_DATASPACE_V0_JFIF;
    preview.rotation = CAMERA3_STREAM_ROTATION_0;
    preview.physical_camera_id = "";

    still.stream_type = CAMERA3_STREAM_OUTPUT;
    still.width = (uint32_t)jw;
    still.height = (uint32_t)jh;
    still.format = HAL_PIXEL_FORMAT_BLOB;
    still.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    still.data_space = HAL_DATASPACE_V0_JFIF;
    still.rotation = CAMERA3_STREAM_ROTATION_0;
    still.physical_camera_id = "";

    camera_metadata_t *sess_params = allocate_camera_metadata(8, 128);
    camera3_stream_t *streams[2] = { &preview, &still };
    camera3_stream_configuration_t config = {
        .num_streams = jw ? 2u : 1u,
        .streams = streams,
        .operation_mode = 0,
        .session_parameters = sess_params,
    };
    t = ms_now();
    rc = dev->ops->configure_streams(dev, &config);
    outf(1, "configure %ux%u%s: rc=%d (%.0f ms) usage=%#x max_bufs=%u\n",
         pw, ph, jw ? "+JPEG" : "", rc, ms_now() - t, preview.usage, preview.max_buffers);
    if (rc) return 0;

    pool_n = preview.max_buffers > MAX_BUFS ? MAX_BUFS : (int)preview.max_buffers;
    if (pool_n < 1) pool_n = 6;
    for (int k = 0; k < pool_n; k++) {
        memset(&pool[k], 0, sizeof(pool[k]));
        rc = gr_alloc((int)pw, (int)ph, preview.format, preview.usage | GRALLOC_USAGE_SW_READ_OFTEN, &pool[k].handle);
        if (rc || !pool[k].handle) {
            outf(1, "gr_alloc buf %d failed: %d\n", k, rc);
            return 0;
        }
        own_map(&pool[k]);
    }
    outf(1, "allocated %d preview buffers (%zu bytes each, fds=%d ints=%d)\n",
         pool_n, pool[0].size, pool[0].handle->numFds, pool[0].handle->numInts);

    if (jw) {
        jpeg_largest = jpeg_max;
        jpeg_cap = jpeg_buffer_size(info.static_camera_characteristics, jw, jh);
        memset(&jpeg_buf, 0, sizeof(jpeg_buf));
        rc = gr_alloc(jpeg_cap, 1, HAL_PIXEL_FORMAT_BLOB, still.usage | GRALLOC_USAGE_SW_READ_OFTEN, &jpeg_buf.handle);
        if (rc || !jpeg_buf.handle || own_map(&jpeg_buf)) {
            outf(1, "jpeg gr_alloc failed: rc=%d cap=%d\n", rc, jpeg_cap);
            jw = 0;
        }
    }

    const camera_metadata_t *settings = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    static buffer_handle_t null_handle = NULL;
    uint32_t seq = 0;
    for (int i = 0; i < frames && settings; i++) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 10;
        pthread_mutex_lock(&lock);
        while ((int)seq - (frames_ok + frames_bad) >= 4 && !pthread_cond_timedwait(&cond, &lock, &until)) {}
        pthread_mutex_unlock(&lock);
        camera3_stream_buffer_t sb;
        memset(&sb, 0, sizeof(sb));
        sb.stream = &preview;
        sb.buffer = &null_handle; /* HAL3.5+ HAL buffer management: pointer to NULL handle */
        sb.status = CAMERA3_BUFFER_STATUS_OK;
        sb.acquire_fence = -1;
        sb.release_fence = -1;
        camera3_capture_request_t req;
        memset(&req, 0, sizeof(req));
        req.frame_number = ++seq;
        req.settings = i ? NULL : settings;
        req.num_output_buffers = 1;
        req.output_buffers = &sb;
        rc = dev->ops->process_capture_request(dev, &req);
        if (rc) { outf(1, "request %u failed: %d\n", seq, rc); break; }
    }
    if (jw && !rc && jpeg_buf.handle) {
        const camera_metadata_t *shot = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_STILL_CAPTURE);
        if (shot) {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 10;
            pthread_mutex_lock(&lock);
            while ((int)seq - (frames_ok + frames_bad) >= 4 && !pthread_cond_timedwait(&cond, &lock, &until)) {}
            pthread_mutex_unlock(&lock);
            camera3_stream_buffer_t sb[2];
            memset(sb, 0, sizeof(sb));
            sb[0].stream = &preview; sb[0].buffer = &null_handle; sb[0].acquire_fence = -1; sb[0].release_fence = -1;
            sb[1].stream = &still;   sb[1].buffer = &null_handle; sb[1].acquire_fence = -1; sb[1].release_fence = -1;
            camera3_capture_request_t req;
            memset(&req, 0, sizeof(req));
            req.frame_number = ++seq;
            req.settings = shot;
            req.num_output_buffers = 2;
            req.output_buffers = sb;
            rc = dev->ops->process_capture_request(dev, &req);
            outf(1, "still req %u rc=%d\n", seq, rc);
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 15;
            pthread_mutex_lock(&lock);
            while (!rc && !jpeg_done && !pthread_cond_timedwait(&cond, &lock, &until)) {}
            pthread_mutex_unlock(&lock);
        }
    }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 5;
    pthread_mutex_lock(&lock);
    while (frames_ok + frames_bad < (int)seq && !pthread_cond_timedwait(&cond, &lock, &until)) {}
    int good = frames_ok;
    outf(1, "result: %d ok, %d bad of %u requested (%.0f ms)\n", frames_ok, frames_bad, seq, ms_now());
    pthread_mutex_unlock(&lock);
    t = ms_now();
    rc = dev->ops->flush(dev);
    outf(1, "flush rc=%d (%.0f ms)\n", rc, ms_now() - t);
    if (do_close) {
        t = ms_now();
        rc = hw->close(hw);
        outf(1, "close rc=%d (%.0f ms)\n", rc, ms_now() - t);
        for (int k = 0; k < pool_n; k++) {
            if (pool[k].map) munmap(pool[k].map, pool[k].size);
            gr_free(pool[k].handle);
        }
        if (jpeg_buf.handle) {
            if (jpeg_buf.map) munmap(jpeg_buf.map, jpeg_buf.size);
            gr_free(jpeg_buf.handle);
            memset(&jpeg_buf, 0, sizeof(jpeg_buf));
        }
        pool_n = 0;
    }
    return good;
}

static void on_alrm(int sig, void *si, void *uctx)
{
    (void)sig; (void)si;
    struct aarch64_ucontext *uc = (struct aarch64_ucontext *)uctx;
    uint64_t pc = uc->uc_mcontext.pc;
    uint64_t lr = uc->uc_mcontext.regs[30];
    uint64_t fp = uc->uc_mcontext.regs[29];
    struct dl_info di;
    memset(&di, 0, sizeof(di));
    dladdr((void *)pc, &di);
    outf(2, "ALRM pc=%#llx (%s+%#llx %s)\n", (unsigned long long)pc,
         di.dli_fname ? di.dli_fname : "?",
         (unsigned long long)(pc - (uint64_t)di.dli_fbase),
         di.dli_sname ? di.dli_sname : "");
    memset(&di, 0, sizeof(di));
    dladdr((void *)lr, &di);
    outf(2, "ALRM lr=%#llx (%s+%#llx %s)\n", (unsigned long long)lr,
         di.dli_fname ? di.dli_fname : "?",
         (unsigned long long)(lr - (uint64_t)di.dli_fbase),
         di.dli_sname ? di.dli_sname : "");
    for (int i = 0; i < 12 && fp > 0x7000000000ULL && (fp & 7) == 0; i++) {
        uint64_t *frame = (uint64_t *)fp;
        uint64_t next_fp = frame[0];
        uint64_t ret_pc = frame[1] & 0x0000007fffffffffULL;
        if (!ret_pc) break;
        memset(&di, 0, sizeof(di));
        dladdr((void *)ret_pc, &di);
        outf(2, "  #%d %#llx (%s+%#llx %s)\n", i, (unsigned long long)ret_pc,
             di.dli_fname ? di.dli_fname : "?",
             (unsigned long long)(ret_pc - (uint64_t)di.dli_fbase),
             di.dli_sname ? di.dli_sname : "");
        if (next_fp <= fp || next_fp - fp > 0x100000) break;
        fp = next_fp;
    }
    _exit(4);
}

static void mod_status_cb(const camera_module_callbacks_t *cb, int id, int st)
{
    (void)cb; (void)id; (void)st;
}

static void mod_torch_cb(const camera_module_callbacks_t *cb, const char *id, int st)
{
    (void)cb; (void)id; (void)st;
}

int main(int argc, char **argv)
{
    const char *libpath = "/vendor/lib64/hw/camera.qcom.so";
    const char *cam = NULL;
    int list = 0, log = 0, trace_s = 0;
    pthread_mutex_init(&lock, NULL);
    pthread_cond_init(&cond, NULL);

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--list")) list = 1;
        else if (!strcmp(argv[i], "--log")) log = 1;
        else if (!strcmp(argv[i], "--close")) do_close = 1;
        else if (!strcmp(argv[i], "--trace") && i + 1 < argc) trace_s = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--lib") && i + 1 < argc) libpath = argv[++i];
        else if (!strcmp(argv[i], "--cam") && i + 1 < argc) cam = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--size") && i + 1 < argc && sscanf(argv[i + 1], "%ux%u", &pw, &ph) == 2) i++;
        else if (!strcmp(argv[i], "--jpeg") && i + 1 < argc && sscanf(argv[i + 1], "%dx%d", &jw, &jh) == 2) i++;
    }
    if (trace_s > 0) {
        struct bionic_sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.u.sa_sigaction = on_alrm;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGALRM, &sa, NULL);
        sigaction(5, &sa, NULL);  /* SIGTRAP */
        sigaction(6, &sa, NULL);  /* SIGABRT */
        sigaction(11, &sa, NULL); /* SIGSEGV */
        alarm((unsigned)trace_s);
    }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_t wd;
    pthread_create(&wd, NULL, watchdog, (void *)(uintptr_t)45);

    if (log) {
        void *liblog = dlopen("liblog.so", RTLD_NOW);
        void (*set_logger)(void *) = liblog ? (void (*)(void *))dlsym(liblog, "__android_log_set_logger") : NULL;
        void *to_stderr = liblog ? dlsym(liblog, "__android_log_stderr_logger") : NULL;
        if (set_logger && to_stderr) set_logger(to_stderr);
    }

    outf(1, "loading %s ...\n", libpath);
    void *lib = dlopen(libpath, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        outf(2, "dlopen failed: %s\n", dlerror());
        return 1;
    }
    camera_module_t *module = (camera_module_t *)dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR);
    if (!module || module->common.tag != HARDWARE_MODULE_TAG || !module->get_number_of_cameras) {
        outf(2, "invalid HMI in %s\n", libpath);
        return 1;
    }
    if (module->init) {
        int irc = module->init();
        outf(1, "module->init() = %d (%.0f ms)\n", irc, ms_now());
        if (irc) return 1;
    }
    static vendor_tag_ops_t vtags;
    static const camera_module_callbacks_t mcb = { mod_status_cb, mod_torch_cb };
    int count = module->get_number_of_cameras();
    outf(1, "module ver=%#x cameras=%d ready at %.0f ms\n",
         module->common.module_api_version, count, ms_now());
    if (module->get_vendor_tag_ops) {
        memset(&vtags, 0, sizeof(vtags));
        module->get_vendor_tag_ops(&vtags);
        if (vtags.get_tag_count) set_camera_metadata_vendor_ops(&vtags);
    }
    if (module->set_callbacks) module->set_callbacks(&mcb);
    for (int id = 0; id < count; id++) {
        struct camera_info info;
        memset(&info, 0, sizeof(info));
        if (module->get_camera_info(id, &info)) {
            outf(1, "camera %d: get_camera_info failed\n", id);
        } else if (list) {
            print_static(id, &info);
        }
    }
    int good = 0;
    if (cam) good = session(module, cam);
    _exit(!cam || good > 0 ? 0 : 1);
}
