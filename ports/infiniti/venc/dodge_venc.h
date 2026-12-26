/*
 * dodge_venc: OnePlus 13 (SM8750 / Iris35) hardware H.264 encoder over
 * Linux 6.6 msm_video.ko (/dev/video33) and /dev/dma_heap/qcom,system.
 *
 * Uses the same lv_* interface shape as ports/larry/venc/larry_venc.h so both
 * libavcenc_ohos.z.so (for av_codec_service) and camera_host's H.264 recorder
 * surface share one hardware encoder implementation.
 */
#ifndef DODGE_VENC_H
#define DODGE_VENC_H

#include <stddef.h>
#include <stdint.h>

enum { LV_RC_VBR, LV_RC_CBR, LV_RC_CQP };
enum { LV_PROFILE_BASELINE, LV_PROFILE_MAIN, LV_PROFILE_HIGH };
enum { LV_CHROMA_PLANAR, LV_CHROMA_UV, LV_CHROMA_VU }; /* I420; NV12; NV21 */
enum { LV_LOG_DEBUG, LV_LOG_INFO, LV_LOG_WARN, LV_LOG_ERROR };

struct lv_params {
    unsigned width, height;
    unsigned fps;
    unsigned bitrate;
    int      rc;
    unsigned qp;
    int      profile;
    unsigned level;
    unsigned primaries, transfer, matrix;
    int      full_range;
    void (*log)(void *ctx, int level, const char *text);
    void    *log_ctx;
};

struct lv_frame {
    const uint8_t *y, *u, *v;
    unsigned       y_stride, c_stride;
    int            chroma;
    uint64_t       time_us;
    int            key;
    unsigned       bitrate;
    int            turned;
    void (*copied)(void *ctx);
    void          *copied_ctx;
};

struct lv_enc;

struct lv_enc *lv_open(const struct lv_params *p);
int lv_header(struct lv_enc *e, const uint8_t **data, size_t *size);
int lv_encode(struct lv_enc *e, const struct lv_frame *f,
              uint8_t *out, size_t room, size_t *size, int *key);
void lv_close(struct lv_enc *e);

#endif /* DODGE_VENC_H */
