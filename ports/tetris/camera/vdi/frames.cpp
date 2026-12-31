// See frames.h.
#include "frames.h"

#include <arm_neon.h>
#include <cstring>

namespace Tetris {

namespace {

// The 16 bytes in the opposite order.
inline uint8x16_t Reversed(uint8x16_t v)
{
    v = vrev64q_u8(v);
    return vextq_u8(v, v, 8);
}

// out[i] = in[n - 1 - i]
void CopyReversed(uint8_t *out, const uint8_t *in, int n)
{
    int x = 0;
    for (; x + 16 <= n; x += 16) {
        vst1q_u8(out + n - 16 - x, Reversed(vld1q_u8(in + x)));
    }
    for (; x < n; x++) {
        out[n - 1 - x] = in[x];
    }
}

// The brightness plane, a half turn round.
void TurnedPlane(const SourceFrame &src, uint8_t *y, uint32_t yStride)
{
    for (int row = 0; row < src.height; row++) {
        CopyReversed(y + static_cast<size_t>(src.height - 1 - row) * yStride, src.y + static_cast<size_t>(row) * src.yStride,
                     src.width);
    }
}

}  // namespace

void ToSemiPlanar(const SourceFrame &src, uint8_t *y, uint32_t yStride, uint8_t *c, uint32_t cStride, bool crFirst)
{
    const int pairs = src.width / 2;
    if (src.turned) {       // the pairs in the opposite order, each pair's two values in the order asked for
        TurnedPlane(src, y, yStride);
        const int a = crFirst == src.crFirst ? 0 : 1;
        for (int row = 0; row < src.height / 2; row++) {
            const uint8_t *in = src.c + static_cast<size_t>(row) * src.cStride;
            uint8_t *out = c + static_cast<size_t>(src.height / 2 - 1 - row) * cStride;
            int x = 0;
            for (; x + 16 <= pairs; x += 16) {
                const uint8x16x2_t pair = vld2q_u8(in + 2 * x);
                uint8x16x2_t turned;
                turned.val[0] = Reversed(pair.val[a]);
                turned.val[1] = Reversed(pair.val[1 - a]);
                vst2q_u8(out + 2 * (pairs - 16 - x), turned);
            }
            for (; x < pairs; x++) {
                out[2 * (pairs - 1 - x)] = in[2 * x + a];
                out[2 * (pairs - 1 - x) + 1] = in[2 * x + 1 - a];
            }
        }
        return;
    }
    for (int row = 0; row < src.height; row++) {
        memcpy(y + static_cast<size_t>(row) * yStride, src.y + static_cast<size_t>(row) * src.yStride, static_cast<size_t>(src.width));
    }
    for (int row = 0; row < src.height / 2; row++) {
        const uint8_t *in = src.c + static_cast<size_t>(row) * src.cStride;
        uint8_t *out = c + static_cast<size_t>(row) * cStride;
        if (crFirst == src.crFirst) {
            memcpy(out, in, static_cast<size_t>(pairs) * 2);
            continue;
        }
        int x = 0;
        for (; x + 16 <= pairs; x += 16) {      // the other order: swap the two bytes of every pair
            uint8x16x2_t pair = vld2q_u8(in + 2 * x);
            uint8x16_t first = pair.val[0];
            pair.val[0] = pair.val[1];
            pair.val[1] = first;
            vst2q_u8(out + 2 * x, pair);
        }
        for (; x < pairs; x++) {
            out[2 * x] = in[2 * x + 1];
            out[2 * x + 1] = in[2 * x];
        }
    }
}

void ToPlanar(const SourceFrame &src, uint8_t *y, uint32_t yStride, uint8_t *cb, uint8_t *cr, uint32_t cStride)
{
    const int pairs = src.width / 2;
    if (src.turned) {
        TurnedPlane(src, y, yStride);
        for (int row = 0; row < src.height / 2; row++) {
            const uint8_t *in = src.c + static_cast<size_t>(row) * src.cStride;
            const size_t to = static_cast<size_t>(src.height / 2 - 1 - row) * cStride;
            uint8_t *first = (src.crFirst ? cr : cb) + to;
            uint8_t *second = (src.crFirst ? cb : cr) + to;
            int x = 0;
            for (; x + 16 <= pairs; x += 16) {
                const uint8x16x2_t pair = vld2q_u8(in + 2 * x);
                vst1q_u8(first + pairs - 16 - x, Reversed(pair.val[0]));
                vst1q_u8(second + pairs - 16 - x, Reversed(pair.val[1]));
            }
            for (; x < pairs; x++) {
                first[pairs - 1 - x] = in[2 * x];
                second[pairs - 1 - x] = in[2 * x + 1];
            }
        }
        return;
    }
    for (int row = 0; row < src.height; row++) {
        memcpy(y + static_cast<size_t>(row) * yStride, src.y + static_cast<size_t>(row) * src.yStride, static_cast<size_t>(src.width));
    }
    for (int row = 0; row < src.height / 2; row++) {
        const uint8_t *in = src.c + static_cast<size_t>(row) * src.cStride;
        uint8_t *first = (src.crFirst ? cr : cb) + static_cast<size_t>(row) * cStride;
        uint8_t *second = (src.crFirst ? cb : cr) + static_cast<size_t>(row) * cStride;
        int x = 0;
        for (; x + 16 <= pairs; x += 16) {
            uint8x16x2_t pair = vld2q_u8(in + 2 * x);
            vst1q_u8(first + x, pair.val[0]);
            vst1q_u8(second + x, pair.val[1]);
        }
        for (; x < pairs; x++) {
            first[x] = in[2 * x];
            second[x] = in[2 * x + 1];
        }
    }
}

static inline uint8_t Clamp(int v)
{
    return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
}

// The JPEG (full-range BT.601) conversion, in 1/64ths:
//   R = Y + 1.402 (Cr - 128)    G = Y - 0.344 (Cb - 128) - 0.714 (Cr - 128)    B = Y + 1.772 (Cb - 128)
void ToRgba(const SourceFrame &src, uint8_t *out, uint32_t stride, bool blueFirst)
{
    const uint8x8_t mid = vdup_n_u8(128);
    const uint8x16_t opaque = vdupq_n_u8(255);
    for (int row = 0; row < src.height; row++) {
        const uint8_t *yin = src.y + static_cast<size_t>(row) * src.yStride;
        const uint8_t *cin = src.c + static_cast<size_t>(row / 2) * src.cStride;
        // turned: the rows from the last to the first, and each row from its end
        uint8_t *o = out + static_cast<size_t>(src.turned ? src.height - 1 - row : row) * stride;
        int x = 0;
        for (; x + 16 <= src.width; x += 16) {
            uint8x16_t yy = vld1q_u8(yin + x);
            uint8x8x2_t pair = vld2_u8(cin + x);
            int16x8_t v = vreinterpretq_s16_u16(vsubl_u8(pair.val[src.crFirst ? 0 : 1], mid));
            int16x8_t u = vreinterpretq_s16_u16(vsubl_u8(pair.val[src.crFirst ? 1 : 0], mid));
            int16x8_t r = vmulq_n_s16(v, 90);
            int16x8_t g = vmlaq_n_s16(vmulq_n_s16(u, -22), v, -46);
            int16x8_t b = vmulq_n_s16(u, 113);
            int16x8_t yLo = vreinterpretq_s16_u16(vshll_n_u8(vget_low_u8(yy), 6));
            int16x8_t yHi = vreinterpretq_s16_u16(vshll_n_u8(vget_high_u8(yy), 6));
            // every colour value serves two pixels next to each other
            uint8x16_t red = vcombine_u8(vqrshrun_n_s16(vaddq_s16(yLo, vzip1q_s16(r, r)), 6),
                                         vqrshrun_n_s16(vaddq_s16(yHi, vzip2q_s16(r, r)), 6));
            uint8x16_t green = vcombine_u8(vqrshrun_n_s16(vaddq_s16(yLo, vzip1q_s16(g, g)), 6),
                                           vqrshrun_n_s16(vaddq_s16(yHi, vzip2q_s16(g, g)), 6));
            uint8x16_t blue = vcombine_u8(vqrshrun_n_s16(vaddq_s16(yLo, vzip1q_s16(b, b)), 6),
                                          vqrshrun_n_s16(vaddq_s16(yHi, vzip2q_s16(b, b)), 6));
            uint8x16x4_t px;
            px.val[3] = opaque;
            if (src.turned) {
                px.val[0] = Reversed(blueFirst ? blue : red);
                px.val[1] = Reversed(green);
                px.val[2] = Reversed(blueFirst ? red : blue);
                vst4q_u8(o + 4 * static_cast<size_t>(src.width - 16 - x), px);
            } else {
                px.val[0] = blueFirst ? blue : red;
                px.val[1] = green;
                px.val[2] = blueFirst ? red : blue;
                vst4q_u8(o + 4 * static_cast<size_t>(x), px);
            }
        }
        for (; x < src.width; x++) {
            int yv = yin[x] * 64 + 32;
            int v = cin[(x & ~1) + (src.crFirst ? 0 : 1)] - 128, u = cin[(x & ~1) + (src.crFirst ? 1 : 0)] - 128;
            uint8_t red = Clamp((yv + 90 * v) >> 6), green = Clamp((yv - 22 * u - 46 * v) >> 6), blue = Clamp((yv + 113 * u) >> 6);
            uint8_t *p = o + 4 * static_cast<size_t>(src.turned ? src.width - 1 - x : x);
            p[0] = blueFirst ? blue : red;
            p[1] = green;
            p[2] = blueFirst ? red : blue;
            p[3] = 255;
        }
    }
}

bool IsBlank(const SourceFrame &src)
{
    // 16 rows spread over the picture, every 8th pixel of each
    for (int k = 0; k < 16; k++) {
        const uint8_t *row = src.y + static_cast<size_t>((2 * k + 1) * src.height / 32) * src.yStride;
        for (int x = 0; x < src.width; x += 8) {
            if (row[x]) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace Tetris
