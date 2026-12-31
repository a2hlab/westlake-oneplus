/*
 * Minimal libmediandk.so stub for CMF Phone 1 (tetris / MT6878) MediaTek camera HAL.
 * Satisfies HEIF muxer symbol imports in libmtkcam_hwnode*.so without mounting
 * Android's media/i18n APEXes.
 */
#include <sys/types.h>
#include <stddef.h>
#include <stdint.h>

void *AMediaFormat_new(void) { return NULL; }
int AMediaFormat_delete(void *f) { (void)f; return 0; }
void AMediaFormat_setInt32(void *f, const char *k, int32_t v) { (void)f; (void)k; (void)v; }
void AMediaFormat_setString(void *f, const char *k, const char *v) { (void)f; (void)k; (void)v; }
void AMediaFormat_setBuffer(void *f, const char *k, const void *d, size_t s) { (void)f; (void)k; (void)d; (void)s; }
void *AMediaMuxer_new(int fd, int fmt) { (void)fd; (void)fmt; return NULL; }
int AMediaMuxer_delete(void *m) { (void)m; return 0; }
int AMediaMuxer_setOrientationHint(void *m, int deg) { (void)m; (void)deg; return 0; }
ssize_t AMediaMuxer_addTrack(void *m, void *f) { (void)m; (void)f; return -1; }
int AMediaMuxer_start(void *m) { (void)m; return -1; }
int AMediaMuxer_stop(void *m) { (void)m; return 0; }
int AMediaMuxer_writeSampleData(void *m, size_t idx, const uint8_t *d, void *i) {
    (void)m; (void)idx; (void)d; (void)i;
    return -1;
}

const char *AMEDIAFORMAT_KEY_COLOR_RANGE = "color-range";
const char *AMEDIAFORMAT_KEY_COLOR_STANDARD = "color-standard";
const char *AMEDIAFORMAT_KEY_COLOR_TRANSFER = "color-transfer";
const char *AMEDIAFORMAT_KEY_CSD_0 = "csd-0";
const char *AMEDIAFORMAT_KEY_FRAME_RATE = "frame-rate";
const char *AMEDIAFORMAT_KEY_GRID_COLUMNS = "grid-cols";
const char *AMEDIAFORMAT_KEY_GRID_ROWS = "grid-rows";
const char *AMEDIAFORMAT_KEY_HEIGHT = "height";
const char *AMEDIAFORMAT_KEY_IS_DEFAULT = "is-default";
const char *AMEDIAFORMAT_KEY_MIME = "mime";
const char *AMEDIAFORMAT_KEY_TILE_HEIGHT = "tile-height";
const char *AMEDIAFORMAT_KEY_TILE_WIDTH = "tile-width";
const char *AMEDIAFORMAT_KEY_WIDTH = "width";
