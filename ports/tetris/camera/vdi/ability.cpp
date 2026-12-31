// See ability.h.
#include "ability.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "camera_device_ability_items.h"
#include "camera_metadata_info.h"
#include "log.h"
#include "metadata_utils.h"

namespace Tetris {

using OHOS::Camera::CameraMetadata;
using OHOS::Camera::MetadataUtils;

namespace {
constexpr int MAX_PREVIEW_WIDTH = 1920;
constexpr int MAX_PREVIEW_HEIGHT = 1440;
constexpr int MIN_PREVIEW_WIDTH = 320;

// Android's numbers for the states the daemon passes on (ANDROID_CONTROL_AF_STATE_* and
// ANDROID_CONTROL_AE_STATE_*, ANDROID_FLASH_STATE_*).
enum { AF_INACTIVE = 0, AF_PASSIVE_SCAN, AF_PASSIVE_FOCUSED, AF_ACTIVE_SCAN, AF_FOCUSED_LOCKED, AF_NOT_FOCUSED_LOCKED, AF_PASSIVE_UNFOCUSED };
enum { AE_INACTIVE = 0, AE_SEARCHING, AE_CONVERGED, AE_LOCKED, AE_FLASH_REQUIRED, AE_PRECAPTURE };
enum { FLASH_UNAVAILABLE = 0, FLASH_CHARGING, FLASH_READY, FLASH_FIRED, FLASH_PARTIAL };

template <typename T> bool Add(CameraMetadata &m, uint32_t tag, const T *data, size_t count)
{
    if (!m.addEntry(tag, data, count)) {
        TETRIS_LOGE("metadata: tag 0x%{public}x not added", tag);
        return false;
    }
    return true;
}

template <typename T> bool Add(CameraMetadata &m, uint32_t tag, const T &value)
{
    return Add(m, tag, &value, 1);
}

bool PreviewSizeOk(const camd_size &s)
{
    return s.width <= MAX_PREVIEW_WIDTH && s.height <= MAX_PREVIEW_HEIGHT && s.width >= MIN_PREVIEW_WIDTH;
}

bool Find(const common_metadata_header_t *m, uint32_t tag, camera_metadata_item_t &item)
{
    return OHOS::Camera::FindCameraMetadataItem(m, tag, &item) == CAM_META_SUCCESS && item.count > 0;
}

int ClampInt(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

uint8_t FocusState(uint8_t af)
{
    switch (af) {
    case AF_PASSIVE_SCAN:
    case AF_ACTIVE_SCAN:
        return OHOS_CAMERA_FOCUS_STATE_SCAN;
    case AF_PASSIVE_FOCUSED:
    case AF_FOCUSED_LOCKED:
        return OHOS_CAMERA_FOCUS_STATE_FOCUSED;
    default:
        return OHOS_CAMERA_FOCUS_STATE_UNFOCUSED;
    }
}

uint8_t ExposureState(uint8_t ae)
{
    return ae == AE_CONVERGED || ae == AE_LOCKED || ae == AE_FLASH_REQUIRED ? OHOS_CAMERA_EXPOSURE_STATE_CONVERGED
                                                                          : OHOS_CAMERA_EXPOSURE_STATE_SCAN;
}

uint8_t FlashState(uint8_t flash)
{
    switch (flash) {
    case FLASH_CHARGING:
        return OHOS_CAMERA_FLASH_STATE_CHARGING;
    case FLASH_READY:
        return OHOS_CAMERA_FLASH_STATE_READY;
    case FLASH_FIRED:
    case FLASH_PARTIAL:
        return OHOS_CAMERA_FLASH_STATE_FLASHING;
    default:
        return OHOS_CAMERA_FLASH_STATE_UNAVAILABLE;
    }
}

uint8_t FocusMode(int32_t focus)
{
    return focus == CAMD_FOCUS_AUTO ? OHOS_CAMERA_FOCUS_MODE_AUTO
        : focus == CAMD_FOCUS_LOCKED ? OHOS_CAMERA_FOCUS_MODE_LOCKED : OHOS_CAMERA_FOCUS_MODE_CONTINUOUS_AUTO;
}

uint8_t FlashMode(int32_t flash)
{
    return flash == CAMD_FLASH_AUTO ? OHOS_CAMERA_FLASH_MODE_AUTO
        : flash == CAMD_FLASH_ALWAYS ? OHOS_CAMERA_FLASH_MODE_OPEN
        : flash == CAMD_FLASH_TORCH ? OHOS_CAMERA_FLASH_MODE_ALWAYS_OPEN : OHOS_CAMERA_FLASH_MODE_CLOSE;
}
}  // namespace

bool IsPreviewSize(const camd_info &info, int width, int height)
{
    for (uint32_t i = 0; i < info.n_yuv && i < CAMD_MAX_SIZES; i++) {
        if (info.yuv[i].width == width && info.yuv[i].height == height) {
            return PreviewSizeOk(info.yuv[i]);
        }
    }
    return false;
}

bool IsPhotoSize(const camd_info &info, int width, int height)
{
    for (uint32_t i = 0; i < info.n_jpeg && i < CAMD_MAX_SIZES; i++) {
        if (info.jpeg[i].width == width && info.jpeg[i].height == height) {
            return true;
        }
    }
    return false;
}

bool BuildAbility(const camd_info &info, std::vector<uint8_t> &out)
{
    auto meta = std::make_shared<CameraMetadata>(48, 8192);
    CameraMetadata &m = *meta;
    bool ok = true;

    // What the camera is.  The fold status has to be there although the phone does not
    // fold: the camera service's listing reads the list of scene modes without checking
    // that the camera has one, and then takes its values from the tag it read before --
    // this one.  Its value, 0, is also the number of the normal mode.
    const uint8_t position = info.facing == CAMD_FACING_FRONT ? OHOS_CAMERA_POSITION_FRONT
        : info.facing == CAMD_FACING_BACK ? OHOS_CAMERA_POSITION_BACK : OHOS_CAMERA_POSITION_OTHER;
    ok &= Add(m, OHOS_ABILITY_CAMERA_POSITION, position);
    ok &= Add<uint8_t>(m, OHOS_ABILITY_CAMERA_TYPE, OHOS_CAMERA_TYPE_UNSPECIFIED);
    ok &= Add<uint8_t>(m, OHOS_ABILITY_CAMERA_CONNECTION_TYPE, OHOS_CAMERA_CONNECTION_TYPE_BUILTIN);
    ok &= Add<uint8_t>(m, OHOS_ABILITY_CAMERA_FOLD_STATUS, OHOS_CAMERA_FOLD_STATUS_NONFOLDABLE);
    // How far the picture has to be turned to stand upright.  The camera service turns the
    // preview itself from this (and mirrors the front camera's), and adds it to the
    // orientation it asks for in a photo.
    ok &= Add<int32_t>(m, OHOS_SENSOR_ORIENTATION, info.orientation);
    if (info.focal_length > 0) {
        ok &= Add<float>(m, OHOS_ABILITY_FOCAL_LENGTH, info.focal_length);
    }
    ok &= Add(m, OHOS_SENSOR_INFO_ACTIVE_ARRAY_SIZE, info.active_array, 4);
    ok &= Add(m, OHOS_SENSOR_INFO_SENSITIVITY_RANGE, info.iso, 2);

    // Streams, as triples of format, width and height.  A JPEG triple is a photo size, any
    // other a preview size -- and, with a frame-rate range below, a video size as well.
    // Previews are offered as RGBA first: that is what the display path of this phone can
    // show.  The two-plane YUV layout (NV21) follows for applications that read the frames.
    std::vector<int32_t> streams;
    for (int32_t format : {OHOS_CAMERA_FORMAT_RGBA_8888, OHOS_CAMERA_FORMAT_YCRCB_420_SP}) {
        for (uint32_t i = 0; i < info.n_yuv && i < CAMD_MAX_SIZES; i++) {
            if (PreviewSizeOk(info.yuv[i])) {
                streams.insert(streams.end(), {format, info.yuv[i].width, info.yuv[i].height});
            }
        }
    }
    for (uint32_t i = 0; i < info.n_jpeg && i < CAMD_MAX_SIZES; i++) {
        streams.insert(streams.end(), {OHOS_CAMERA_FORMAT_JPEG, info.jpeg[i].width, info.jpeg[i].height});
    }
    ok &= Add(m, OHOS_ABILITY_STREAM_AVAILABLE_BASIC_CONFIGURATIONS, streams.data(), streams.size());

    // Frame rates: the camera's ranges that reach 30.  The client library reads this tag in
    // whole pairs and must never find it empty.
    std::vector<int32_t> rates;
    for (uint32_t i = 0; i < info.n_fps && i < CAMD_MAX_FPS; i++) {
        if (info.fps[i][1] == 30) {
            rates.insert(rates.end(), {info.fps[i][0], info.fps[i][1]});
        }
    }
    if (rates.empty() && info.n_fps > 0) {
        rates = {info.fps[0][0], info.fps[0][1]};
    }
    if (!rates.empty()) {
        ok &= Add(m, OHOS_ABILITY_FPS_RANGES, rates.data(), rates.size());
    }

    // Flash for a photo.  The light as a torch outside a camera session cannot be offered:
    // the camera service takes that from a newer driver interface than the stock host
    // service has, so "flash available" (which only means the torch) stays 0.
    std::vector<uint8_t> flash = {OHOS_CAMERA_FLASH_MODE_CLOSE};
    if (info.has_flash) {
        flash.insert(flash.end(), {OHOS_CAMERA_FLASH_MODE_OPEN, OHOS_CAMERA_FLASH_MODE_AUTO, OHOS_CAMERA_FLASH_MODE_ALWAYS_OPEN});
    }
    ok &= Add(m, OHOS_ABILITY_FLASH_MODES, flash.data(), flash.size());
    ok &= Add<uint8_t>(m, OHOS_ABILITY_FLASH_AVAILABLE, OHOS_CAMERA_FLASH_FALSE);

    // Focus: only a lens that moves has modes.
    if (info.min_focus_distance > 0) {
        const uint8_t focus[] = {OHOS_CAMERA_FOCUS_MODE_CONTINUOUS_AUTO, OHOS_CAMERA_FOCUS_MODE_AUTO, OHOS_CAMERA_FOCUS_MODE_LOCKED};
        ok &= Add(m, OHOS_ABILITY_FOCUS_MODES, focus, 3);
    }

    // Exposure is automatic; an application can shift it and name a point to meter.
    const uint8_t exposure[] = {OHOS_CAMERA_EXPOSURE_MODE_CONTINUOUS_AUTO, OHOS_CAMERA_EXPOSURE_MODE_AUTO};
    ok &= Add(m, OHOS_ABILITY_EXPOSURE_MODES, exposure, 2);
    // The range is in EV, the step a fraction of one; the client multiplies an
    // application's EV value by steps-per-EV, which gives the camera's own step count.
    if (info.exposure_comp_step[0] > 0 && info.exposure_comp_step[1] > 0 && info.exposure_comp[1] > info.exposure_comp[0]) {
        const int32_t num = info.exposure_comp_step[0], den = info.exposure_comp_step[1];
        const int32_t range[2] = {info.exposure_comp[0] * num / den, info.exposure_comp[1] * num / den};
        const camera_rational_t step = {num, den};
        ok &= Add(m, OHOS_ABILITY_AE_COMPENSATION_RANGE, range, 2);
        ok &= Add(m, OHOS_ABILITY_AE_COMPENSATION_STEP, step);
    }

    // Zoom: the range as such, and in hundredths for each scene mode the client asks about
    // (normal 0, photo 1, video 2).
    const float top = info.max_zoom >= 1 ? info.max_zoom : 1;
    const float zoom[2] = {1.0f, top};
    ok &= Add(m, OHOS_ABILITY_ZOOM_RATIO_RANGE, zoom, 2);
    const int32_t hundredths = static_cast<int32_t>(std::lround(top * 100));
    const int32_t caps[9] = {0, 100, hundredths, 1, 100, hundredths, 2, 100, hundredths};
    ok &= Add(m, OHOS_ABILITY_SCENE_ZOOM_CAP, caps, 9);

    ok &= Add<uint8_t>(m, OHOS_ABILITY_VIDEO_STABILIZATION_MODES, OHOS_CAMERA_VIDEO_STABILIZATION_OFF);
    return ok && MetadataUtils::ConvertMetadataToVec(meta, out) && !out.empty();
}

bool ReadSettings(const std::vector<uint8_t> &blob, const camd_info &info, bool fromApp, camd_controls &controls,
                  StillSettings *still, bool *changed)
{
    if (blob.empty()) {
        return false;
    }
    std::shared_ptr<CameraMetadata> meta;
    MetadataUtils::ConvertVecToMetadata(blob, meta);
    if (meta == nullptr || meta->get() == nullptr) {
        return false;
    }
    const common_metadata_header_t *m = meta->get();
    const camd_controls before = controls;
    camera_metadata_item_t item;
    bool refocus = false;

    if (Find(m, OHOS_CONTROL_ZOOM_RATIO, item)) {
        const float top = info.max_zoom >= 1 ? info.max_zoom : 1;
        const float z = item.data.f[0];
        controls.zoom = !(z >= 1) ? 1 : z > top ? top : z;
    }
    if (Find(m, OHOS_CONTROL_FLASH_MODE, item)) {
        const uint8_t mode = item.data.u8[0];
        controls.flash = !info.has_flash ? CAMD_FLASH_OFF
            : mode == OHOS_CAMERA_FLASH_MODE_OPEN ? CAMD_FLASH_ALWAYS
            : mode == OHOS_CAMERA_FLASH_MODE_AUTO ? CAMD_FLASH_AUTO
            : mode == OHOS_CAMERA_FLASH_MODE_ALWAYS_OPEN ? CAMD_FLASH_TORCH : CAMD_FLASH_OFF;
    }
    if (Find(m, OHOS_CONTROL_FOCUS_MODE, item) && info.min_focus_distance > 0) {
        const uint8_t mode = item.data.u8[0];
        controls.focus = mode == OHOS_CAMERA_FOCUS_MODE_AUTO ? CAMD_FOCUS_AUTO
            : mode == OHOS_CAMERA_FOCUS_MODE_CONTINUOUS_AUTO ? CAMD_FOCUS_CONTINUOUS : CAMD_FOCUS_LOCKED;
        refocus = controls.focus == CAMD_FOCUS_AUTO;
    }
    // A point to focus on and to meter, 0..1 across and down the picture as the sensor
    // delivers it (the client has already mirrored the front camera's).  The daemon knows
    // one point for both.
    for (uint32_t tag : {OHOS_CONTROL_AF_REGIONS, OHOS_CONTROL_AE_REGIONS}) {
        if (OHOS::Camera::FindCameraMetadataItem(m, tag, &item) == CAM_META_SUCCESS && item.count >= 2) {
            const float x = item.data.f[0], y = item.data.f[1];
            if (x >= 0 && x <= 1 && y >= 0 && y <= 1) {
                controls.has_point = 1;
                controls.point[0] = x;
                controls.point[1] = y;
                refocus |= tag == OHOS_CONTROL_AF_REGIONS && controls.focus == CAMD_FOCUS_AUTO;
            }
            break;
        }
    }
    if (Find(m, OHOS_CONTROL_AE_EXPOSURE_COMPENSATION, item)) {
        controls.exposure_comp = ClampInt(item.data.i32[0], info.exposure_comp[0], info.exposure_comp[1]);
    }
    if (OHOS::Camera::FindCameraMetadataItem(m, OHOS_CONTROL_FPS_RANGES, &item) == CAM_META_SUCCESS && item.count >= 2) {
        // only a range the camera has; anything else is left to the camera
        controls.fps[0] = controls.fps[1] = 0;
        for (uint32_t i = 0; i < info.n_fps && i < CAMD_MAX_FPS; i++) {
            if (info.fps[i][0] == item.data.i32[0] && info.fps[i][1] == item.data.i32[1]) {
                controls.fps[0] = info.fps[i][0];
                controls.fps[1] = info.fps[i][1];
            }
        }
    }
    if (fromApp && refocus) {
        controls.focus_trigger++;
    }

    if (still != nullptr) {
        if (Find(m, OHOS_JPEG_QUALITY, item)) {
            const uint8_t level = item.data.u8[0];
            still->quality = level == OHOS_CAMERA_JPEG_LEVEL_LOW ? 70 : level == OHOS_CAMERA_JPEG_LEVEL_MIDDLE ? 85 : 95;
        }
        if (Find(m, OHOS_PHOTO_COMPRESSION_QUALITY, item) && item.data.i32[0] >= 1 && item.data.i32[0] <= 100) {
            still->quality = item.data.i32[0];
        }
        if (Find(m, OHOS_JPEG_ORIENTATION, item)) {
            const int32_t turn = ((item.data.i32[0] % 360) + 360) % 360;
            still->orientation = turn / 90 * 90;
        }
    }
    if (changed != nullptr) {
        *changed = before.zoom != controls.zoom || before.flash != controls.flash || before.focus != controls.focus ||
            before.focus_trigger != controls.focus_trigger || before.has_point != controls.has_point ||
            before.point[0] != controls.point[0] || before.point[1] != controls.point[1] ||
            before.exposure_comp != controls.exposure_comp || before.fps[0] != controls.fps[0] || before.fps[1] != controls.fps[1];
    }
    return true;
}

bool ResultDiffers(const camd_result &a, const camd_result &b)
{
    const uint32_t states = CAMD_HAS_AF | CAMD_HAS_AE | CAMD_HAS_FLASH;
    if ((a.valid & states) != (b.valid & states)) {
        return true;
    }
    return ((a.valid & CAMD_HAS_AF) && FocusState(a.af_state) != FocusState(b.af_state)) ||
        ((a.valid & CAMD_HAS_AE) && ExposureState(a.ae_state) != ExposureState(b.ae_state)) ||
        ((a.valid & CAMD_HAS_FLASH) && FlashState(a.flash_state) != FlashState(b.flash_state));
}

bool BuildResult(const camd_result &result, const camd_controls &controls, std::vector<uint8_t> &out)
{
    auto meta = std::make_shared<CameraMetadata>(12, 256);
    CameraMetadata &m = *meta;
    bool ok = true;
    if (result.valid & CAMD_HAS_AF) {
        ok &= Add<uint8_t>(m, OHOS_CONTROL_FOCUS_STATE, FocusState(result.af_state));
        ok &= Add<uint8_t>(m, OHOS_CONTROL_FOCUS_MODE, FocusMode(controls.focus));
    }
    if (result.valid & CAMD_HAS_AE) {
        ok &= Add<uint8_t>(m, OHOS_CONTROL_EXPOSURE_STATE, ExposureState(result.ae_state));
    }
    if (result.valid & CAMD_HAS_FLASH) {
        ok &= Add<uint8_t>(m, OHOS_CONTROL_FLASH_STATE, FlashState(result.flash_state));
        ok &= Add<uint8_t>(m, OHOS_CONTROL_FLASH_MODE, FlashMode(controls.flash));
    }
    if (result.valid & CAMD_HAS_EXPOSURE) {
        ok &= Add<int32_t>(m, OHOS_STATUS_ISO_VALUE, result.iso);
    }
    return ok && MetadataUtils::ConvertMetadataToVec(meta, out) && !out.empty();
}

}  // namespace Tetris
