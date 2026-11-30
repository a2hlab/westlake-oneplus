/*
 * camd-test: talk to the camera daemon the way OpenHarmony's camera driver host does, and
 * report what comes back.  Runs under OpenHarmony as root.
 *
 *   camd-test --list
 *   camd-test --cam ID [--size WxH] [--frames N] [--jpeg WxH] [--zoom Z] [--flash off|auto|always|torch]
 *             [--point X,Y] [--turn DEGREES] [--again N] [--every N]
 *
 * No picture leaves the program: for a frame it prints the range and mean of the
 * brightness and the means of the two colour channels, for a still its size, its
 * dimensions and whether it starts and ends like a JPEG.
 */
#define _GNU_SOURCE
#include <errno.h>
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
#include "camd_client.h"

struct slot {
    struct camd_buffer info;
    uint8_t *map;
    int fd;
};

static struct camd_client *cam;
static struct slot slots[CAMD_MAX_STREAMS][CAMD_MAX_SLOTS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int width, height, every = 10;
static int frames, blank, stills, still_errors, device_errors, gone;
static uint32_t still_bytes;
static int64_t first_ns, last_ns;
static struct camd_result last_result;
static struct timespec t0;

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0.tv_sec) * 1e3 + (t.tv_nsec - t0.tv_nsec) / 1e6;
}

static void sync_for_read(int fd, int start)
{
    struct dma_buf_sync s = {.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ};
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
}

static void on_buffer(void *ctx, const struct camd_buffer *b, int fd)
{
    (void)ctx;
    if (b->stream < 0 || b->stream >= CAMD_MAX_STREAMS || b->slot < 0 || b->slot >= CAMD_MAX_SLOTS) {
        close(fd);
        return;
    }
    struct slot *s = &slots[b->stream][b->slot];
    if (s->map) {
        munmap(s->map, s->info.length);
        close(s->fd);
    }
    s->info = *b;
    s->fd = fd;
    s->map = mmap(NULL, b->length, PROT_READ, MAP_SHARED, fd, 0);
    if (s->map == MAP_FAILED) {
        printf("buffer %d of stream %d does not map: %s\n", b->slot, b->stream, strerror(errno));
        s->map = NULL;
    }
    if (b->slot == 0) {
        printf("stream %d: buffers of %u bytes, stride %u, colour at %u (stride %u, %s)\n", b->stream, b->length, b->stride,
               b->chroma_offset, b->chroma_stride, b->cr_first ? "Cr first" : "Cb first");
    }
}

static void on_frame(void *ctx, const struct camd_frame *f)
{
    (void)ctx;
    struct camd_release r = {.generation = f->generation, .stream = f->stream, .slot = f->slot};
    if (f->stream < 0 || f->stream >= CAMD_MAX_STREAMS || f->slot < 0 || f->slot >= CAMD_MAX_SLOTS) {
        return;
    }
    const struct slot *s = &slots[f->stream][f->slot];
    if (!s->map || s->info.generation != f->generation) {
        camd_post(cam, CAMD_RELEASE, &r, sizeof(r));
        return;
    }
    const uint8_t *p = s->map;
    sync_for_read(s->fd, 1);
    if (f->bytes) {     /* a still */
        int w = 0, h = 0;
        for (size_t i = 2; i + 9 < f->bytes && p[i] == 0xff;) {        /* walk the segments to the frame header */
            unsigned len = (unsigned)p[i + 2] << 8 | p[i + 3];
            if (p[i + 1] == 0xc0 || p[i + 1] == 0xc2) {
                h = p[i + 5] << 8 | p[i + 6];
                w = p[i + 7] << 8 | p[i + 8];
                break;
            }
            i += 2 + len;
        }
        printf("still at %.0f ms: frame %u, %u bytes, starts %02x%02x, ends %02x%02x, picture %d x %d\n", now_ms(), f->frame,
               f->bytes, p[0], p[1], p[f->bytes - 2], p[f->bytes - 1], w, h);
        sync_for_read(s->fd, 0);
        camd_post(cam, CAMD_RELEASE, &r, sizeof(r));
        pthread_mutex_lock(&lock);
        stills++;
        still_bytes = f->bytes;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
        return;
    }
    unsigned lo = 255, hi = 0;
    unsigned long long sum = 0, c0 = 0, c1 = 0;
    for (int y = 0; y < height; y++) {
        const uint8_t *row = p + (size_t)y * s->info.stride;
        for (int x = 0; x < width; x++) {
            unsigned v = row[x];
            lo = v < lo ? v : lo;
            hi = v > hi ? v : hi;
            sum += v;
        }
    }
    for (int y = 0; y < height / 2; y++) {
        const uint8_t *row = p + s->info.chroma_offset + (size_t)y * s->info.chroma_stride;
        for (int x = 0; x < width / 2; x++) {
            c0 += row[2 * x];
            c1 += row[2 * x + 1];
        }
    }
    sync_for_read(s->fd, 0);
    camd_post(cam, CAMD_RELEASE, &r, sizeof(r));
    double n = (double)width * height;
    double cb = (s->info.cr_first ? c1 : c0) / (n / 4), cr = (s->info.cr_first ? c0 : c1) / (n / 4);
    pthread_mutex_lock(&lock);
    frames++;
    blank += hi == 0;
    if (!first_ns) {
        first_ns = f->timestamp;
    }
    last_ns = f->timestamp;
    int count = frames;
    struct camd_result res = last_result;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    if (count <= 2 || count % every == 0) {
        printf("frame %3d (request %3u, slot %d) at %5.0f ms: Y %u..%u mean %.1f  Cb %.1f Cr %.1f  exposure %.2f ms iso %d ae %d af %d\n",
               count, f->frame, f->slot, now_ms(), lo, hi, sum / n, cb, cr, res.exposure_ns / 1e6, res.iso, res.ae_state,
               res.af_state);
    }
}

static void on_result(void *ctx, const struct camd_result *r)
{
    (void)ctx;
    pthread_mutex_lock(&lock);
    if (r->valid & CAMD_HAS_EXPOSURE) {
        last_result.exposure_ns = r->exposure_ns;
        last_result.iso = r->iso;
    }
    if (r->valid & CAMD_HAS_AE) {
        last_result.ae_state = r->ae_state;
    }
    if (r->valid & CAMD_HAS_AF) {
        last_result.af_state = r->af_state;
    }
    pthread_mutex_unlock(&lock);
}

static void on_shutter(void *ctx, const struct camd_shutter *s)
{
    (void)ctx;
    printf("shutter of the still at %.0f ms (frame %u)\n", now_ms(), s->frame);
}

static void on_error(void *ctx, const struct camd_error *e)
{
    (void)ctx;
    printf("error %d (stream %d, frame %u)\n", e->code, e->stream, e->frame);
    pthread_mutex_lock(&lock);
    still_errors += e->code == CAMD_ERROR_STILL;
    device_errors += e->code == CAMD_ERROR_DEVICE;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static void on_gone(void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&lock);
    gone = 1;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

/* Waits until *counter reaches target; 0 when it did. */
static int wait_for(const int *counter, int target, int seconds)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += seconds;
    pthread_mutex_lock(&lock);
    while (*counter < target && !gone && !device_errors && !still_errors) {
        if (pthread_cond_timedwait(&changed, &lock, &until)) {
            break;
        }
    }
    int ok = *counter >= target;
    pthread_mutex_unlock(&lock);
    return ok ? 0 : -1;
}

static void print_info(int id, const struct camd_info *i)
{
    printf("camera %d: %s, turned %d degrees, sensor area %d x %d, %.2f x %.2f mm, lens %.2f mm f/%.1f, focus %s, zoom to %.1f, "
           "flash %s, largest JPEG %d bytes\n", id, i->facing == CAMD_FACING_BACK ? "back" : i->facing == CAMD_FACING_FRONT ? "front" : "other",
           i->orientation, i->active_array[2], i->active_array[3], i->sensor_size[0], i->sensor_size[1], i->focal_length,
           i->aperture, i->min_focus_distance > 0 ? "adjustable" : "fixed", i->max_zoom, i->has_flash ? "yes" : "no",
           i->jpeg_max_bytes);
    printf("  exposure correction %d..%d steps of %d/%d EV, ISO %d..%d, metering areas %d/%d/%d, frame rates", i->exposure_comp[0],
           i->exposure_comp[1], i->exposure_comp_step[0], i->exposure_comp_step[1], i->iso[0], i->iso[1], i->max_regions[0],
           i->max_regions[1], i->max_regions[2]);
    for (uint32_t k = 0; k < i->n_fps; k++) {
        printf(" %d-%d", i->fps[k][0], i->fps[k][1]);
    }
    printf("\n  focus modes");
    for (int k = 0; k < i->n_af_modes; k++) {
        printf(" %d", i->af_modes[k]);
    }
    printf("; exposure modes");
    for (int k = 0; k < i->n_ae_modes; k++) {
        printf(" %d", i->ae_modes[k]);
    }
    printf("\n  frames:");
    for (uint32_t k = 0; k < i->n_yuv; k++) {
        printf(" %dx%d", i->yuv[k].width, i->yuv[k].height);
    }
    printf("\n  stills:");
    for (uint32_t k = 0; k < i->n_jpeg; k++) {
        printf(" %dx%d", i->jpeg[k].width, i->jpeg[k].height);
    }
    printf("\n");
}

int main(int argc, char **argv)
{
    static const struct camd_events events = {.buffer = on_buffer, .frame = on_frame, .result = on_result,
        .shutter = on_shutter, .error = on_error, .gone = on_gone};
    const char *name = NULL;
    int list = 0, id = -1, want = 60, jw = 0, jh = 0, turn = 0, again = 1;
    struct camd_controls controls = {.zoom = 1};
    width = 640;
    height = 480;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 1; i < argc; i++) {
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(argv[i], "--list")) {
            list = 1;
        } else if (!strcmp(argv[i], "--socket") && next) {
            name = argv[++i];
        } else if (!strcmp(argv[i], "--cam") && next) {
            id = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--frames") && next) {
            want = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--every") && next) {
            every = atoi(argv[++i]) > 0 ? atoi(argv[i]) : 1;
        } else if (!strcmp(argv[i], "--again") && next) {
            again = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--turn") && next) {
            turn = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--zoom") && next) {
            controls.zoom = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--size") && next && sscanf(next, "%dx%d", &width, &height) == 2) {
            i++;
        } else if (!strcmp(argv[i], "--jpeg") && next && sscanf(next, "%dx%d", &jw, &jh) == 2) {
            i++;
        } else if (!strcmp(argv[i], "--point") && next && sscanf(next, "%f,%f", &controls.point[0], &controls.point[1]) == 2) {
            controls.has_point = 1;
            controls.focus = CAMD_FOCUS_AUTO;
            controls.focus_trigger = 1;
            i++;
        } else if (!strcmp(argv[i], "--flash") && next) {
            i++;
            controls.flash = !strcmp(next, "auto") ? CAMD_FLASH_AUTO : !strcmp(next, "always") ? CAMD_FLASH_ALWAYS
                             : !strcmp(next, "torch") ? CAMD_FLASH_TORCH : CAMD_FLASH_OFF;
        } else {
            fprintf(stderr, "usage: camd-test --list | --cam ID [--size WxH] [--frames N] [--jpeg WxH] [--zoom Z]\n"
                            "                 [--flash off|auto|always|torch] [--point X,Y] [--turn DEGREES] [--again N]\n");
            return 2;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    cam = camd_connect(name, &events, NULL);
    if (!cam) {
        printf("no camera daemon: %s\n", strerror(errno));
        return 1;
    }
    struct camd_hello hello = {.version = CAMD_VERSION};
    struct camd_hello_reply ready = {0};
    int rc = camd_call(cam, CAMD_HELLO, &hello, sizeof(hello), &ready, sizeof(ready), 3000);
    printf("daemon: %d, version %u, %u cameras\n", rc, ready.version, ready.cameras);
    if (rc) {
        return 1;
    }
    for (uint32_t k = 0; list && k < ready.cameras; k++) {
        struct camd_camera which = {.camera = (int32_t)k};
        struct camd_info info;
        rc = camd_call(cam, CAMD_INFO, &which, sizeof(which), &info, sizeof(info), 3000);
        if (rc) {
            printf("camera %u: %d\n", k, rc);
        } else {
            print_info((int)k, &info);
        }
    }
    int failed = 0;
    for (int round = 0; id >= 0 && round < again && !failed; round++) {
        struct camd_camera which = {.camera = id};
        double t = now_ms();
        rc = camd_call(cam, CAMD_OPEN, &which, sizeof(which), NULL, 0, 10000);
        printf("open camera %d: %d, took %.0f ms\n", id, rc, now_ms() - t);
        if (rc) {
            return 1;
        }
        struct camd_configure conf = {.count = jw ? 2 : 1,
            .streams = {{.id = 0, .kind = CAMD_YUV, .width = width, .height = height}, {.id = 1, .kind = CAMD_JPEG, .width = jw, .height = jh}}};
        t = now_ms();
        rc = camd_call(cam, CAMD_CONFIGURE, &conf, sizeof(conf), NULL, 0, 10000);
        printf("configure %dx%d%s: %d, took %.0f ms\n", width, height, jw ? " + JPEG" : "", rc, now_ms() - t);
        if (rc) {
            return 1;
        }
        camd_call(cam, CAMD_CONTROLS, &controls, sizeof(controls), NULL, 0, 3000);
        pthread_mutex_lock(&lock);
        frames = blank = stills = still_errors = 0;
        first_ns = last_ns = 0;
        pthread_mutex_unlock(&lock);
        struct camd_start start = {.count = 1, .streams = {0}};
        t = now_ms();
        rc = camd_call(cam, CAMD_START, &start, sizeof(start), NULL, 0, 5000);
        if (rc || wait_for(&frames, 1, 10)) {
            printf("start: %d, no frame within 10 s\n", rc);
            failed = 1;
        } else {
            printf("first frame %.0f ms after the start\n", now_ms() - t);
            failed = wait_for(&frames, want, 10 + want / 5) != 0;
        }
        if (jw && !failed) {
            struct camd_still shot = {.stream = 1, .quality = 95, .orientation = turn};
            t = now_ms();
            rc = camd_call(cam, CAMD_STILL, &shot, sizeof(shot), NULL, 0, 3000);
            if (rc || wait_for(&stills, 1, 12)) {
                printf("still: %d, nothing within 12 s\n", rc);
                failed = 1;
            } else {
                printf("still took %.0f ms\n", now_ms() - t);
            }
        }
        t = now_ms();
        rc = camd_call(cam, CAMD_STOP, NULL, 0, NULL, 0, 15000);
        pthread_mutex_lock(&lock);
        double seconds = (last_ns - first_ns) / 1e9;
        printf("stop: %d, took %.0f ms; %d frames (%d blank), %.1f per second\n", rc, now_ms() - t, frames, blank,
               seconds > 0 ? (frames - 1) / seconds : 0);
        pthread_mutex_unlock(&lock);
        t = now_ms();
        rc = camd_call(cam, CAMD_CLOSE, NULL, 0, NULL, 0, 15000);
        printf("close: %d, took %.0f ms\n", rc, now_ms() - t);
        failed = failed || rc;
    }
    camd_disconnect(cam);
    return failed ? 1 : 0;
}
