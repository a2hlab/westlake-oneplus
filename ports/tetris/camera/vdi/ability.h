/*
 * Between the camera daemon's plain structures and OpenHarmony's camera metadata: what a
 * camera can do (its "ability"), the settings an application sends, and the results that
 * go back with the frames.
 */
#ifndef TETRIS_CAMERA_ABILITY_H
#define TETRIS_CAMERA_ABILITY_H

#include <cstdint>
#include <vector>

#include "camd_proto.h"

namespace Tetris {

// The preview sizes offered to applications: the camera's own, up to 1920 x 1440.  Larger
// ones are left to the photo stream; every preview frame is converted and copied.
bool IsPreviewSize(const camd_info &info, int width, int height);
bool IsPhotoSize(const camd_info &info, int width, int height);

// The ability of a camera, as the bytes that travel to the camera service.
bool BuildAbility(const camd_info &info, std::vector<uint8_t> &out);

// What a photo request says about the picture file.
struct StillSettings {
    int quality = 95;       // JPEG quality, 1..100
    int orientation = 0;    // degrees to turn the picture clockwise
};

// Reads the tags the daemon can act on out of a settings blob; everything else in it is
// ignored (the camera service often sends the whole ability along).  Returns false when
// the blob cannot be read.
//   fromApp: the blob is a change made by the application (UpdateSettings); only then
//            does a focus setting start a new focus run.
//   changed: set when the controls differ afterwards.
bool ReadSettings(const std::vector<uint8_t> &blob, const camd_info &info, bool fromApp, camd_controls &controls,
                  StillSettings *still, bool *changed);

// What the camera reported with a frame, as OpenHarmony result tags.
bool BuildResult(const camd_result &result, const camd_controls &controls, std::vector<uint8_t> &out);

// True when the two results would give different tags.
bool ResultDiffers(const camd_result &a, const camd_result &b);

}  // namespace Tetris

#endif
