/*
 * Stub video encoder for CMF Phone 1 (tetris) camera VDI parity.
 * Photo and YUV preview streams run through MediaTek ISP7SP directly;
 * H.264 surface-ES video encoding returns -ENOSYS gracefully.
 */
#include "tetris_venc.h"
#include <errno.h>

struct lv_enc *lv_open(const struct lv_params *p)
{
    (void)p;
    return NULL;
}

int lv_header(struct lv_enc *e, const uint8_t **data, size_t *size)
{
    (void)e;
    (void)data;
    (void)size;
    return -ENOSYS;
}

int lv_encode(struct lv_enc *e, const struct lv_frame *f,
              uint8_t *out, size_t room, size_t *size, int *key)
{
    (void)e;
    (void)out;
    (void)room;
    (void)size;
    (void)key;
    if (f && f->copied) {
        f->copied(f->copied_ctx);
    }
    return -ENOSYS;
}

void lv_close(struct lv_enc *e)
{
    (void)e;
}
