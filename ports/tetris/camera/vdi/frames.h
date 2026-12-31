/*
 * Copying a camera frame into an OpenHarmony buffer.
 *
 * The camera daemon delivers frames as two planes: brightness, then one pair of colour
 * values for every 2 x 2 pixels (NV21 or NV12, full range, as in a JPEG).  OpenHarmony asks
 * for one of a few layouts; these routines write each of them.
 *
 * A frame can be given a half turn on the way (SourceFrame::turned): its last pixel is
 * written first.  That is for a camera whose sensor sits the other way up than the phone's
 * camera library says (device.cpp).
 */
#ifndef TETRIS_CAMERA_FRAMES_H
#define TETRIS_CAMERA_FRAMES_H

#include <cstddef>
#include <cstdint>

namespace Tetris {

struct SourceFrame {
    const uint8_t *y;           // height rows of width bytes, yStride apart
    const uint8_t *c;           // height / 2 rows of width / 2 pairs, cStride apart
    uint32_t yStride, cStride;
    bool crFirst;               // each pair is Cr, Cb (NV21); otherwise Cb, Cr (NV12)
    int width, height;          // both even
    bool turned = false;        // write the picture a half turn round
};

// Two planes, pairs of colour values after the brightness.  crFirst: as in SourceFrame.
void ToSemiPlanar(const SourceFrame &src, uint8_t *y, uint32_t yStride, uint8_t *c, uint32_t cStride, bool crFirst);

// Three planes; each colour plane is width / 2 x height / 2.
void ToPlanar(const SourceFrame &src, uint8_t *y, uint32_t yStride, uint8_t *cb, uint8_t *cr, uint32_t cStride);

// Four bytes a pixel: red, green, blue, 255 -- or blue, green, red, 255 with blueFirst.
void ToRgba(const SourceFrame &src, uint8_t *out, uint32_t stride, bool blueFirst);

// True when the frame carries no picture at all: every brightness sample tested is 0.
// The camera delivers a few such frames when it starts.
bool IsBlank(const SourceFrame &src);

}  // namespace Tetris

#endif
