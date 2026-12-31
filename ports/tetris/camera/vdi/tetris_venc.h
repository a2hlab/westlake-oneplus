/*
 * Minimal lv_enc interface matching ports/tetris/camera/vdi/encoder.cpp.
 * CMF Phone 1 (tetris) delivers preview YUV and hardware JPEG photos via
 * MediaTek ISP7SP (tetris-camd); hardware H.264 surface-ES video encoding
 * is stubbed out cleanly here.
 */
#ifndef TETRIS_VENC_H
#define TETRIS_VENC_H

#include <stddef.h>
#include <stdint.h>

enum { LV_RC_VBR, LV_RC_CBR, LV_RC_CQP };
enum { LV_PROFILE_BASELINE, LV_PROFILE_MAIN, LV_PROFILE_HIGH };
enum { LV_CHROMA_PLANAR, LV_CHROMA_UV, LV_CHROMA_VU };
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

#endif /* TETRIS_VENC_H */
