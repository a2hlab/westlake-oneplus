// SPDX-License-Identifier: Apache-2.0
/*
 * libhdi_vibrator_impl.z.so for CMF Phone 1 ("tetris", Nothing LRA at /sys/class/leds/vibrator_nt/).
 *
 * Drives the ICS/Nothing haptic LRA via sysfs (gain, duration, activate, state) with a gentle
 * default gain so system feedback and test pulses remain soft and crisp.
 */
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <string>
#include <unistd.h>
#include <vector>

#include <hdf_base.h>
#include "ivibrator_interface_vdi.h"
#include "vibrator_uhdf_log.h"

#define HDF_LOG_TAG tetris_vibrator

namespace OHOS {
namespace HDI {
namespace Vibrator {
namespace V1_1 {
namespace {

constexpr const char *SYSFS_DIR = "/sys/class/leds/vibrator_nt/";
constexpr uint32_t MAX_MS = 10000;
constexpr uint32_t GENTLE_GAIN_HEX = 0x28; /* ~31% of max gain (0x7f) */
constexpr uint32_t MAX_GAIN_HEX = 0x50;    /* cap at ~63% for gentle feedback */
constexpr int32_t START_UP_TIME_MS = 15;

struct Preset {
    const char *name;
    uint32_t ms;
};

const Preset PRESETS[] = {
    {"haptic.clock.timer", 500},
    {"haptic.default.effect", 80},
    {"haptic.fail", 50},
    {"haptic.charging", 60},
    {"haptic.calib.charge", 60},
    {"haptic.threshold", 25},
    {"haptic.common.threshold", 25},
    {"haptic.slide", 15},
    {"haptic.slide.light", 15},
    {"haptic.long_press.light", 35},
    {"haptic.long_press.medium", 45},
    {"haptic.long_press.heavy", 60},
    {"haptic.long_press_light", 35},
    {"haptic.long_press_medium", 45},
    {"haptic.long_press_heavy", 60},
    {"haptic.effect.hard", 40},
    {"haptic.effect.soft", 20},
    {"haptic.effect.sharp", 20},
    {"haptic.notice.success", 60},
    {"haptic.notice.fail", 90},
    {"haptic.notice.warning", 120},
};

const Preset *FindPreset(const std::string &name)
{
    for (const Preset &p : PRESETS) {
        if (name == p.name) {
            return &p;
        }
    }
    return nullptr;
}

bool WriteText(const char *attr, const char *text)
{
    char path[96];
    if (snprintf(path, sizeof(path), "%s%s", SYSFS_DIR, attr) < 0) {
        return false;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        HDF_LOGE("open %{public}s failed: %{public}s", path, strerror(errno));
        return false;
    }
    size_t len = strlen(text);
    ssize_t done = write(fd, text, len);
    close(fd);
    return done == static_cast<ssize_t>(len);
}

bool WriteDec(const char *attr, uint32_t value)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "%u", value);
    return WriteText(attr, buf);
}

bool WriteHex(const char *attr, uint32_t value)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "%x", value);
    return WriteText(attr, buf);
}

bool ReadState(bool &running)
{
    char path[96];
    snprintf(path, sizeof(path), "%sstate", SYSFS_DIR);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[32] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    running = (strstr(buf, "1") != nullptr);
    return true;
}

bool Usable()
{
    char path[96];
    for (const char *attr : {"activate", "duration"}) {
        snprintf(path, sizeof(path), "%s%s", SYSFS_DIR, attr);
        if (access(path, W_OK) != 0) {
            return false;
        }
    }
    return true;
}

class TetrisVibrator : public IVibratorInterfaceVdi {
public:
    int32_t Init() override
    {
        HDF_LOGI("CMF Phone 1 LRA vibrator at %{public}s, usable=%{public}d", SYSFS_DIR, Usable() ? 1 : 0);
        return HDF_SUCCESS;
    }

    int32_t StartOnce(uint32_t duration) override
    {
        if (duration == 0) {
            return HDF_ERR_INVALID_PARAM;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return PulseLocked(duration, GENTLE_GAIN_HEX);
    }

    int32_t Start(const std::string &effectType) override
    {
        const Preset *p = FindPreset(effectType);
        if (p == nullptr) {
            return HDF_ERR_NOT_SUPPORT;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return PulseLocked(p->ms, GENTLE_GAIN_HEX);
    }

    int32_t StartByIntensity(const std::string &effectType, uint16_t intensity) override
    {
        if (intensity == 0) {
            return HDF_SUCCESS;
        }
        const Preset *p = FindPreset(effectType);
        if (p == nullptr) {
            return HDF_ERR_NOT_SUPPORT;
        }
        uint32_t gain = 0x18 + (static_cast<uint32_t>(intensity > 100 ? 100 : intensity) * (MAX_GAIN_HEX - 0x18)) / 100;
        std::lock_guard<std::mutex> lock(mutex_);
        return PulseLocked(p->ms, gain);
    }

    int32_t Stop(HdfVibratorModeVdi mode) override
    {
        if (mode != VDI_VIBRATOR_MODE_ONCE && mode != VDI_VIBRATOR_MODE_PRESET && mode != VDI_VIBRATOR_MODE_HDHAPTIC) {
            return HDF_ERR_INVALID_PARAM;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return WriteDec("activate", 0) ? HDF_SUCCESS : HDF_ERR_IO;
    }

    int32_t GetVibratorInfo(std::vector<HdfVibratorInfoVdi> &vibratorInfo) override
    {
        if (!Usable()) {
            return HDF_SUCCESS;
        }
        HdfVibratorInfoVdi info = {};
        info.isSupportIntensity = true;
        info.isSupportFrequency = false;
        info.intensityMaxValue = 100;
        info.intensityMinValue = 1;
        info.deviceId = -1;
        info.vibratorId = 1;
        info.position = 0;
        info.isLocal = 1;
        vibratorInfo.push_back(info);
        return HDF_SUCCESS;
    }

    int32_t GetDeviceVibratorInfo(std::vector<HdfVibratorInfoVdi> &vibratorInfo) override
    {
        return GetVibratorInfo(vibratorInfo);
    }

    int32_t EnableVibratorModulation(uint32_t duration, uint16_t intensity, int16_t frequency) override
    {
        (void)frequency;
        if (duration == 0) {
            return HDF_ERR_INVALID_PARAM;
        }
        uint32_t gain = 0x18 + (static_cast<uint32_t>(intensity > 100 ? 100 : intensity) * (MAX_GAIN_HEX - 0x18)) / 100;
        std::lock_guard<std::mutex> lock(mutex_);
        return PulseLocked(duration, gain);
    }

    int32_t EnableCompositeEffect(const HdfCompositeEffectVdi &effect) override
    {
        (void)effect;
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t GetEffectInfo(const std::string &effectType, HdfEffectInfoVdi &effectInfo) override
    {
        const Preset *p = FindPreset(effectType);
        effectInfo.isSupportEffect = (p != nullptr);
        effectInfo.duration = (p != nullptr) ? static_cast<int32_t>(p->ms) : 0;
        return HDF_SUCCESS;
    }

    int32_t IsVibratorRunning(bool &state) override
    {
        if (!ReadState(state)) {
            state = false;
            return HDF_ERR_IO;
        }
        return HDF_SUCCESS;
    }

    int32_t PlayHapticPattern(const HapticPaketVdi &pkg) override
    {
        (void)pkg;
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t GetHapticCapacity(HapticCapacityVdi &hapticCapacity) override
    {
        hapticCapacity = {};
        return HDF_SUCCESS;
    }

    int32_t GetHapticStartUpTime(int32_t mode, int32_t &startUpTime) override
    {
        (void)mode;
        startUpTime = START_UP_TIME_MS;
        return HDF_SUCCESS;
    }

    int32_t GetAllWaveInfo(int32_t vibratorId, std::vector<HdfWaveInformation> &info) override
    {
        (void)vibratorId;
        info.clear();
        return HDF_SUCCESS;
    }

    int32_t PlayPatternBySessionId(const DeviceVibratorInfo &info, uint32_t sessionId,
        const HapticPaketVdi &pkg) override
    {
        (void)info; (void)sessionId; (void)pkg;
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t PlayPackageBySession(const DeviceVibratorInfo &info, uint32_t sessionId,
        const VibratorPackageVdi &pkg) override
    {
        (void)info; (void)sessionId; (void)pkg;
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t StopVibrateBySessionId(const DeviceVibratorInfo &info, uint32_t sessionId) override
    {
        (void)info; (void)sessionId;
        return HDF_ERR_NOT_SUPPORT;
    }

private:
    int32_t PulseLocked(uint32_t ms, uint32_t gainHex)
    {
        if (ms > MAX_MS) {
            ms = MAX_MS;
        }
        (void)WriteHex("gain", gainHex);
        if (!WriteDec("duration", ms) || !WriteDec("activate", 1)) {
            return HDF_ERR_IO;
        }
        return HDF_SUCCESS;
    }

    std::mutex mutex_;
};

int32_t CreateVibratorVdiInstance(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    auto *w = reinterpret_cast<struct VdiWrapperVibrator *>(vdiBase);
    w->vibratorModule = new (std::nothrow) TetrisVibrator();
    return w->vibratorModule != nullptr ? HDF_SUCCESS : HDF_FAILURE;
}

int32_t DestroyVibratorVdiInstance(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    auto *w = reinterpret_cast<struct VdiWrapperVibrator *>(vdiBase);
    delete static_cast<TetrisVibrator *>(w->vibratorModule);
    w->vibratorModule = nullptr;
    return HDF_SUCCESS;
}

struct VdiWrapperVibrator g_tetrisVibratorVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "vibrator_service",
        .CreateVdiInstance = CreateVibratorVdiInstance,
        .DestoryVdiInstance = DestroyVibratorVdiInstance,
    },
    .vibratorModule = nullptr,
};

} // namespace

extern "C" HDF_VDI_INIT(g_tetrisVibratorVdi);

} // namespace V1_1
} // namespace Vibrator
} // namespace HDI
} // namespace OHOS
