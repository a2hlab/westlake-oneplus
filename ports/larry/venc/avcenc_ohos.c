/* libavcenc_ohos.z.so for the Nord N30: the phone's hardware H.264 encoder behind the
 * interface of OpenHarmony's own encoder library.
 *
 * OpenHarmony's codec service has an H.264 encoder named OH.Media.Codec.Encoder.Video.AVC.
 * Its code (libavc_encoder.z.so, av_codec/services/engine/codec/video/avcencoder) takes
 * care of buffers, surfaces and colour conversion, and leaves the encoding to a library it
 * opens by name, libavcenc_ohos.z.so, through three functions.  That library is not part
 * of the open source tree, so a phone built from it cannot record video.  This is that
 * library for this phone: the three functions, on top of larry_venc.c.
 *
 * What the service does with them (avc_encoder.cpp):
 *  - InitEncoder when encoding starts, ReleaseEncoder when it stops;
 *  - EncodeProcess without a picture (all plane pointers NULL) before the first frame: the
 *    parameter sets are expected back, with a frame type that is neither 1 nor 3.  The
 *    same call comes once more at the end of the stream, and its result is not used;
 *  - EncodeProcess with a picture, always I420: exactly one access unit back, in the
 *    buffer it hands over, with frame type 3 for a key frame and 1 for any other;
 *  - it counts on its own where the key frames fall (every `iperiod` frames, and where it
 *    asked for one), and puts the parameter sets in front of those frames when the
 *    application wants them repeated.  So the same count is kept here, and every one of
 *    those frames is asked from the hardware by name.
 */
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "AvcEnc_Typedef.h"     /* from the OpenHarmony tree, see the build script */
#include "larry_venc.h"

#define EXPORT __attribute__((visibility("default")))
#define TYPE_P 1
#define TYPE_KEY 3
#define TYPE_PARAMETER_SETS 7   /* anything but 1 and 3: the service marks it as codec data */

struct handle {
    struct lv_enc *enc;
    IHW264E_VIDEO_ALG_LOG_FXN log;
    uint32_t channel;
    uint32_t width, height, fps;
    uint32_t iperiod, in_gop;
    uint64_t frames;
};

static void to_service_log(void *ctx, int level, const char *text)
{
    struct handle *h = ctx;
    static char fmt[] = "larry-venc: %s";
    if (!h->log || level == LV_LOG_DEBUG) return;
    h->log(h->channel, level == LV_LOG_ERROR ? IHW264VIDEO_ALG_LOG_ERROR :
           level == LV_LOG_WARN ? IHW264VIDEO_ALG_LOG_WARNING : IHW264VIDEO_ALG_LOG_INFO, (uint8_t *)fmt, text);
}

EXPORT uint32_t InitEncoder(AVC_ENC_HANDLE *phEncoder, AVC_ENC_INIT_PARAM *p)
{
    if (!phEncoder || !p) return EINVAL;
    *phEncoder = NULL;
    struct handle *h = calloc(1, sizeof(*h));
    if (!h) return ENOMEM;
    h->log = p->logFxn;
    h->channel = p->uiChannelID;
    h->width = p->width;
    h->height = p->height;
    h->fps = p->frameRate ? p->frameRate : 30;
    h->iperiod = p->iperiod;
    struct lv_params lp = {
        .width = p->width, .height = p->height, .fps = h->fps, .bitrate = p->bitrate,
        .rc = p->encMode == MODE_CQP ? LV_RC_CQP : p->encMode == MODE_VBR ? LV_RC_VBR : LV_RC_CBR,
        .qp = p->qp,
        .profile = p->profile == PROFILE_HIGH ? LV_PROFILE_HIGH : p->profile == PROFILE_MAIN ? LV_PROFILE_MAIN : LV_PROFILE_BASELINE,
        .level = p->level == 9 ? 11 : p->level,     /* 9 stands for level 1b */
        /* the service's numbers for colour are those of the standard (H.273) */
        .primaries = p->primaries, .transfer = p->transfer, .matrix = p->matrix, .full_range = p->range == 1,
        .log = to_service_log, .log_ctx = h,
    };
    h->enc = lv_open(&lp);
    if (!h->enc) {
        free(h);
        return EIO;
    }
    *phEncoder = h;
    return 0;
}

EXPORT uint32_t EncodeProcess(AVC_ENC_HANDLE hEncoder, AVC_ENC_INARGS *in, AVC_ENC_OUTARGS *out)
{
    struct handle *h = hEncoder;
    if (!h || !h->enc || !in || !out || !out->streamBuf) return EINVAL;
    out->bytes = 0;
    out->isLast = 0;
    if (!in->inputBufs[0]) {
        /* no picture: the parameter sets (and, at the end of the stream, nothing that is used) */
        const uint8_t *data;
        size_t size;
        if (lv_header(h->enc, &data, &size) || size > out->size) return ENOSPC;
        memcpy(out->streamBuf, data, size);
        out->bytes = (uint32_t)size;
        out->encodedFrameType = TYPE_PARAMETER_SETS;
        out->timestamp = 0;
        return 0;
    }
    if (in->width[0] != h->width || in->height[0] != h->height) return EINVAL;
    if (!h->iperiod || h->in_gop == h->iperiod || in->configArgs.idrRequest) h->in_gop = 0;
    struct lv_frame f = {
        .y = in->inputBufs[0], .u = in->inputBufs[1], .v = in->inputBufs[2],
        .y_stride = in->stride[0], .c_stride = in->stride[1],
        .chroma = in->colorFmt == YUV_420SP_UV ? LV_CHROMA_UV : in->colorFmt == YUV_420SP_VU ? LV_CHROMA_VU : LV_CHROMA_PLANAR,
        /* The service's times are the application's, in a unit of its choosing; the encoder
         * only needs an even pace for its rate control.  The real time goes back untouched. */
        .time_us = h->frames * 1000000 / h->fps,
        .key = h->in_gop == 0,
        .bitrate = in->configArgs.bitrate,
    };
    size_t size = 0;
    int key = 0;
    int r = lv_encode(h->enc, &f, out->streamBuf, out->size, &size, &key);
    h->frames++;
    h->in_gop++;
    if (r) return (uint32_t)-r;
    out->bytes = (uint32_t)size;
    out->encodedFrameType = key ? TYPE_KEY : TYPE_P;
    out->timestamp = in->timestamp;
    return 0;
}

EXPORT uint32_t ReleaseEncoder(AVC_ENC_HANDLE hEncoder)
{
    struct handle *h = hEncoder;
    if (!h) return 0;
    lv_close(h->enc);
    free(h);
    return 0;
}
