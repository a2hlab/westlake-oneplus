/*
 * dodge_venc.c: OnePlus 13 (SM8750 / Iris35) hardware H.264 encoder client
 * over V4L2 M2M (/dev/video33, msm_video.ko) + Linux 6.6 DMA-BUF heaps
 * (/dev/dma_heap/qcom,system).
 *
 * Self-contained: requires only standard Linux UAPI headers from the OHOS NDK.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/v4l2-controls.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dodge_venc.h"

#define VENC_DEV    "/dev/video33"
#define MAX_BUFS    12
#define RAW_Q       V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define STREAM_Q    V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#ifndef V4L2_BUF_FLAG_CODECCONFIG
#define V4L2_BUF_FLAG_CODECCONFIG 0x01000000u
#endif

/* Linux 6.6 <linux/dma-heap.h> UAPI */
struct dodge_dma_heap_alloc {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define DODGE_DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct dodge_dma_heap_alloc)

struct dmabuf {
    int      fd;
    uint8_t *map;
    size_t   size;
    int      queued;
};

struct lv_enc {
    struct lv_params p;
    int      fd;
    int      heap_fd;
    unsigned stride;
    unsigned scanlines;
    unsigned raw_filled;
    size_t   raw_size;
    size_t   stream_size;
    struct dmabuf raw[MAX_BUFS];
    struct dmabuf stream[MAX_BUFS];
    unsigned raw_count;
    unsigned stream_count;
    int      streaming;
    uint8_t  header[1024];
    size_t   header_size;
    uint64_t frames;
    unsigned bitrate;
};

static void say(const struct lv_enc *e, int level, const char *fmt, ...) {
    if (!e || !e->p.log) return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    e->p.log(e->p.log_ctx, level, buf);
}

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do { r = ioctl(fd, req, arg); } while (r < 0 && errno == EINTR);
    return r;
}

static void set_ctrl(struct lv_enc *e, uint32_t id, int32_t val) {
    struct v4l2_control c = { .id = id, .value = val };
    (void)xioctl(e->fd, VIDIOC_S_CTRL, &c);
}

static int alloc_buf(struct lv_enc *e, struct dmabuf *b, size_t size) {
    size = (size + 4095u) & ~4095u;
    struct dodge_dma_heap_alloc a = {
        .len = size,
        .fd = 0,
        .fd_flags = O_RDWR | O_CLOEXEC,
        .heap_flags = 0,
    };
    if (xioctl(e->heap_fd, DODGE_DMA_HEAP_IOCTL_ALLOC, &a) != 0) return -errno;
    void *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, (int)a.fd, 0);
    if (m == MAP_FAILED) {
        int err = errno;
        close((int)a.fd);
        return -err;
    }
    b->fd = (int)a.fd;
    b->map = (uint8_t *)m;
    b->size = size;
    b->queued = 0;
    return 0;
}

static void free_buf(struct dmabuf *b) {
    if (b->map && b->map != MAP_FAILED) munmap(b->map, b->size);
    if (b->fd >= 0) close(b->fd);
    b->map = NULL;
    b->fd = -1;
    b->size = 0;
    b->queued = 0;
}

static int qbuf(struct lv_enc *e, uint32_t type, unsigned idx, size_t used, uint64_t ts_us) {
    struct dmabuf *b = (type == RAW_Q) ? &e->raw[idx] : &e->stream[idx];
    struct v4l2_plane pl;
    struct v4l2_buffer vb;
    memset(&pl, 0, sizeof(pl));
    memset(&vb, 0, sizeof(vb));
    pl.m.fd = b->fd;
    pl.length = (uint32_t)b->size;
    pl.bytesused = (uint32_t)used;
    vb.type = type;
    vb.memory = V4L2_MEMORY_DMABUF;
    vb.index = idx;
    vb.length = 1;
    vb.m.planes = &pl;
    vb.timestamp.tv_sec = (long)(ts_us / 1000000ull);
    vb.timestamp.tv_usec = (long)(ts_us % 1000000ull);
    if (xioctl(e->fd, VIDIOC_QBUF, &vb) != 0) return -errno;
    b->queued = 1;
    return 0;
}

static size_t leading_parameter_sets(const uint8_t *d, size_t n) {
    for (size_t i = 0; i + 4 < n; i++) {
        if (d[i] || d[i + 1]) continue;
        size_t sc = (d[i + 2] == 1) ? 3u : ((d[i + 2] == 0 && d[i + 3] == 1) ? 4u : 0u);
        if (!sc || i + sc >= n) continue;
        unsigned nal_type = d[i + sc] & 0x1fu;
        if (nal_type == 1u || nal_type == 5u) return i;
        i += sc;
    }
    return 0;
}

/* Pack I420 / NV12 / NV21 input into Iris35 NV12 output buffer (optional 180° flip). */
static void copy_frame_to_nv12(struct lv_enc *e, uint8_t *dst, const struct lv_frame *f) {
    unsigned w = e->p.width, h = e->p.height;
    unsigned ds = e->stride;
    uint8_t *dst_uv = dst + (size_t)ds * e->scanlines;
    unsigned cw = w / 2u, ch = h / 2u;

    if (!f->turned) {
        for (unsigned y = 0; y < h; y++) {
            memcpy(dst + (size_t)y * ds, f->y + (size_t)y * f->y_stride, w);
        }
        if (f->chroma == LV_CHROMA_UV) {
            for (unsigned y = 0; y < ch; y++) {
                memcpy(dst_uv + (size_t)y * ds, f->u + (size_t)y * f->c_stride, w);
            }
        } else if (f->chroma == LV_CHROMA_VU) {
            for (unsigned y = 0; y < ch; y++) {
                const uint8_t *src = f->u + (size_t)y * f->c_stride;
                uint8_t *out = dst_uv + (size_t)y * ds;
                for (unsigned x = 0; x < cw; x++) {
                    out[2 * x] = src[2 * x + 1];
                    out[2 * x + 1] = src[2 * x];
                }
            }
        } else {
            for (unsigned y = 0; y < ch; y++) {
                const uint8_t *su = f->u + (size_t)y * f->c_stride;
                const uint8_t *sv = f->v + (size_t)y * f->c_stride;
                uint8_t *out = dst_uv + (size_t)y * ds;
                for (unsigned x = 0; x < cw; x++) {
                    out[2 * x] = su[x];
                    out[2 * x + 1] = sv[x];
                }
            }
        }
    } else {
        for (unsigned y = 0; y < h; y++) {
            const uint8_t *src = f->y + (size_t)(h - 1u - y) * f->y_stride;
            uint8_t *out = dst + (size_t)y * ds;
            for (unsigned x = 0; x < w; x++) out[x] = src[w - 1u - x];
        }
        for (unsigned y = 0; y < ch; y++) {
            uint8_t *out = dst_uv + (size_t)y * ds;
            unsigned sy = ch - 1u - y;
            if (f->chroma == LV_CHROMA_UV) {
                const uint8_t *src = f->u + (size_t)sy * f->c_stride;
                for (unsigned x = 0; x < cw; x++) {
                    unsigned sx = cw - 1u - x;
                    out[2 * x] = src[2 * sx];
                    out[2 * x + 1] = src[2 * sx + 1];
                }
            } else if (f->chroma == LV_CHROMA_VU) {
                const uint8_t *src = f->u + (size_t)sy * f->c_stride;
                for (unsigned x = 0; x < cw; x++) {
                    unsigned sx = cw - 1u - x;
                    out[2 * x] = src[2 * sx + 1];
                    out[2 * x + 1] = src[2 * sx];
                }
            } else {
                const uint8_t *su = f->u + (size_t)sy * f->c_stride;
                const uint8_t *sv = f->v + (size_t)sy * f->c_stride;
                for (unsigned x = 0; x < cw; x++) {
                    unsigned sx = cw - 1u - x;
                    out[2 * x] = su[sx];
                    out[2 * x + 1] = sv[sx];
                }
            }
        }
    }
}

static int drain_raw(struct lv_enc *e) {
    struct v4l2_plane pl;
    struct v4l2_buffer vb;
    memset(&pl, 0, sizeof(pl));
    memset(&vb, 0, sizeof(vb));
    vb.type = RAW_Q;
    vb.memory = V4L2_MEMORY_DMABUF;
    vb.length = 1;
    vb.m.planes = &pl;
    while (xioctl(e->fd, VIDIOC_DQBUF, &vb) == 0) {
        if (vb.index < e->raw_count) e->raw[vb.index].queued = 0;
        memset(&pl, 0, sizeof(pl));
        memset(&vb, 0, sizeof(vb));
        vb.type = RAW_Q;
        vb.memory = V4L2_MEMORY_DMABUF;
        vb.length = 1;
        vb.m.planes = &pl;
    }
    return 0;
}

static int encode_internal(struct lv_enc *e, int is_probe, const struct lv_frame *f,
                           uint8_t *out, size_t room, size_t *out_sz, int *out_key) {
    drain_raw(e);
    unsigned idx = e->raw_count;
    for (unsigned i = 0; i < e->raw_count; i++) {
        if (!e->raw[i].queued) { idx = i; break; }
    }
    if (idx == e->raw_count) {
        struct pollfd p = { .fd = e->fd, .events = POLLOUT | POLLWRNORM };
        if (poll(&p, 1, 1000) > 0) drain_raw(e);
        for (unsigned i = 0; i < e->raw_count; i++) {
            if (!e->raw[i].queued) { idx = i; break; }
        }
        if (idx == e->raw_count) return -EAGAIN;
    }

    if (is_probe) {
        memset(e->raw[idx].map, 0x80, e->raw_filled);
        set_ctrl(e, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1);
    } else {
        copy_frame_to_nv12(e, e->raw[idx].map, f);
        if (f->copied) f->copied(f->copied_ctx);
        if (f->bitrate && f->bitrate != e->bitrate) {
            set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE, (int32_t)f->bitrate);
            e->bitrate = f->bitrate;
        }
        if (f->key) set_ctrl(e, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1);
    }

    uint64_t ts = is_probe ? 0ull : f->time_us;
    int rc = qbuf(e, RAW_Q, idx, e->raw_filled, ts);
    if (rc != 0) return rc;

    /* Wait for encoded H.264 access unit on CAPTURE queue */
    for (int iter = 0; iter < 40; iter++) {
        struct pollfd p = { .fd = e->fd, .events = POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM };
        int pr = poll(&p, 1, 1000);
        if (pr <= 0) return (pr == 0) ? -ETIMEDOUT : -errno;
        if (p.revents & (POLLOUT | POLLWRNORM)) drain_raw(e);
        if (p.revents & (POLLIN | POLLRDNORM)) {
            struct v4l2_plane pl;
            struct v4l2_buffer vb;
            memset(&pl, 0, sizeof(pl));
            memset(&vb, 0, sizeof(vb));
            vb.type = STREAM_Q;
            vb.memory = V4L2_MEMORY_DMABUF;
            vb.length = 1;
            vb.m.planes = &pl;
            if (xioctl(e->fd, VIDIOC_DQBUF, &vb) != 0) continue;
            if (vb.index >= e->stream_count) continue;
            struct dmabuf *sb = &e->stream[vb.index];
            sb->queued = 0;
            size_t off = pl.data_offset;
            size_t len = pl.bytesused;
            int is_key = (vb.flags & V4L2_BUF_FLAG_KEYFRAME) ? 1 : 0;
            int is_cfg = (vb.flags & V4L2_BUF_FLAG_CODECCONFIG) ? 1 : 0;

            int ret = 0;
            if (len > 0 && off <= sb->size && len <= sb->size - off) {
                const uint8_t *d = sb->map + off;
                if (is_cfg) {
                    if (len <= sizeof(e->header)) {
                        memcpy(e->header, d, len);
                        e->header_size = len;
                    }
                    (void)qbuf(e, STREAM_Q, vb.index, 0, 0);
                    continue;
                }
                size_t ps = leading_parameter_sets(d, len);
                if (ps > 0 && ps <= sizeof(e->header)) {
                    memcpy(e->header, d, ps);
                    e->header_size = ps;
                    if (!is_probe) {
                        d += ps;
                        len -= ps;
                    }
                }
                if (!is_probe && out) {
                    if (len > room) {
                        ret = -ENOSPC;
                    } else {
                        memcpy(out, d, len);
                        if (out_sz) *out_sz = len;
                        if (out_key) *out_key = is_key;
                    }
                }
            }
            (void)qbuf(e, STREAM_Q, vb.index, 0, 0);
            drain_raw(e);
            if (!is_probe) e->frames++;
            return ret;
        }
    }
    return -ETIMEDOUT;
}

static int level_to_v4l2(unsigned lv) {
    switch (lv) {
    case 30: return V4L2_MPEG_VIDEO_H264_LEVEL_3_0;
    case 31: return V4L2_MPEG_VIDEO_H264_LEVEL_3_1;
    case 32: return V4L2_MPEG_VIDEO_H264_LEVEL_3_2;
    case 40: return V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
    case 41: return V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
    case 42: return V4L2_MPEG_VIDEO_H264_LEVEL_4_2;
    case 50: return V4L2_MPEG_VIDEO_H264_LEVEL_5_0;
    case 51: return V4L2_MPEG_VIDEO_H264_LEVEL_5_1;
    default: return V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
    }
}

struct lv_enc *lv_open(const struct lv_params *p) {
    if (!p || !p->width || !p->height || (p->width & 1u) || (p->height & 1u)) return NULL;
    struct lv_enc *e = (struct lv_enc *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->p = *p;
    if (!e->p.fps) e->p.fps = 30;
    if (!e->p.bitrate) e->p.bitrate = (p->width >= 1920) ? 16000000u : 4000000u;
    e->bitrate = e->p.bitrate;
    e->fd = -1;
    e->heap_fd = -1;
    for (int i = 0; i < MAX_BUFS; i++) { e->raw[i].fd = -1; e->stream[i].fd = -1; }

    e->heap_fd = open("/dev/dma_heap/qcom,system", O_RDONLY | O_CLOEXEC);
    if (e->heap_fd < 0) e->heap_fd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (e->heap_fd < 0) {
        say(e, LV_LOG_ERROR, "open dma_heap failed: %s", strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->fd = open(VENC_DEV, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (e->fd < 0) {
        say(e, LV_LOG_ERROR, "open %s failed: %s", VENC_DEV, strerror(errno));
        lv_close(e);
        return NULL;
    }

    /* Set OUTPUT (NV12) first so Iris35 sets exact coded dimensions */
    struct v4l2_format of;
    memset(&of, 0, sizeof(of));
    of.type = RAW_Q;
    of.fmt.pix_mp.width = e->p.width;
    of.fmt.pix_mp.height = e->p.height;
    of.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    of.fmt.pix_mp.num_planes = 1;
    if (xioctl(e->fd, VIDIOC_S_FMT, &of) != 0) {
        say(e, LV_LOG_ERROR, "S_FMT OUTPUT %ux%u failed: %s", e->p.width, e->p.height, strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->stride = of.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (e->stride < e->p.width) e->stride = (e->p.width + 127u) & ~127u;
    e->raw_filled = of.fmt.pix_mp.plane_fmt[0].sizeimage;
    /* Compute Iris35 NV12 chroma plane row offset (aligned scanlines) */
    e->scanlines = (e->p.height + 31u) & ~31u;
    if ((size_t)e->stride * e->scanlines * 3u / 2u > e->raw_filled) {
        e->scanlines = e->p.height;
    }
    e->raw_size = (e->raw_filled + 4095u) & ~4095u;

    struct v4l2_format cf;
    memset(&cf, 0, sizeof(cf));
    cf.type = STREAM_Q;
    cf.fmt.pix_mp.width = e->p.width;
    cf.fmt.pix_mp.height = e->p.height;
    cf.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_H264;
    cf.fmt.pix_mp.num_planes = 1;
    if (xioctl(e->fd, VIDIOC_S_FMT, &cf) != 0) {
        say(e, LV_LOG_ERROR, "S_FMT CAPTURE H264 failed: %s", strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->stream_size = cf.fmt.pix_mp.plane_fmt[0].sizeimage;
    if (e->stream_size < (2u << 20)) e->stream_size = 2u << 20;
    e->stream_size = (e->stream_size + 4095u) & ~4095u;

    struct v4l2_streamparm sp;
    memset(&sp, 0, sizeof(sp));
    sp.type = RAW_Q;
    sp.parm.output.timeperframe.numerator = 1;
    sp.parm.output.timeperframe.denominator = e->p.fps;
    (void)xioctl(e->fd, VIDIOC_S_PARM, &sp);

    /* Configure H.264 encoder controls */
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0);
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_HEADER_MODE, V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME);
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_H264_PROFILE,
             e->p.profile == LV_PROFILE_HIGH ? V4L2_MPEG_VIDEO_H264_PROFILE_HIGH :
             e->p.profile == LV_PROFILE_MAIN ? V4L2_MPEG_VIDEO_H264_PROFILE_MAIN :
                                               V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE);
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_H264_LEVEL, level_to_v4l2(e->p.level));
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE_MODE,
             e->p.rc == LV_RC_CBR ? V4L2_MPEG_VIDEO_BITRATE_MODE_CBR :
                                    V4L2_MPEG_VIDEO_BITRATE_MODE_VBR);
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE, (int32_t)e->p.bitrate);
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_GOP_SIZE, (int32_t)(e->p.fps * 2u));

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4; req.type = RAW_Q; req.memory = V4L2_MEMORY_DMABUF;
    if (xioctl(e->fd, VIDIOC_REQBUFS, &req) != 0 || req.count == 0) {
        say(e, LV_LOG_ERROR, "REQBUFS OUTPUT failed: %s", strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->raw_count = req.count > MAX_BUFS ? MAX_BUFS : req.count;

    memset(&req, 0, sizeof(req));
    req.count = 4; req.type = STREAM_Q; req.memory = V4L2_MEMORY_DMABUF;
    if (xioctl(e->fd, VIDIOC_REQBUFS, &req) != 0 || req.count == 0) {
        say(e, LV_LOG_ERROR, "REQBUFS CAPTURE failed: %s", strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->stream_count = req.count > MAX_BUFS ? MAX_BUFS : req.count;

    for (unsigned i = 0; i < e->raw_count; i++) {
        if (alloc_buf(e, &e->raw[i], e->raw_size) != 0) { lv_close(e); return NULL; }
    }
    for (unsigned i = 0; i < e->stream_count; i++) {
        if (alloc_buf(e, &e->stream[i], e->stream_size) != 0) { lv_close(e); return NULL; }
    }

    int t1 = STREAM_Q, t2 = RAW_Q;
    if (xioctl(e->fd, VIDIOC_STREAMON, &t1) != 0 || xioctl(e->fd, VIDIOC_STREAMON, &t2) != 0) {
        say(e, LV_LOG_ERROR, "STREAMON failed: %s", strerror(errno));
        lv_close(e);
        return NULL;
    }
    e->streaming = 1;

    for (unsigned i = 0; i < e->stream_count; i++) {
        if (qbuf(e, STREAM_Q, i, 0, 0) != 0) { lv_close(e); return NULL; }
    }

    say(e, LV_LOG_INFO, "dodge-venc: hardware H.264 %ux%u (stride=%u scanlines=%u) %u fps %u bps",
        e->p.width, e->p.height, e->stride, e->scanlines, e->p.fps, e->p.bitrate);
    return e;
}

int lv_header(struct lv_enc *e, const uint8_t **data, size_t *size) {
    if (!e || !data || !size) return -EINVAL;
    if (e->header_size == 0) {
        /* Prime hardware encoder with one neutral IDR frame to capture real SPS+PPS */
        int rc = encode_internal(e, 1, NULL, NULL, 0, NULL, NULL);
        if (rc != 0 || e->header_size == 0) return rc ? rc : -EIO;
    }
    *data = e->header;
    *size = e->header_size;
    return 0;
}

int lv_encode(struct lv_enc *e, const struct lv_frame *f,
              uint8_t *out, size_t room, size_t *size, int *key) {
    if (!e || !f || !f->y || !out || !size) return -EINVAL;
    return encode_internal(e, 0, f, out, room, size, key);
}

void lv_close(struct lv_enc *e) {
    if (!e) return;
    if (e->fd >= 0 && e->streaming) {
        int t = RAW_Q; (void)xioctl(e->fd, VIDIOC_STREAMOFF, &t);
        t = STREAM_Q; (void)xioctl(e->fd, VIDIOC_STREAMOFF, &t);
        e->streaming = 0;
    }
    for (unsigned i = 0; i < MAX_BUFS; i++) {
        free_buf(&e->raw[i]);
        free_buf(&e->stream[i]);
    }
    if (e->fd >= 0) close(e->fd);
    if (e->heap_fd >= 0) close(e->heap_fd);
    free(e);
}
