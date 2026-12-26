/*
 * libavcenc_ohos.z.so for OnePlus 13 (CPH2653 / SM8750 / dodge).
 *
 * Implements OpenHarmony 7.0's av_codec H.264 encoder plugin interface
 * (InitEncoder, EncodeProcess, ReleaseEncoder) on top of SM8750 Iris35
 * hardware encoding (/dev/video33, dodge_venc.c).
 *
 * Struct layouts for TagAvcEncInitParam, TagAvcEncInArgs, and TagAvcEncOutArgs
 * are verified byte-for-byte with _Static_assert against OH 7.0.0.38's
 * /system/lib64/libavc_encoder.z.so.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dodge_venc.h"

#define EXPORT __attribute__((visibility("default")))

#define TYPE_P              1u
#define TYPE_KEY            3u
#define TYPE_PARAMETER_SETS 7u

#define MODE_CBR            0u
#define MODE_VBR            1u
#define MODE_CQP            2u

#define PROFILE_BASELINE    0u
#define PROFILE_MAIN        1u
#define PROFILE_HIGH        2u

#define YUV_420P            0u
#define YUV_420SP_UV        1u
#define YUV_420SP_VU        2u

typedef void (*avc_log_fn)(uint32_t channel, int32_t level, uint8_t *fmt, ...);

struct avc_init_param {
    uint32_t   uiChannelID;
    uint32_t   _pad0;
    avc_log_fn logFxn;
    uint32_t   width;
    uint32_t   height;
    uint32_t   encMode;
    uint32_t   frameRate;
    uint32_t   bitrate;
    uint32_t   qp;
    uint32_t   minQp;
    uint32_t   maxQp;
    uint32_t   iperiod;
    uint32_t   bFrameNum;
    uint8_t    range;
    uint8_t    primaries;
    uint8_t    transfer;
    uint8_t    matrix;
    uint32_t   level;
    uint32_t   profile;
};

struct avc_in_args {
    uint32_t colorFmt;
    uint32_t _pad0;
    int64_t  timestamp;
    uint8_t *inputBufs[4];
    uint32_t stride[4];
    uint32_t width[4];
    uint32_t height[4];
    uint32_t bitrate;
    uint32_t idrRequest;
};

struct avc_out_args {
    uint32_t encodedFrameType;
    uint32_t isLast;
    uint8_t *streamBuf;
    uint32_t size;
    uint32_t bytes;
    int64_t  timestamp;
};

_Static_assert(offsetof(struct avc_init_param, logFxn) == 8, "logFxn offset");
_Static_assert(offsetof(struct avc_init_param, width) == 16, "width offset");
_Static_assert(offsetof(struct avc_init_param, encMode) == 24, "encMode offset");
_Static_assert(offsetof(struct avc_init_param, frameRate) == 28, "frameRate offset");
_Static_assert(offsetof(struct avc_init_param, bitrate) == 32, "bitrate offset");
_Static_assert(offsetof(struct avc_init_param, iperiod) == 48, "iperiod offset");
_Static_assert(offsetof(struct avc_init_param, range) == 56, "range offset");
_Static_assert(offsetof(struct avc_init_param, level) == 60, "level offset");
_Static_assert(offsetof(struct avc_init_param, profile) == 64, "profile offset");

_Static_assert(offsetof(struct avc_in_args, timestamp) == 8, "in.timestamp offset");
_Static_assert(offsetof(struct avc_in_args, inputBufs) == 16, "in.inputBufs offset");
_Static_assert(offsetof(struct avc_in_args, stride) == 48, "in.stride offset");
_Static_assert(offsetof(struct avc_in_args, width) == 64, "in.width offset");
_Static_assert(offsetof(struct avc_in_args, height) == 80, "in.height offset");
_Static_assert(offsetof(struct avc_in_args, bitrate) == 96, "in.bitrate offset");
_Static_assert(offsetof(struct avc_in_args, idrRequest) == 100, "in.idrRequest offset");

_Static_assert(offsetof(struct avc_out_args, encodedFrameType) == 0, "out.encodedFrameType offset");
_Static_assert(offsetof(struct avc_out_args, streamBuf) == 8, "out.streamBuf offset");
_Static_assert(offsetof(struct avc_out_args, size) == 16, "out.size offset");
_Static_assert(offsetof(struct avc_out_args, bytes) == 20, "out.bytes offset");
_Static_assert(offsetof(struct avc_out_args, timestamp) == 24, "out.timestamp offset");

struct handle {
    struct lv_enc *enc;
    avc_log_fn     log;
    uint32_t       channel;
    uint32_t       width, height, fps;
    uint32_t       iperiod, in_gop;
    uint64_t       frames;
};

static void to_service_log(void *ctx, int level, const char *text) {
    struct handle *h = (struct handle *)ctx;
    static char fmt[] = "dodge-venc: %s";
    if (!h || !h->log || level == LV_LOG_DEBUG) return;
    int32_t lvl = (level == LV_LOG_ERROR) ? 0 : (level == LV_LOG_WARN) ? 1 : 2;
    h->log(h->channel, lvl, (uint8_t *)fmt, text);
}

EXPORT uint32_t InitEncoder(void **phEncoder, struct avc_init_param *p) {
    if (!phEncoder || !p) return EINVAL;
    *phEncoder = NULL;
    struct handle *h = (struct handle *)calloc(1, sizeof(*h));
    if (!h) return ENOMEM;
    h->log = p->logFxn;
    h->channel = p->uiChannelID;
    h->width = p->width;
    h->height = p->height;
    h->fps = p->frameRate ? p->frameRate : 30u;
    h->iperiod = p->iperiod;

    struct lv_params lp = {
        .width = p->width,
        .height = p->height,
        .fps = h->fps,
        .bitrate = p->bitrate,
        .rc = (p->encMode == MODE_CQP) ? LV_RC_CQP :
              (p->encMode == MODE_VBR) ? LV_RC_VBR : LV_RC_CBR,
        .qp = p->qp,
        .profile = (p->profile == PROFILE_HIGH) ? LV_PROFILE_HIGH :
                   (p->profile == PROFILE_MAIN) ? LV_PROFILE_MAIN : LV_PROFILE_BASELINE,
        .level = (p->level == 9u) ? 11u : p->level,
        .primaries = p->primaries,
        .transfer = p->transfer,
        .matrix = p->matrix,
        .full_range = (p->range == 1u),
        .log = to_service_log,
        .log_ctx = h,
    };
    h->enc = lv_open(&lp);
    if (!h->enc) {
        free(h);
        return EIO;
    }
    *phEncoder = h;
    return 0;
}

EXPORT uint32_t EncodeProcess(void *hEncoder, struct avc_in_args *in, struct avc_out_args *out) {
    struct handle *h = (struct handle *)hEncoder;
    if (!h || !h->enc || !in || !out || !out->streamBuf) return EINVAL;
    out->bytes = 0;
    out->isLast = 0;

    if (!in->inputBufs[0]) {
        const uint8_t *data = NULL;
        size_t size = 0;
        if (lv_header(h->enc, &data, &size) != 0 || size > out->size) return ENOSPC;
        memcpy(out->streamBuf, data, size);
        out->bytes = (uint32_t)size;
        out->encodedFrameType = TYPE_PARAMETER_SETS;
        out->timestamp = 0;
        return 0;
    }

    if (in->width[0] != h->width || in->height[0] != h->height) return EINVAL;
    if (!h->iperiod || h->in_gop == h->iperiod || in->idrRequest) h->in_gop = 0;

    struct lv_frame f = {
        .y = in->inputBufs[0],
        .u = in->inputBufs[1],
        .v = in->inputBufs[2],
        .y_stride = in->stride[0],
        .c_stride = in->stride[1],
        .chroma = (in->colorFmt == YUV_420SP_UV) ? LV_CHROMA_UV :
                  (in->colorFmt == YUV_420SP_VU) ? LV_CHROMA_VU : LV_CHROMA_PLANAR,
        .time_us = (h->frames + 1ull) * 1000000ull / h->fps,
        .key = (h->in_gop == 0u),
        .bitrate = in->bitrate,
        .turned = 0,
        .copied = NULL,
        .copied_ctx = NULL,
    };

    size_t size = 0;
    int key = 0;
    int rc = lv_encode(h->enc, &f, out->streamBuf, out->size, &size, &key);
    h->frames++;
    h->in_gop++;
    if (rc != 0) return (uint32_t)(-rc);

    out->bytes = (uint32_t)size;
    out->encodedFrameType = key ? TYPE_KEY : TYPE_P;
    out->timestamp = in->timestamp;
    return 0;
}

EXPORT uint32_t ReleaseEncoder(void *hEncoder) {
    struct handle *h = (struct handle *)hEncoder;
    if (!h) return 0;
    lv_close(h->enc);
    free(h);
    return 0;
}
