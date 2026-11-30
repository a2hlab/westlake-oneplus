/* oh-venc-test: the H.264 encoder through OpenHarmony's own codec interface (the native
 * AVCodec API, so through av_codec_service), on generated pictures.
 *
 *   oh-venc-test list
 *        which H.264 and H.265 encoders the codec service offers
 *   oh-venc-test buffer  WIDTH HEIGHT FRAMES OUT.h264 [RAW.yuv [FPS [BITRATE [NAME]]]]
 *        pictures handed over in the encoder's input buffers (I420)
 *   oh-venc-test surface WIDTH HEIGHT FRAMES OUT.h264 [RAW.yuv [FPS [BITRATE [NAME]]]]
 *        pictures drawn into the encoder's input surface (NV12), at the frame rate: the way
 *        a camera delivers them
 *
 * RAW.yuv ("-" for none) gets the same pictures as I420, for comparing with what a decoder
 * makes of OUT.h264.  NAME picks an encoder by name instead of the service's choice.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <multimedia/player_framework/native_avbuffer.h>
#include <multimedia/player_framework/native_avcapability.h>
#include <multimedia/player_framework/native_avcodec_base.h>
#include <multimedia/player_framework/native_avcodec_videoencoder.h>
#include <multimedia/player_framework/native_avformat.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>

struct state {
    unsigned w, h, frames, fps;
    unsigned sent, got, keys, configs, eos_sent, late;
    size_t bytes;
    int64_t last_pts;
    FILE *out, *raw;
    uint8_t *y, *u, *v;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int done, error;
};

static void draw(uint8_t *y, uint8_t *u, uint8_t *v, unsigned w, unsigned h, unsigned n)
{
    for (unsigned r = 0; r < h; r++)
        for (unsigned c = 0; c < w; c++)
            y[r * w + c] = (uint8_t)(16 + ((c + 3 * n) / 2 + r / 3 + (((c + 5 * n) / 64 + r / 64) & 1) * 60) % 200);
    unsigned bx = (17 * n) % (w > 96 ? w - 96 : 1), by = (9 * n) % (h > 96 ? h - 96 : 1);
    for (unsigned r = by; r < by + 96 && r < h; r++) memset(y + r * w + bx, 235, bx + 96 <= w ? 96 : w - bx);
    for (unsigned r = 0; r < h / 2; r++)
        for (unsigned c = 0; c < w / 2; c++) {
            u[r * (w / 2) + c] = (uint8_t)(64 + (c * 128 / (w / 2) + 2 * n) % 128);
            v[r * (w / 2) + c] = (uint8_t)(64 + (r * 128 / (h / 2) + 3 * n) % 128);
        }
}

static void keep_raw(struct state *s)
{
    if (!s->raw) return;
    fwrite(s->y, 1, (size_t)s->w * s->h, s->raw);
    fwrite(s->u, 1, (size_t)s->w * s->h / 4, s->raw);
    fwrite(s->v, 1, (size_t)s->w * s->h / 4, s->raw);
}

static void finish(struct state *s, int error)
{
    pthread_mutex_lock(&s->lock);
    s->done = 1;
    if (error) s->error = error;
    pthread_cond_broadcast(&s->cond);
    pthread_mutex_unlock(&s->lock);
}

static void on_error(OH_AVCodec *codec, int32_t code, void *user)
{
    (void)codec;
    fprintf(stderr, "the encoder reports error %d\n", code);
    finish(user, code ? code : -1);
}

static void on_format(OH_AVCodec *codec, OH_AVFormat *format, void *user)
{
    (void)codec; (void)format; (void)user;
}

static void on_input(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *user)
{
    struct state *s = user;
    OH_AVCodecBufferAttr attr = {0};
    if (s->sent >= s->frames) {
        if (s->eos_sent) return;
        s->eos_sent = 1;
        attr.flags = AVCODEC_BUFFER_FLAGS_EOS;
        OH_AVBuffer_SetBufferAttr(buffer, &attr);
        OH_VideoEncoder_PushInputBuffer(codec, index);
        return;
    }
    size_t ysize = (size_t)s->w * s->h;
    uint8_t *p = OH_AVBuffer_GetAddr(buffer);
    if (!p || (size_t)OH_AVBuffer_GetCapacity(buffer) < ysize * 3 / 2) {
        fprintf(stderr, "input buffer of %d bytes\n", OH_AVBuffer_GetCapacity(buffer));
        finish(s, -1);
        return;
    }
    draw(p, p + ysize, p + ysize + ysize / 4, s->w, s->h, s->sent);
    if (s->raw) fwrite(p, 1, ysize * 3 / 2, s->raw);
    attr.size = (int32_t)(ysize * 3 / 2);
    attr.pts = (int64_t)s->sent * 1000000 / s->fps;
    OH_AVBuffer_SetBufferAttr(buffer, &attr);
    s->sent++;
    OH_VideoEncoder_PushInputBuffer(codec, index);
}

static void on_output(OH_AVCodec *codec, uint32_t index, OH_AVBuffer *buffer, void *user)
{
    struct state *s = user;
    OH_AVCodecBufferAttr attr = {0};
    OH_AVBuffer_GetBufferAttr(buffer, &attr);
    int eos = !!(attr.flags & AVCODEC_BUFFER_FLAGS_EOS);
    if (!eos && attr.size > 0) {
        fwrite(OH_AVBuffer_GetAddr(buffer) + attr.offset, 1, (size_t)attr.size, s->out);
        s->bytes += (size_t)attr.size;
        if (attr.flags & AVCODEC_BUFFER_FLAGS_CODEC_DATA) {
            s->configs++;
        } else {
            if (attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME) s->keys++;
            if (s->got && attr.pts <= s->last_pts) s->late++;
            s->last_pts = attr.pts;
            if (s->got < 3 || (attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME))
                printf("access unit %u: %d bytes, time %lld%s\n", s->got, attr.size, (long long)attr.pts,
                       attr.flags & AVCODEC_BUFFER_FLAGS_SYNC_FRAME ? ", key" : "");
            s->got++;
        }
    }
    OH_VideoEncoder_FreeOutputBuffer(codec, index);
    if (eos) finish(s, 0);
}

static void show(const char *what, OH_AVCapability *cap)
{
    if (!cap) {
        printf("  %s: none\n", what);
        return;
    }
    printf("  %s: %s (%s)\n", what, OH_AVCapability_GetName(cap), OH_AVCapability_IsHardware(cap) ? "hardware" : "software");
}

static int list(void)
{
    const char *mimes[] = {OH_AVCODEC_MIMETYPE_VIDEO_AVC, OH_AVCODEC_MIMETYPE_VIDEO_HEVC};
    for (int i = 0; i < 2; i++) {
        printf("encoders for %s\n", mimes[i]);
        show("the service's choice", OH_AVCodec_GetCapability(mimes[i], true));
        show("hardware", OH_AVCodec_GetCapabilityByCategory(mimes[i], true, HARDWARE));
        show("software", OH_AVCodec_GetCapabilityByCategory(mimes[i], true, SOFTWARE));
    }
    return 0;
}

/* One picture into the encoder's surface, as NV12, with a time stamp in nanoseconds. */
static int produce(struct state *s, OHNativeWindow *win, unsigned n)
{
    OHNativeWindowBuffer *wb = NULL;
    int fence = -1;
    /* the window stamps a buffer with this time when the buffer is asked for, not when it is queued */
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_UI_TIMESTAMP, (uint64_t)(5000000000ull + (uint64_t)n * 1000000000ull / s->fps));
    int r = OH_NativeWindow_NativeWindowRequestBuffer(win, &wb, &fence);
    if (r || !wb) {
        fprintf(stderr, "no buffer from the surface for picture %u: %d\n", n, r);
        return -1;
    }
    if (fence >= 0) close(fence);
    BufferHandle *bh = OH_NativeWindow_GetBufferHandleFromNative(wb);
    if (!bh || bh->fd < 0 || bh->stride < (int)s->w || bh->size < (int)(bh->stride * s->h * 3 / 2)) {
        fprintf(stderr, "unusable surface buffer (stride %d, %d bytes)\n", bh ? bh->stride : 0, bh ? bh->size : 0);
        return -1;
    }
    uint8_t *p = mmap(NULL, (size_t)bh->size, PROT_READ | PROT_WRITE, MAP_SHARED, bh->fd, 0);
    if (p == MAP_FAILED) {
        perror("mapping the surface buffer");
        return -1;
    }
    if (!n) printf("surface buffers: %d x %d, stride %d, %d bytes, format %d\n", bh->width, bh->height, bh->stride, bh->size, bh->format);
    draw(s->y, s->u, s->v, s->w, s->h, n);
    keep_raw(s);
    for (unsigned r2 = 0; r2 < s->h; r2++) memcpy(p + (size_t)r2 * bh->stride, s->y + (size_t)r2 * s->w, s->w);
    uint8_t *uv = p + (size_t)bh->stride * s->h;
    for (unsigned r2 = 0; r2 < s->h / 2; r2++)
        for (unsigned c = 0; c < s->w / 2; c++) {
            uv[(size_t)r2 * bh->stride + 2 * c] = s->u[r2 * (s->w / 2) + c];
            uv[(size_t)r2 * bh->stride + 2 * c + 1] = s->v[r2 * (s->w / 2) + c];
        }
    munmap(p, (size_t)bh->size);
    Region region = {0};
    r = OH_NativeWindow_NativeWindowFlushBuffer(win, wb, -1, region);
    if (r) {
        fprintf(stderr, "picture %u not taken by the surface: %d\n", n, r);
        return -1;
    }
    s->sent++;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "list")) return list();
    if (argc < 6 || (strcmp(argv[1], "buffer") && strcmp(argv[1], "surface"))) {
        fprintf(stderr, "usage: oh-venc-test list | buffer|surface WIDTH HEIGHT FRAMES OUT.h264 [RAW.yuv [FPS [BITRATE [NAME]]]]\n");
        return 2;
    }
    int surface = !strcmp(argv[1], "surface");
    struct state s = {.w = (unsigned)atoi(argv[2]), .h = (unsigned)atoi(argv[3]), .frames = (unsigned)atoi(argv[4]),
                      .fps = argc > 7 ? (unsigned)atoi(argv[7]) : 30,
                      .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};
    long bitrate = argc > 8 ? atol(argv[8]) : 4000000;
    s.out = fopen(argv[5], "wb");
    s.raw = argc > 6 && strcmp(argv[6], "-") ? fopen(argv[6], "wb") : NULL;
    s.y = malloc((size_t)s.w * s.h);
    s.u = malloc((size_t)s.w * s.h / 4);
    s.v = malloc((size_t)s.w * s.h / 4);
    if (!s.out || !s.y || !s.u || !s.v) return 1;

    OH_AVCodec *enc = argc > 9 ? OH_VideoEncoder_CreateByName(argv[9]) : OH_VideoEncoder_CreateByMime(OH_AVCODEC_MIMETYPE_VIDEO_AVC);
    if (!enc) {
        fprintf(stderr, "the codec service gave no H.264 encoder\n");
        return 1;
    }
    OH_AVCodecCallback cb = {on_error, on_format, on_input, on_output};
    int r = OH_VideoEncoder_RegisterCallback(enc, cb, &s);
    OH_AVFormat *f = OH_AVFormat_Create();
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_WIDTH, (int)s.w);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_HEIGHT, (int)s.h);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_PIXEL_FORMAT, surface ? AV_PIXEL_FORMAT_NV12 : AV_PIXEL_FORMAT_YUVI420);
    OH_AVFormat_SetDoubleValue(f, OH_MD_KEY_FRAME_RATE, (double)s.fps);
    OH_AVFormat_SetLongValue(f, OH_MD_KEY_BITRATE, bitrate);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_I_FRAME_INTERVAL, 1000);
    OH_AVFormat_SetIntValue(f, OH_MD_KEY_VIDEO_ENCODE_BITRATE_MODE, VBR);
    if (!r) r = OH_VideoEncoder_Configure(enc, f);
    OH_AVFormat_Destroy(f);
    OHNativeWindow *win = NULL;
    if (!r && surface) {
        r = OH_VideoEncoder_GetSurface(enc, &win);
        if (!r) {
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, (int)s.w, (int)s.h);
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_YCBCR_420_SP);
            OH_NativeWindow_NativeWindowHandleOpt(win, SET_USAGE, (uint64_t)(NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA));
        }
    }
    if (!r) r = OH_VideoEncoder_Prepare(enc);
    if (!r) r = OH_VideoEncoder_Start(enc);
    if (r) {
        fprintf(stderr, "the encoder did not start: %d\n", r);
        OH_VideoEncoder_Destroy(enc);
        return 1;
    }
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (surface) {
        for (unsigned n = 0; n < s.frames && !s.done; n++) {
            if (produce(&s, win, n)) break;
            usleep(1000000 / s.fps);
        }
        OH_VideoEncoder_NotifyEndOfStream(enc);
    }
    pthread_mutex_lock(&s.lock);
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += 20 + s.frames / 5;
    while (!s.done)
        if (pthread_cond_timedwait(&s.cond, &s.lock, &t)) break;
    int done = s.done;
    pthread_mutex_unlock(&s.lock);
    clock_gettime(CLOCK_MONOTONIC, &t);
    double took = (double)(t.tv_sec - t0.tv_sec) + (double)(t.tv_nsec - t0.tv_nsec) / 1e9;
    int rs = OH_VideoEncoder_Stop(enc);
    int rd = OH_VideoEncoder_Destroy(enc);
    fclose(s.out);
    if (s.raw) fclose(s.raw);
    printf("%s: %u pictures in, %u access units out (%u key), %u buffers of parameter sets, %zu bytes, %u times out of order, %.1f s%s; stop %d, destroy %d\n",
           argv[1], s.sent, s.got, s.keys, s.configs, s.bytes, s.late, took, done ? "" : " -- NO END OF STREAM", rs, rd);
    return !done || s.error || s.got != s.sent || rs || rd;
}
