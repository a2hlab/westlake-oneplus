/* larry_venc: the Nord N30's hardware H.264 encoder, straight from its kernel driver.
 *
 * The phone's video core (Qualcomm "Venus", driver msm_vidc of the 5.4 kernel) is a V4L2
 * device, /dev/video33.  Android reaches it through its Codec2 service; this talks to the
 * driver directly and needs nothing of Android.  One call per frame, one frame out per
 * frame in: the encoder is set up without B frames, so the order never changes.
 */
#ifndef LARRY_VENC_H
#define LARRY_VENC_H
#include <stddef.h>
#include <stdint.h>

enum { LV_RC_VBR, LV_RC_CBR, LV_RC_CQP };
enum { LV_PROFILE_BASELINE, LV_PROFILE_MAIN, LV_PROFILE_HIGH };
enum { LV_CHROMA_PLANAR, LV_CHROMA_UV, LV_CHROMA_VU };   /* I420; NV12; NV21 */
enum { LV_LOG_DEBUG, LV_LOG_INFO, LV_LOG_WARN, LV_LOG_ERROR };

struct lv_params {
    unsigned width, height;     /* of the picture; both even */
    unsigned fps;               /* nominal frames a second */
    unsigned bitrate;           /* bits a second */
    int rc;                     /* LV_RC_* */
    unsigned qp;                /* for LV_RC_CQP */
    int profile;                /* LV_PROFILE_* */
    unsigned level;             /* ten times the level (41 = 4.1); 0: by picture size and rate */
    /* H.273 code points as they go into the stream's colour description; 0: say nothing */
    unsigned primaries, transfer, matrix;
    int full_range;
    void (*log)(void *ctx, int level, const char *text);
    void *log_ctx;
};

struct lv_frame {
    const uint8_t *y, *u, *v;   /* v is not used with LV_CHROMA_UV and LV_CHROMA_VU */
    unsigned y_stride, c_stride;
    int chroma;                 /* LV_CHROMA_* */
    uint64_t time_us;           /* must grow from frame to frame */
    int key;                    /* make this one a key frame (IDR) */
    unsigned bitrate;           /* a new bit rate from this frame on; 0: as it is */
    int turned;                 /* give the picture a half turn on the way in: its last pixel first */
    /* If set: called from lv_encode as soon as the planes have been read, long before the
     * access unit is there.  Not called when lv_encode fails before reading them. */
    void (*copied)(void *ctx);
    void *copied_ctx;
};

struct lv_enc;

/* NULL on failure; the reason has gone to the log. */
struct lv_enc *lv_open(const struct lv_params *p);
/* The parameter sets (SPS and PPS, with start codes), as the encoder wrote them. */
int lv_header(struct lv_enc *e, const uint8_t **data, size_t *size);
/* One frame in, its access unit out (start codes, no parameter sets).  0, or -errno. */
int lv_encode(struct lv_enc *e, const struct lv_frame *f, uint8_t *out, size_t room, size_t *size, int *key);
void lv_close(struct lv_enc *e);

#endif
