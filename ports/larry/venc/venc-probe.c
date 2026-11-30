/* venc-probe: run the hardware encoder on generated pictures, without any of OpenHarmony.
 *
 *   venc-probe WIDTH HEIGHT FRAMES OUT.h264 [FPS [BITRATE [KEY_EVERY [RAW.yuv [MODE]]]]]
 *
 * MODE: letters out of  c (constant bit rate)  q (fixed quantiser 30)  b (baseline profile)
 *       m (main profile)  h (halve the bit rate at the middle frame)  n (NV12 input)
 *       v (NV21 input)  t (the encoder turns the pictures a half turn on the way in);
 *       RAW.yuv may be "-" for none.
 *
 * The pictures are a pattern that moves from frame to frame (nothing from a camera).  With
 * RAW.yuv the same pictures are written as I420, so that a decoder's output can be
 * compared with what went in.  One line per frame: bytes, key or not, milliseconds.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "larry_venc.h"

static void log_line(void *ctx, int level, const char *text)
{
    (void)ctx;
    static const char *names[] = {"debug", "info", "warning", "ERROR"};
    fprintf(stderr, "[%s] %s\n", names[level & 3], text);
}

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* Bars and a gradient that drift, a square that crosses the picture, chroma that turns. */
static void draw(uint8_t *y, uint8_t *u, uint8_t *v, unsigned w, unsigned h, unsigned n)
{
    for (unsigned r = 0; r < h; r++)
        for (unsigned c = 0; c < w; c++)
            y[r * w + c] = (uint8_t)(16 + ((c + 3 * n) / 2 + r / 3 + (((c + 5 * n) / 64 + r / 64) & 1) * 60) % 200);
    unsigned bx = (17 * n) % (w > 96 ? w - 96 : 1), by = (9 * n) % (h > 96 ? h - 96 : 1);
    for (unsigned r = by; r < by + 96 && r < h; r++) memset(y + r * w + bx, 235, bx + 96 <= w ? 96 : w - bx);
    for (unsigned r = 0; r < h / 2; r++)
        for (unsigned c = 0; c < w / 2; c++) {
            u[r * (w / 2) + c] = (uint8_t)(64 + (c * 128 / (w / 2) + 2 * n) % 128);
            v[r * (w / 2) + c] = (uint8_t)(64 + (r * 128 / (h / 2) + 3 * n) % 128);
        }
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: venc-probe WIDTH HEIGHT FRAMES OUT.h264 [FPS [BITRATE [KEY_EVERY [RAW.yuv]]]]\n");
        return 2;
    }
    unsigned w = (unsigned)atoi(argv[1]), h = (unsigned)atoi(argv[2]), frames = (unsigned)atoi(argv[3]);
    unsigned fps = argc > 5 ? (unsigned)atoi(argv[5]) : 30, bitrate = argc > 6 ? (unsigned)atoi(argv[6]) : 4000000;
    unsigned key_every = argc > 7 ? (unsigned)atoi(argv[7]) : 30;
    const char *mode = argc > 9 ? argv[9] : "";
    int want_raw = argc > 8 && strcmp(argv[8], "-");
    FILE *out = fopen(argv[4], "wb"), *raw = want_raw ? fopen(argv[8], "wb") : NULL;
    if (!out || (want_raw && !raw)) {
        perror("output file");
        return 1;
    }
    struct lv_params p = {.width = w, .height = h, .fps = fps, .bitrate = bitrate,
                          .rc = strchr(mode, 'c') ? LV_RC_CBR : strchr(mode, 'q') ? LV_RC_CQP : LV_RC_VBR, .qp = 30,
                          .profile = strchr(mode, 'b') ? LV_PROFILE_BASELINE : strchr(mode, 'm') ? LV_PROFILE_MAIN : LV_PROFILE_HIGH,
                          .primaries = 1, .transfer = 1, .matrix = 1, .log = log_line};
    int chroma = strchr(mode, 'n') ? LV_CHROMA_UV : strchr(mode, 'v') ? LV_CHROMA_VU : LV_CHROMA_PLANAR;
    double t0 = now_ms();
    struct lv_enc *e = lv_open(&p);
    if (!e) return 1;
    double t_open = now_ms() - t0;
    const uint8_t *hdr;
    size_t hdr_size, size, room = (size_t)w * h * 3 / 2 + 4096, total = 0;
    lv_header(e, &hdr, &hdr_size);
    fwrite(hdr, 1, hdr_size, out);
    printf("open: %.0f ms; parameter sets: %zu bytes:", t_open, hdr_size);
    for (size_t i = 0; i < hdr_size; i++) printf(" %02x", hdr[i]);
    printf("\n");
    uint8_t *y = malloc((size_t)w * h), *u = malloc((size_t)w * h / 4), *v = malloc((size_t)w * h / 4), *au = malloc(room);
    uint8_t *uv = malloc((size_t)w * h / 2);
    if (!y || !u || !v || !au || !uv) return 1;
    unsigned keys = 0, wrong = 0;
    size_t first_half = 0;
    double t_sum = 0, t_max = 0, t_late = 0;
    for (unsigned n = 0; n < frames; n++) {
        draw(y, u, v, w, h, n);
        if (raw) {
            fwrite(y, 1, (size_t)w * h, raw);
            fwrite(u, 1, (size_t)w * h / 4, raw);
            fwrite(v, 1, (size_t)w * h / 4, raw);
        }
        struct lv_frame f = {.y = y, .u = u, .v = v, .y_stride = w, .c_stride = w / 2, .chroma = chroma,
                             .time_us = (uint64_t)n * 1000000 / fps, .key = n == 0 || (key_every && n % key_every == 0)};
        if (chroma != LV_CHROMA_PLANAR) {       /* the same picture with its chroma interleaved */
            for (size_t i = 0; i < (size_t)w * h / 4; i++) {
                uv[2 * i] = chroma == LV_CHROMA_UV ? u[i] : v[i];
                uv[2 * i + 1] = chroma == LV_CHROMA_UV ? v[i] : u[i];
            }
            f.u = uv;
            f.v = NULL;
            f.c_stride = w;
        }
        if (strchr(mode, 'h') && n >= frames / 2) f.bitrate = bitrate / 2;
        f.turned = strchr(mode, 't') != NULL;
        if (n == frames / 2) first_half = total;
        int key = 0;
        double t = now_ms();
        int r = lv_encode(e, &f, au, room, &size, &key);
        t = now_ms() - t;
        if (r) {
            fprintf(stderr, "frame %u: %s\n", n, strerror(-r));
            lv_close(e);
            return 1;
        }
        fwrite(au, 1, size, out);
        total += size;
        keys += (unsigned)key;
        wrong += (unsigned)(key != f.key);
        t_sum += t;
        if (n >= frames / 2) t_late += t;
        if (t > t_max) t_max = t;
        if (n < 12 || key || key != f.key) printf("frame %u: %zu bytes%s%s, %.1f ms\n", n, size, key ? ", key" : "", key != f.key ? " (NOT AS ASKED)" : "", t);
    }
    t0 = now_ms();
    lv_close(e);
    fclose(out);
    if (raw) fclose(raw);
    printf("%u frames, %u key (%u not as asked), %zu bytes = %.0f bit/s at %u fps; %.1f ms a frame on average, %.1f at most; close %.0f ms\n",
           frames, keys, wrong, total, frames ? total * 8.0 * fps / frames : 0, fps, frames ? t_sum / frames : 0, t_max, now_ms() - t0);
    if (frames > 1)
        printf("first half %.0f bit/s, second half %.0f bit/s; %.1f ms a frame in the second half\n",
               first_half * 8.0 * fps / (frames / 2), (total - first_half) * 8.0 * fps / (frames - frames / 2),
               t_late / (frames - frames / 2));
    return 0;
}
