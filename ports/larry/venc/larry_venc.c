/* larry_venc: see larry_venc.h.
 *
 * How the driver wants to be used (read from its source, techpack/video/msm/vidc in the
 * phone's kernel tree, and tried on the phone):
 *  - two queues: "output" takes the raw pictures, "capture" gives the stream.  Setting the
 *    format of the capture queue opens the session with the firmware, which the kernel
 *    loads on first use;
 *  - buffers are dma-bufs from the kernel's ION allocator.  The queues are declared as
 *    V4L2_MEMORY_USERPTR, but the address is never looked at: the buffer's file descriptor
 *    goes into the first reserved field of the plane, an offset into the second, and a
 *    plane's length has to be a multiple of 4096;
 *  - the first thing that comes out after the first picture went in is a buffer flagged
 *    CODECCONFIG with the parameter sets, then one buffer per picture, flagged KEYFRAME
 *    or PFRAME;
 *  - a key frame is asked for with V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME before the picture
 *    is queued; the bit rate can be set while it runs;
 *  - the raw picture is NV12 with the chip's own padding: on this chip every row is padded
 *    to a multiple of 512 bytes and the chroma starts at a multiple of 512 rows
 *    (VENUS_Y_STRIDE and VENUS_Y_SCANLINES of msm_media_info.h say so, and the format the
 *    driver reports agrees).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>
#include <linux/v4l2-controls.h>
/* The two headers of the phone's video driver (techpack/video/include/uapi/vidc/media in
 * its kernel tree).  The first names a rate control mode that newer kernel headers, such as
 * the SDK's, define with another value: keep the driver's under a name of its own. */
#define V4L2_MPEG_VIDEO_BITRATE_MODE_CQ MSM_VIDC_BITRATE_MODE_CQ
#include <media/msm_vidc_utils.h>
#undef V4L2_MPEG_VIDEO_BITRATE_MODE_CQ
#include <media/msm_media_info.h>

#include "larry_venc.h"

#define DEVICE "/dev/video33"
#define MAX_BUFS 16
#define RAW V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE       /* pictures in */
#define STREAM V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE   /* H.264 out */

/* The kernel's ION allocator (include/uapi/linux/ion.h of the 5.4 kernel). */
struct ion_allocation_data { __u64 len; __u32 heap_id_mask; __u32 flags; __u32 fd; __u32 unused; };
struct ion_heap_data { char name[32]; __u32 type; __u32 heap_id; __u32 reserved0, reserved1, reserved2; };
struct ion_heap_query { __u32 cnt; __u32 reserved0; __u64 heaps; __u32 reserved1; __u32 reserved2; };
#define ION_IOC_ALLOC _IOWR('I', 0, struct ion_allocation_data)
#define ION_IOC_HEAP_QUERY _IOWR('I', 8, struct ion_heap_query)
#define ION_FLAG_CACHED 1

struct buf { int fd; uint8_t *map; size_t size; int queued; };

struct lv_enc {
    struct lv_params p;
    int fd, ion;
    unsigned heap_mask;
    unsigned stride, scanlines, raw_filled;
    size_t raw_size, stream_size;
    struct buf raw[MAX_BUFS], stream[MAX_BUFS];
    unsigned raw_count, stream_count;
    uint8_t header[1024];
    size_t header_size;
    uint8_t *got;               /* where pump() puts the next access unit */
    size_t got_room, got_size;
    int got_frame, got_key, got_error, dead;
    uint64_t frames, last_in_us, clock_us;
    unsigned bitrate;
};

static void say(const struct lv_enc *e, int level, const char *fmt, ...)
{
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (e->p.log) e->p.log(e->p.log_ctx, level, text);
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && errno == EINTR);
    return r;
}

static int set(struct lv_enc *e, unsigned id, int value, const char *what, int must)
{
    struct v4l2_control c = {.id = id, .value = value};
    if (!xioctl(e->fd, VIDIOC_S_CTRL, &c)) return 0;
    int err = errno;
    say(e, must ? LV_LOG_ERROR : LV_LOG_WARN, "%s = %d not taken: %s", what, value, strerror(err));
    return must ? -err : 0;
}

static int ion_buffer(struct lv_enc *e, struct buf *b, size_t size)
{
    struct ion_allocation_data a = {.len = size, .heap_id_mask = e->heap_mask, .flags = ION_FLAG_CACHED};
    if (xioctl(e->ion, ION_IOC_ALLOC, &a)) return -errno;
    b->fd = (int)a.fd;
    b->size = size;
    b->map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->map == MAP_FAILED) {
        int err = errno;
        close(b->fd);
        b->fd = -1;
        b->map = NULL;
        return -err;
    }
    return 0;
}

static int ion_open(struct lv_enc *e)
{
    e->ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (e->ion < 0) return -errno;
    struct ion_heap_data heaps[32];
    struct ion_heap_query q = {.cnt = 32, .heaps = (uintptr_t)heaps};
    memset(heaps, 0, sizeof(heaps));
    e->heap_mask = 1u << 25;                    /* the system heap of Qualcomm's kernels */
    if (!xioctl(e->ion, ION_IOC_HEAP_QUERY, &q)) {
        for (unsigned i = 0; i < q.cnt && i < 32; i++) {
            say(e, LV_LOG_DEBUG, "ion heap %u: \"%.32s\" type %u", heaps[i].heap_id, heaps[i].name, heaps[i].type);
            if (!strcmp(heaps[i].name, "system") && heaps[i].heap_id < 32) e->heap_mask = 1u << heaps[i].heap_id;
        }
    }
    return 0;
}

static int queue(struct lv_enc *e, unsigned type, unsigned index, size_t used, uint64_t time_us)
{
    struct buf *b = type == RAW ? &e->raw[index] : &e->stream[index];
    struct v4l2_plane pl;
    struct v4l2_buffer vb;
    memset(&pl, 0, sizeof(pl));
    memset(&vb, 0, sizeof(vb));
    vb.type = type;
    vb.memory = V4L2_MEMORY_USERPTR;
    vb.index = index;
    vb.length = 1;
    vb.m.planes = &pl;
    vb.timestamp.tv_sec = (long)(time_us / 1000000);
    vb.timestamp.tv_usec = (long)(time_us % 1000000);
    pl.length = (unsigned)b->size;
    pl.bytesused = (unsigned)used;
    pl.m.userptr = (unsigned long)b->map;
    pl.reserved[MSM_VIDC_BUFFER_FD] = (unsigned)b->fd;
    pl.reserved[MSM_VIDC_DATA_OFFSET] = 0;
    pl.reserved[MSM_VIDC_INPUT_TAG_1] = index + 1;
    if (xioctl(e->fd, VIDIOC_QBUF, &vb)) return -errno;
    b->queued = 1;
    return 0;
}

/* The parameter sets out of an access unit that carries them in front of the picture:
 * what lies before the first slice.  (This driver sends them in a buffer of their own;
 * this is for one that does not.) */
static size_t leading_parameter_sets(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i + 4 < n; i++) {
        if (d[i] || d[i + 1]) continue;
        size_t sc = d[i + 2] == 1 ? 3 : (d[i + 2] == 0 && d[i + 3] == 1 ? 4 : 0);
        if (!sc || i + sc >= n) continue;
        unsigned type = d[i + sc] & 0x1f;
        if (type == 1 || type == 5) return i;
        i += sc;
    }
    return 0;
}

/* Take whatever the driver has ready: events, pictures it is done with, stream buffers. */
static int pump(struct lv_enc *e, int timeout_ms)
{
    struct pollfd p = {.fd = e->fd, .events = POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM | POLLPRI};
    int n = poll(&p, 1, timeout_ms);
    if (n < 0) return errno == EINTR ? 0 : -errno;
    if (!n) return 0;
    if (p.revents & POLLPRI) {
        struct v4l2_event ev;
        memset(&ev, 0, sizeof(ev));
        while (!xioctl(e->fd, VIDIOC_DQEVENT, &ev)) {
            if (ev.type == V4L2_EVENT_MSM_VIDC_SYS_ERROR || ev.type == V4L2_EVENT_MSM_VIDC_HW_OVERLOAD ||
                ev.type == V4L2_EVENT_MSM_VIDC_HW_UNSUPPORTED || ev.type == V4L2_EVENT_MSM_VIDC_MAX_CLIENTS) {
                say(e, LV_LOG_ERROR, "the video core reports an error (event %#x)", ev.type);
                e->dead = 1;
            } else {
                say(e, LV_LOG_DEBUG, "event %#x", ev.type);
            }
            if (!ev.pending) break;
        }
    }
    if (p.revents & (POLLOUT | POLLWRNORM)) {
        struct v4l2_plane pl;
        struct v4l2_buffer vb;
        memset(&pl, 0, sizeof(pl));
        memset(&vb, 0, sizeof(vb));
        vb.type = RAW;
        vb.memory = V4L2_MEMORY_USERPTR;
        vb.length = 1;
        vb.m.planes = &pl;
        if (!xioctl(e->fd, VIDIOC_DQBUF, &vb) && vb.index < e->raw_count) e->raw[vb.index].queued = 0;
    }
    if (p.revents & (POLLIN | POLLRDNORM)) {
        struct v4l2_plane pl;
        struct v4l2_buffer vb;
        memset(&pl, 0, sizeof(pl));
        memset(&vb, 0, sizeof(vb));
        vb.type = STREAM;
        vb.memory = V4L2_MEMORY_USERPTR;
        vb.length = 1;
        vb.m.planes = &pl;
        if (!xioctl(e->fd, VIDIOC_DQBUF, &vb) && vb.index < e->stream_count) {
            struct buf *b = &e->stream[vb.index];
            size_t off = pl.reserved[MSM_VIDC_DATA_OFFSET], len = pl.bytesused;
            b->queued = 0;
            if (off > b->size || len > b->size - off) {
                say(e, LV_LOG_ERROR, "stream buffer with %zu bytes at %zu of %zu", len, off, b->size);
                e->got_error = EIO;
            } else if (vb.flags & V4L2_BUF_FLAG_CODECCONFIG) {
                if (len && len <= sizeof(e->header)) {
                    memcpy(e->header, b->map + off, len);
                    e->header_size = len;
                } else {
                    say(e, LV_LOG_ERROR, "parameter sets of %zu bytes", len);
                }
            } else if (len) {
                const uint8_t *d = b->map + off;
                size_t skip = leading_parameter_sets(d, len);
                if (skip && !e->header_size && skip <= sizeof(e->header)) {
                    memcpy(e->header, d, skip);
                    e->header_size = skip;
                }
                d += skip;
                len -= skip;
                if (!e->got) {
                    /* a picture nobody is waiting for: dropped */
                } else if (len > e->got_room) {
                    say(e, LV_LOG_ERROR, "access unit of %zu bytes, room for %zu", len, e->got_room);
                    e->got_error = ENOSPC;
                } else {
                    memcpy(e->got, d, len);
                    e->got_size = len;
                }
                e->got_frame = 1;
                e->got_key = !!(vb.flags & V4L2_BUF_FLAG_KEYFRAME);
            }
            int r = queue(e, STREAM, vb.index, 0, 0);
            if (r) {
                say(e, LV_LOG_ERROR, "stream buffer %u not taken back: %s", vb.index, strerror(-r));
                e->dead = 1;
            }
        }
    }
    if ((p.revents & (POLLERR | POLLHUP | POLLNVAL)) && !(p.revents & (POLLIN | POLLOUT | POLLPRI | POLLRDNORM | POLLWRNORM))) {
        say(e, LV_LOG_ERROR, "the device reports an error (poll %#x)", p.revents);
        e->dead = 1;
    }
    return 1;
}

static unsigned level_for(const struct lv_params *p)
{
    /* Table A-1 of the standard, by macroblocks a second and macroblocks a picture. */
    static const struct { unsigned level, mbps, fs, kbps; } t[] = {
        {30, 40500, 1620, 10000}, {31, 108000, 3600, 14000}, {32, 216000, 5120, 20000}, {40, 245760, 8192, 20000},
        {41, 245760, 8192, 50000}, {42, 522240, 8704, 50000}, {50, 589824, 22080, 135000}, {51, 983040, 36864, 240000},
        {52, 2073600, 36864, 240000}};
    unsigned fs = ((p->width + 15) / 16) * ((p->height + 15) / 16), mbps = fs * (p->fps ? p->fps : 30);
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (fs <= t[i].fs && mbps <= t[i].mbps && p->bitrate / 1000 <= t[i].kbps) return t[i].level;
    return 52;
}

static int v4l2_level(unsigned level)
{
    switch (level) {
    case 10: return V4L2_MPEG_VIDEO_H264_LEVEL_1_0;
    case 11: return V4L2_MPEG_VIDEO_H264_LEVEL_1_1;
    case 12: return V4L2_MPEG_VIDEO_H264_LEVEL_1_2;
    case 13: return V4L2_MPEG_VIDEO_H264_LEVEL_1_3;
    case 20: return V4L2_MPEG_VIDEO_H264_LEVEL_2_0;
    case 21: return V4L2_MPEG_VIDEO_H264_LEVEL_2_1;
    case 22: return V4L2_MPEG_VIDEO_H264_LEVEL_2_2;
    case 30: return V4L2_MPEG_VIDEO_H264_LEVEL_3_0;
    case 31: return V4L2_MPEG_VIDEO_H264_LEVEL_3_1;
    case 32: return V4L2_MPEG_VIDEO_H264_LEVEL_3_2;
    case 40: return V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
    case 41: return V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
    case 42: return V4L2_MPEG_VIDEO_H264_LEVEL_4_2;
    case 50: return V4L2_MPEG_VIDEO_H264_LEVEL_5_0;
    case 51: return V4L2_MPEG_VIDEO_H264_LEVEL_5_1;
    case 52: return V4L2_MPEG_VIDEO_H264_LEVEL_5_2;
    default: return -1;
    }
}

static void fill(struct lv_enc *e, struct buf *b, const struct lv_frame *f)
{
    unsigned w = e->p.width, h = e->p.height, cw = w / 2, ch = h / 2;
    uint8_t *dy = b->map, *dc = b->map + (size_t)e->stride * e->scanlines;
    if (f->turned) {            /* rows from the last to the first, each from its end */
        for (unsigned r = 0; r < h; r++) {
            const uint8_t *s = f->y + (size_t)r * f->y_stride;
            uint8_t *d = dy + (size_t)(h - 1 - r) * e->stride + (w - 1);
            for (unsigned c = 0; c < w; c++) d[-(ptrdiff_t)c] = s[c];
        }
        for (unsigned r = 0; r < ch; r++) {
            const uint8_t *su = f->u + (size_t)r * f->c_stride;
            const uint8_t *sv = f->chroma == LV_CHROMA_PLANAR ? f->v + (size_t)r * f->c_stride : NULL;
            uint8_t *d = dc + (size_t)(ch - 1 - r) * e->stride + 2 * (size_t)(cw - 1);
            if (f->chroma == LV_CHROMA_UV) {
                for (unsigned c = 0; c < cw; c++) { d[-2 * (ptrdiff_t)c] = su[2 * c]; d[-2 * (ptrdiff_t)c + 1] = su[2 * c + 1]; }
            } else if (f->chroma == LV_CHROMA_VU) {
                for (unsigned c = 0; c < cw; c++) { d[-2 * (ptrdiff_t)c] = su[2 * c + 1]; d[-2 * (ptrdiff_t)c + 1] = su[2 * c]; }
            } else {
                for (unsigned c = 0; c < cw; c++) { d[-2 * (ptrdiff_t)c] = su[c]; d[-2 * (ptrdiff_t)c + 1] = sv[c]; }
            }
        }
        return;
    }
    for (unsigned r = 0; r < h; r++) memcpy(dy + (size_t)r * e->stride, f->y + (size_t)r * f->y_stride, w);
    for (unsigned r = 0; r < ch; r++) {
        uint8_t *d = dc + (size_t)r * e->stride;
        if (f->chroma == LV_CHROMA_UV) {
            memcpy(d, f->u + (size_t)r * f->c_stride, 2 * cw);
        } else if (f->chroma == LV_CHROMA_VU) {
            const uint8_t *s = f->u + (size_t)r * f->c_stride;
            for (unsigned c = 0; c < cw; c++) { d[2 * c] = s[2 * c + 1]; d[2 * c + 1] = s[2 * c]; }
        } else {
            const uint8_t *su = f->u + (size_t)r * f->c_stride, *sv = f->v + (size_t)r * f->c_stride;
            for (unsigned c = 0; c < cw; c++) { d[2 * c] = su[c]; d[2 * c + 1] = sv[c]; }
        }
    }
}

static int free_raw(struct lv_enc *e)
{
    for (int tries = 0; tries < 200 && !e->dead; tries++) {
        for (unsigned i = 0; i < e->raw_count; i++)
            if (!e->raw[i].queued) return (int)i;
        pump(e, 10);
    }
    return -1;
}

static int encode(struct lv_enc *e, const struct lv_frame *f, uint8_t *out, size_t room, size_t *size, int *key, int wait_ms)
{
    if (e->dead) return -EIO;
    if (f->bitrate && f->bitrate != e->bitrate) {
        if (!set(e, V4L2_CID_MPEG_VIDEO_BITRATE, (int)f->bitrate, "bit rate", 0)) e->bitrate = f->bitrate;
    }
    if (f->key && e->frames) set(e, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "key frame request", 0);
    int i = free_raw(e);
    if (i < 0) {
        say(e, LV_LOG_ERROR, "no picture buffer came back from the driver");
        return -EIO;
    }
    if (f->y) fill(e, &e->raw[i], f);
    if (f->copied) f->copied(f->copied_ctx);
    /* The driver's rate control goes by these times: keep them growing, whatever came in. */
    uint64_t step = 1000000 / (e->p.fps ? e->p.fps : 30);
    if (e->frames) {
        uint64_t d = f->time_us > e->last_in_us ? f->time_us - e->last_in_us : 0;
        if (d >= 1000 && d <= 1000000) step = d;
        e->clock_us += step;
    }
    e->last_in_us = f->time_us;
    e->got = out;
    e->got_room = room;
    e->got_size = 0;
    e->got_frame = e->got_key = e->got_error = 0;
    int r = queue(e, RAW, (unsigned)i, e->raw_filled, e->clock_us);
    if (r) {
        say(e, LV_LOG_ERROR, "picture not taken: %s", strerror(-r));
        return r;
    }
    e->frames++;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (!e->got_frame && !e->dead && !e->got_error) {
        pump(e, 50);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 > wait_ms) break;
    }
    e->got = NULL;
    if (e->dead) return -EIO;
    if (e->got_error) return -e->got_error;
    if (!e->got_frame) {
        say(e, LV_LOG_ERROR, "no access unit %d ms after picture %llu went in", wait_ms, (unsigned long long)e->frames);
        return -ETIMEDOUT;
    }
    if (size) *size = e->got_size;
    if (key) *key = e->got_key;
    return 0;
}

struct lv_enc *lv_open(const struct lv_params *p)
{
    struct lv_enc *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->p = *p;
    e->fd = e->ion = -1;
    for (unsigned i = 0; i < MAX_BUFS; i++) e->raw[i].fd = e->stream[i].fd = -1;
    if (!p->width || !p->height || (p->width & 1) || (p->height & 1)) {
        say(e, LV_LOG_ERROR, "picture size %u x %u", p->width, p->height);
        goto fail;
    }
    if (!e->p.fps) e->p.fps = 30;
    e->fd = open(DEVICE, O_RDWR | O_CLOEXEC);
    if (e->fd < 0) {
        say(e, LV_LOG_ERROR, "%s: %s", DEVICE, strerror(errno));
        goto fail;
    }
    int r = ion_open(e);
    if (r) {
        say(e, LV_LOG_ERROR, "/dev/ion: %s", strerror(-r));
        goto fail;
    }
    static const unsigned events[] = {V4L2_EVENT_MSM_VIDC_SYS_ERROR, V4L2_EVENT_MSM_VIDC_FLUSH_DONE,
        V4L2_EVENT_MSM_VIDC_HW_OVERLOAD, V4L2_EVENT_MSM_VIDC_HW_UNSUPPORTED, V4L2_EVENT_MSM_VIDC_MAX_CLIENTS};
    for (unsigned i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        struct v4l2_event_subscription s = {.type = events[i]};
        if (xioctl(e->fd, VIDIOC_SUBSCRIBE_EVENT, &s)) say(e, LV_LOG_WARN, "event %#x: %s", events[i], strerror(errno));
    }

    struct v4l2_format f;
    memset(&f, 0, sizeof(f));
    f.type = STREAM;
    f.fmt.pix_mp.width = p->width;
    f.fmt.pix_mp.height = p->height;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
    f.fmt.pix_mp.num_planes = 1;
    if (xioctl(e->fd, VIDIOC_S_FMT, &f)) {   /* the firmware is loaded and the session opened here */
        say(e, LV_LOG_ERROR, "H.264 %u x %u not accepted: %s", p->width, p->height, strerror(errno));
        goto fail;
    }
    e->stream_size = f.fmt.pix_mp.plane_fmt[0].sizeimage;
    memset(&f, 0, sizeof(f));
    f.type = RAW;
    f.fmt.pix_mp.width = p->width;
    f.fmt.pix_mp.height = p->height;
    f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    f.fmt.pix_mp.num_planes = 1;
    if (xioctl(e->fd, VIDIOC_S_FMT, &f)) {
        say(e, LV_LOG_ERROR, "NV12 %u x %u not accepted: %s", p->width, p->height, strerror(errno));
        goto fail;
    }
    e->raw_size = f.fmt.pix_mp.plane_fmt[0].sizeimage;
    e->stride = VENUS_Y_STRIDE(COLOR_FMT_NV12, p->width);
    e->scanlines = VENUS_Y_SCANLINES(COLOR_FMT_NV12, p->height);
    e->raw_filled = e->stride * e->scanlines + e->stride * VENUS_UV_SCANLINES(COLOR_FMT_NV12, p->height);
    if (f.fmt.pix_mp.plane_fmt[0].bytesperline != e->stride || e->raw_filled > e->raw_size ||
        (e->raw_size & 4095) || (e->stream_size & 4095) || !e->stream_size) {
        say(e, LV_LOG_ERROR, "unexpected buffer layout: stride %u/%u, %u of %zu bytes, stream %zu",
            f.fmt.pix_mp.plane_fmt[0].bytesperline, e->stride, e->raw_filled, e->raw_size, e->stream_size);
        goto fail;
    }

    unsigned level = p->level && v4l2_level(p->level) >= 0 ? p->level : level_for(&e->p);
    if (level < level_for(&e->p)) level = level_for(&e->p);
    int profile = p->profile == LV_PROFILE_BASELINE ? V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE :
                  p->profile == LV_PROFILE_MAIN ? V4L2_MPEG_VIDEO_H264_PROFILE_MAIN : V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;
    e->bitrate = p->bitrate;
    if (set(e, V4L2_CID_MPEG_VIDC_VIDEO_FRAME_RATE, (int)(e->p.fps << 16), "frame rate", 1) ||
        set(e, V4L2_CID_MPEG_VIDEO_H264_PROFILE, profile, "profile", 1) ||
        set(e, V4L2_CID_MPEG_VIDEO_H264_LEVEL, v4l2_level(level), "level", 1) ||
        set(e, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "B frames", 1) ||
        /* the key frames are asked for one by one (lv_frame.key), so that they fall where the caller counts them */
        set(e, V4L2_CID_MPEG_VIDEO_GOP_SIZE, 0xFFFFFFF, "pictures between key frames", 1))
        goto fail;
    set(e, V4L2_CID_MPEG_VIDEO_H264_ENTROPY_MODE, p->profile == LV_PROFILE_BASELINE ?
        V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CAVLC : V4L2_MPEG_VIDEO_H264_ENTROPY_MODE_CABAC, "entropy coding", 0);
    int fixed_qp = 0;
    if (p->rc == LV_RC_CQP) {
        /* Without rate control the driver insists on a quantiser for the I frames (the
         * controls carry HEVC in their names and serve both codecs). */
        int qp = p->qp < 1 ? 28 : p->qp > 51 ? 51 : (int)p->qp;
        struct v4l2_control off = {.id = V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, .value = 0};
        struct v4l2_control iqp = {.id = V4L2_CID_MPEG_VIDEO_HEVC_I_FRAME_QP, .value = qp};
        if (!xioctl(e->fd, VIDIOC_S_CTRL, &iqp) && !xioctl(e->fd, VIDIOC_S_CTRL, &off)) {
            set(e, V4L2_CID_MPEG_VIDEO_HEVC_P_FRAME_QP, qp, "QP of P frames", 0);
            fixed_qp = 1;
        } else {
            say(e, LV_LOG_WARN, "fixed quantiser %d not taken (%s): rate control instead", qp, strerror(errno));
            set(e, V4L2_CID_MPEG_VIDEO_FRAME_RC_ENABLE, 1, "rate control on", 0);
        }
    }
    if (!fixed_qp) {
        if (set(e, V4L2_CID_MPEG_VIDEO_BITRATE_MODE, p->rc == LV_RC_CBR ? V4L2_MPEG_VIDEO_BITRATE_MODE_CBR :
                V4L2_MPEG_VIDEO_BITRATE_MODE_VBR, "rate control", 1) ||
            set(e, V4L2_CID_MPEG_VIDEO_BITRATE, (int)(p->bitrate ? p->bitrate : 1000000), "bit rate", 1))
            goto fail;
    }
    /* One picture at a time, each waited for: the driver has to be told, or it is far too
     * slow.  Left alone it sees that pictures never queue up, takes that for slack and steps
     * its clock down below what the picture rate needs: 55 ms a picture at 1920 x 1080 and
     * 30 a second.  Low latency mode switches that scaling off (and the firmware's two-stage
     * pipeline, which only pays when pictures overlap): 25 ms.  An operating rate of twice
     * the picture rate sizes the clock for that: 16 ms, at 60 a second too.  The operating
     * rate does not count for the driver's limit on what may run at once. */
    set(e, V4L2_CID_MPEG_VIDC_VIDEO_LOWLATENCY_MODE, 1, "low latency mode", 0);
    set(e, V4L2_CID_MPEG_VIDC_VIDEO_OPERATING_RATE, (int)((2 * e->p.fps) << 16), "operating rate", 0);
    if (p->primaries || p->transfer || p->matrix) {
        set(e, V4L2_CID_MPEG_VIDC_VIDEO_COLOR_SPACE, (int)(p->primaries ? p->primaries : 2), "colour primaries", 0);
        set(e, V4L2_CID_MPEG_VIDC_VIDEO_TRANSFER_CHARS, (int)(p->transfer ? p->transfer : 2), "transfer characteristics", 0);
        set(e, V4L2_CID_MPEG_VIDC_VIDEO_MATRIX_COEFFS, (int)(p->matrix ? p->matrix : 2), "matrix coefficients", 0);
        set(e, V4L2_CID_MPEG_VIDC_VIDEO_FULL_RANGE, p->full_range ? 1 : 0, "full range", 0);
    }

    struct v4l2_control c = {.id = V4L2_CID_MIN_BUFFERS_FOR_OUTPUT};
    e->raw_count = !xioctl(e->fd, VIDIOC_G_CTRL, &c) && c.value > 0 ? (unsigned)c.value : 4;
    c.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    c.value = 0;
    e->stream_count = !xioctl(e->fd, VIDIOC_G_CTRL, &c) && c.value > 0 ? (unsigned)c.value : 5;
    if (e->raw_count > MAX_BUFS || e->stream_count > MAX_BUFS) {
        say(e, LV_LOG_ERROR, "the driver wants %u + %u buffers", e->raw_count, e->stream_count);
        goto fail;
    }
    struct v4l2_requestbuffers rb = {.count = e->raw_count, .type = RAW, .memory = V4L2_MEMORY_USERPTR};
    if (xioctl(e->fd, VIDIOC_REQBUFS, &rb) || rb.count != e->raw_count) {
        say(e, LV_LOG_ERROR, "%u picture buffers: %s (%u)", e->raw_count, strerror(errno), rb.count);
        goto fail;
    }
    rb = (struct v4l2_requestbuffers){.count = e->stream_count, .type = STREAM, .memory = V4L2_MEMORY_USERPTR};
    if (xioctl(e->fd, VIDIOC_REQBUFS, &rb) || rb.count != e->stream_count) {
        say(e, LV_LOG_ERROR, "%u stream buffers: %s (%u)", e->stream_count, strerror(errno), rb.count);
        goto fail;
    }
    for (unsigned i = 0; i < e->raw_count; i++)
        if ((r = ion_buffer(e, &e->raw[i], e->raw_size))) break;
    for (unsigned i = 0; !r && i < e->stream_count; i++) r = ion_buffer(e, &e->stream[i], e->stream_size);
    if (r) {
        say(e, LV_LOG_ERROR, "no memory for the buffers (%u x %zu + %u x %zu bytes): %s",
            e->raw_count, e->raw_size, e->stream_count, e->stream_size, strerror(-r));
        goto fail;
    }
    int type = STREAM;
    if (xioctl(e->fd, VIDIOC_STREAMON, &type)) {
        say(e, LV_LOG_ERROR, "stream queue does not start: %s", strerror(errno));
        goto fail;
    }
    type = RAW;
    if (xioctl(e->fd, VIDIOC_STREAMON, &type)) {
        say(e, LV_LOG_ERROR, "the encoder does not start: %s", strerror(errno));
        goto fail;
    }
    for (unsigned i = 0; i < e->stream_count; i++) {
        if ((r = queue(e, STREAM, i, 0, 0))) {
            say(e, LV_LOG_ERROR, "stream buffer %u not taken: %s", i, strerror(-r));
            goto fail;
        }
    }
    /* The parameter sets only come out with the first picture.  A caller wants them before
     * it hands over its first one, so a grey picture goes in now and its access unit is
     * thrown away; the caller's first picture is then made a key frame, and a stream that
     * starts there is complete. */
    unsigned n = e->stride * e->scanlines;
    memset(e->raw[0].map, 16, n);
    memset(e->raw[0].map + n, 128, e->raw_filled - n);
    struct lv_frame grey = {0};
    r = encode(e, &grey, NULL, 0, NULL, NULL, 3000);
    if (r && r != -ENOSPC) goto fail;
    for (int i = 0; i < 20 && !e->header_size && !e->dead; i++) pump(e, 50);
    if (!e->header_size) {
        say(e, LV_LOG_ERROR, "the encoder gave no parameter sets");
        goto fail;
    }
    say(e, LV_LOG_INFO, "hardware encoder: %u x %u (buffer %u x %u), %u fps, %u bit/s, level %u.%u, %u + %u buffers, %zu bytes of parameter sets",
        p->width, p->height, e->stride, e->scanlines, e->p.fps, p->bitrate, level / 10, level % 10,
        e->raw_count, e->stream_count, e->header_size);
    return e;
fail:
    lv_close(e);
    return NULL;
}

int lv_header(struct lv_enc *e, const uint8_t **data, size_t *size)
{
    if (!e || !e->header_size) return -EINVAL;
    *data = e->header;
    *size = e->header_size;
    return 0;
}

int lv_encode(struct lv_enc *e, const struct lv_frame *f, uint8_t *out, size_t room, size_t *size, int *key)
{
    if (!e || !f || !f->y || !f->u || (f->chroma == LV_CHROMA_PLANAR && !f->v) || !out) return -EINVAL;
    struct lv_frame g = *f;
    if (e->frames == 1) g.key = 1;          /* the first after the grey one */
    return encode(e, &g, out, room, size, key, 2000);
}

void lv_close(struct lv_enc *e)
{
    if (!e) return;
    if (e->fd >= 0) {
        int type = RAW;
        xioctl(e->fd, VIDIOC_STREAMOFF, &type);
        type = STREAM;
        xioctl(e->fd, VIDIOC_STREAMOFF, &type);
        close(e->fd);
    }
    for (unsigned i = 0; i < MAX_BUFS; i++) {
        struct buf *b[2] = {&e->raw[i], &e->stream[i]};
        for (int k = 0; k < 2; k++) {
            if (b[k]->map) munmap(b[k]->map, b[k]->size);
            if (b[k]->fd >= 0) close(b[k]->fd);
        }
    }
    if (e->ion >= 0) close(e->ion);
    free(e);
}
