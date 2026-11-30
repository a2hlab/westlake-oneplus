#!/usr/bin/env python3
"""Apply the "keep the panel powered" change to a copy of the N30 display composer sources.

  keep_powered.py SRC_DIR OUT_DIR PATCH_FILE

SRC_DIR is display_device/ as built for the phone (after patches 0001-0005). The edited
files go to OUT_DIR (a full copy of SRC_DIR) and a unified diff against the OpenHarmony
tree paths goes to PATCH_FILE. Line endings of each file are kept (the sources use CRLF).
"""
import difflib, shutil, sys
from pathlib import Path

REL = 'device/soc/qualcomm/sdm845/hardware/display/src/display_device'


def edit(text, old, new, count=1):
    if text.count(old) != count:
        raise SystemExit('expected %d match(es), found %d, for:\n%s' % (count, text.count(old), old))
    return text.replace(old, new)


def connector_h(t):
    return edit(t, '''    int32_t SetBrightness(uint32_t level);
''', '''    int32_t SetBrightness(uint32_t level);
    // The panel backlight itself, level 0..255 like SetBrightness, without the cached level of GetBrightness.
    int32_t WriteBacklight(uint32_t level);
    int32_t ReadBacklight(uint32_t &level);
''')


def connector_cpp(t):
    t = edit(t, '''int32_t DrmConnector::SetBrightness(uint32_t level)
{
    DISPLAY_LOGI("set %{public}d", level);
    int32_t brFd = 0;
''', '''int32_t DrmConnector::SetBrightness(uint32_t level)
{
    DISPLAY_LOGI("set %{public}d", level);
    int32_t ret = WriteBacklight(level);
    if (ret == DISPLAY_SUCCESS) {
        mBrightnessLevel = level;
    }
    return ret;
}

int32_t DrmConnector::ReadBacklight(uint32_t &level)
{
    unsigned raw = 0;
    unsigned maxLevel = 0;
    FILE *current = fopen("/sys/class/backlight/panel0-backlight/brightness", "r");
    bool valid = current && fscanf(current, "%u", &raw) == 1;
    if (current) fclose(current);
    FILE *maximum = fopen("/sys/class/backlight/panel0-backlight/max_brightness", "r");
    valid = maximum && fscanf(maximum, "%u", &maxLevel) == 1 && maxLevel > 0 && valid;
    if (maximum) fclose(maximum);
    if (!valid) {
        return DISPLAY_FAILURE;
    }
    constexpr uint32_t hdiMaxBrightness = 255;
    // Rounded up: a lit backlight never reads back as 0.
    uint64_t scaled = (static_cast<uint64_t>(raw) * hdiMaxBrightness + maxLevel - 1) / maxLevel;
    level = scaled > hdiMaxBrightness ? hdiMaxBrightness : static_cast<uint32_t>(scaled);
    return DISPLAY_SUCCESS;
}

int32_t DrmConnector::WriteBacklight(uint32_t level)
{
    int32_t brFd = 0;
''')
    return edit(t, '''    if (written != bytes) return DISPLAY_FAILURE;

    mBrightnessLevel = level;
    return DISPLAY_SUCCESS;
''', '''    if (written != bytes) return DISPLAY_FAILURE;

    return DISPLAY_SUCCESS;
''')


def display_h(t):
    t = edit(t, '''#include <unordered_map>
#include <memory>
''', '''#include <unordered_map>
#include <memory>
#include <mutex>
''')
    return edit(t, '''    int32_t ConvertToDrmPowerState(DispPowerStatus hdiPowerState, uint32_t &drmPowerState);
''', '''    int32_t ConvertToDrmPowerState(DispPowerStatus hdiPowerState, uint32_t &drmPowerState);
    bool KeepPanelPowered() const;
    int32_t SetPanelDark(bool dark);
    std::mutex mPowerMutex;
    bool mPowerStatusSet = false;
    DispPowerStatus mPowerStatus = POWER_STATUS_ON;
    bool mPanelDark = false;        // reported as off, panel still powered, backlight 0
    bool mBacklightPending = false; // a level was set while the panel was dark
    uint32_t mPendingBacklight = 0;
    uint32_t mVisibleBacklight = 0; // last level other than 0
''')


def display_cpp(t):
    t = edit(t, '''#include <sys/ioctl.h>
#include <xf86drm.h>
''', '''#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drm.h>
''')
    t = edit(t, '''using namespace OHOS::HDI::Display::Buffer::V1_0;
DrmDisplay::DrmDisplay(''', '''using namespace OHOS::HDI::Display::Buffer::V1_0;
// The N30's panel (NT36672C, video mode, DSC) shows a picture only in the state the bootloader leaves it in.
// After the kernel has powered it down and initialised it again (DPMS off, then on), the DRM state, the
// backlight and the scan-out buffer are all correct and the glass stays black until the next reboot.
// Until that is understood the panel is never powered down: "display off" switches the backlight off and
// leaves the panel scanning out, and larry-touchd keeps touches away from the system while the backlight is 0.
// To debug the real power path create PANEL_DPMS_FILE: it is checked on every power request.
static const char *PANEL_DPMS_FILE = "/data/local/tmp/larry-panel-dpms";
static constexpr uint32_t MAX_BACKLIGHT = 255;
static constexpr uint32_t DEFAULT_BACKLIGHT = 102;

DrmDisplay::DrmDisplay(''')
    t = edit(t, '''    DISPLAY_CHK_RETURN((status == nullptr), DISPLAY_NULL_PTR, DISPLAY_LOGE("status is nullptr"));
    return ConvertToHdiPowerState(mConnector->GetDpmsState(), *status);
''', '''    DISPLAY_CHK_RETURN((status == nullptr), DISPLAY_NULL_PTR, DISPLAY_LOGE("status is nullptr"));
    std::lock_guard<std::mutex> lock(mPowerMutex);
    if (mPowerStatusSet) {
        *status = mPowerStatus;
        return DISPLAY_SUCCESS;
    }
    return ConvertToHdiPowerState(mConnector->GetDpmsState(), *status);
''')
    t = edit(t, '''    if (ConvertToDrmPowerState(status, dpms) != DISPLAY_SUCCESS) {
        return DISPLAY_PARAM_ERR;
    }
    return mConnector->SetDpmsState(dpms);
}
''', '''    if (ConvertToDrmPowerState(status, dpms) != DISPLAY_SUCCESS) {
        return DISPLAY_PARAM_ERR;
    }
    std::lock_guard<std::mutex> lock(mPowerMutex);
    const bool on = (dpms == DRM_MODE_DPMS_ON);
    const bool keep = KeepPanelPowered();
    int32_t ret = DISPLAY_SUCCESS;
    if (on || keep) {
        // The panel is on or stays on; only the backlight follows the request.
        if (mConnector->GetDpmsState() != DRM_MODE_DPMS_ON) {
            ret = mConnector->SetDpmsState(DRM_MODE_DPMS_ON);
        }
        if (ret == DISPLAY_SUCCESS) {
            ret = SetPanelDark(!on);
        }
    } else {
        ret = mConnector->SetDpmsState(dpms);
    }
    if (ret == DISPLAY_SUCCESS) {
        mPowerStatus = status;
        mPowerStatusSet = true;
    }
    DISPLAY_LOGI("power status %{public}u ret %{public}d: panel %{public}s, backlight %{public}s", status, ret,
        keep ? "kept powered" : "follows dpms", mPanelDark ? "off" : "on");
    return ret;
}

bool DrmDisplay::KeepPanelPowered() const
{
    return access(PANEL_DPMS_FILE, F_OK) != 0;
}

// Called with mPowerMutex held.
int32_t DrmDisplay::SetPanelDark(bool dark)
{
    if (dark == mPanelDark) {
        return DISPLAY_SUCCESS;
    }
    if (dark) {
        uint32_t level = 0;
        if (mVisibleBacklight == 0 && mConnector->ReadBacklight(level) == DISPLAY_SUCCESS) {
            mVisibleBacklight = level;
        }
        int32_t ret = mConnector->WriteBacklight(0);
        DISPLAY_CHK_RETURN((ret != DISPLAY_SUCCESS), ret, DISPLAY_LOGE("can not switch the backlight off"));
        mPanelDark = true;
        mBacklightPending = false;
        return DISPLAY_SUCCESS;
    }
    uint32_t level = 0;
    if (mBacklightPending) {
        level = mPendingBacklight;
    } else {
        mConnector->GetBrightness(level);
    }
    if (level == 0) {
        level = mVisibleBacklight != 0 ? mVisibleBacklight : DEFAULT_BACKLIGHT;
    }
    // Lit again even if this write fails, so that later backlight requests reach the panel.
    mPanelDark = false;
    mBacklightPending = false;
    return mConnector->SetBrightness(level);
}
''')
    t = edit(t, '''    DISPLAY_CHK_RETURN((value == nullptr), DISPLAY_NULL_PTR, DISPLAY_LOGE("value is nullptr"));
    return mConnector->GetBrightness(*value);
}

int32_t DrmDisplay::SetDisplayBacklight(uint32_t value)
{
    return mConnector->SetBrightness(value);
}
''', '''    DISPLAY_CHK_RETURN((value == nullptr), DISPLAY_NULL_PTR, DISPLAY_LOGE("value is nullptr"));
    std::lock_guard<std::mutex> lock(mPowerMutex);
    if (mPanelDark && mBacklightPending) {
        *value = mPendingBacklight;
        return DISPLAY_SUCCESS;
    }
    return mConnector->GetBrightness(*value);
}

int32_t DrmDisplay::SetDisplayBacklight(uint32_t value)
{
    std::lock_guard<std::mutex> lock(mPowerMutex);
    if (value > MAX_BACKLIGHT) {
        return DISPLAY_FAILURE;
    }
    if (value != 0) {
        mVisibleBacklight = value;
    }
    if (mPanelDark) {
        // Applied when the display is switched on again.
        mPendingBacklight = value;
        mBacklightPending = true;
        return DISPLAY_SUCCESS;
    }
    return mConnector->SetBrightness(value);
}
''')
    return t


EDITS = {'drm_connector.h': connector_h, 'drm_connector.cpp': connector_cpp,
         'drm_display.h': display_h, 'drm_display.cpp': display_cpp}


def main():
    src, out, patch = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(src, out)
    diff = b''
    for name in sorted(EDITS):
        orig = (src / name).read_bytes()
        crlf = b'\r\n' in orig
        text = EDITS[name](orig.decode().replace('\r\n', '\n'))
        new = text.replace('\n', '\r\n').encode() if crlf else text.encode()
        (out / name).write_bytes(new)
        path = ('%s/%s' % (REL, name)).encode()
        diff += b''.join(difflib.diff_bytes(difflib.unified_diff, orig.splitlines(True), new.splitlines(True),
                                            b'a/' + path, b'b/' + path))
        print('%-20s %s, %d -> %d bytes' % (name, 'CRLF' if crlf else 'LF', len(orig), len(new)))
    patch.write_bytes(diff)
    print('wrote', patch, len(diff), 'bytes')


if __name__ == '__main__':
    main()
