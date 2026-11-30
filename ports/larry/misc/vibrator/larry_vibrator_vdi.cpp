/*
 * Vibrator for the OnePlus Nord N30 5G (larry) under OpenHarmony 7.0.
 *
 * OH's vibrator HDI service (libvibrator_interface_service_2.0.z.so, loaded by
 * libvibrator_driver.z.so in the HDF host "vibrator_host") does no hardware access itself:
 * it loads a "VDI" library from /vendor/lib64 and forwards every call to it.  It tries
 * libhdi_product_vibrator_impl.z.so first, then libhdi_vibrator_impl.z.so.  The second one
 * normally comes from drivers/peripheral/vibrator/hdi_impl and talks to OH's in-kernel HDF
 * vibrator driver ("hdf_misc_vibrator"), which this phone's kernel does not have.  This file
 * is built as libhdi_vibrator_impl.z.so in its place and drives the kernel's own driver
 * (drivers/leds/leds-qpnp-vibrator-ldo.c, CONFIG_LEDS_QPNP_VIBRATOR_LDO) through
 * /sys/class/leds/vibrator:
 *
 *   duration   write: length in ms of the next activation; the driver takes 35..15000
 *              read:  ms left of the running activation
 *   activate   write 1: motor on for `duration` ms (a kernel timer switches it off)
 *              write 0: motor off now
 *   state      read: 1 while the motor is on
 *
 * What the hardware can do: on and off.  On this phone the motor is switched by a GPIO
 * (device tree qcom,vib-type = 1); the driver's vmax_mv file is accepted and ignored, so
 * there is no amplitude, and there is no frequency or waveform control either.
 *
 *   StartOnce(ms), Stop            real
 *   Start(effect), StartByIntensity  the preset names of OH's vibrator API are played as
 *                                  ONE pulse of a fixed length (table below); intensity is
 *                                  ignored
 *   IsVibratorRunning              real (sysfs state)
 *   EnableVibratorModulation, EnableCompositeEffect, PlayHapticPattern,
 *   PlayPatternBySessionId, PlayPackageBySession       HDF_ERR_NOT_SUPPORT
 *   GetHapticCapacity              no HD haptics, no preset mapping, no time sequences
 *
 * Two properties of the kernel driver shape the code:
 *   - it limits one activation to 15 s: longer requests are re-armed here before the
 *     kernel timer runs out (writing activate=1 again restarts the timer, the motor stays
 *     on);
 *   - while its timer runs AND the last value written to duration was the minimum (35 ms,
 *     which anything smaller becomes), it ignores every write to activate, 1 and 0 alike
 *     (OPLUS change in qpnp_vib_store_activate).  Writing a short duration while a long
 *     vibration runs would therefore make that vibration unstoppable; ArmLocked() stops
 *     the motor before it writes such a duration.  What remains: a stop, or another
 *     minimum-length pulse, that arrives during a minimum-length pulse is ignored by the
 *     kernel (the pulse ends by itself within 35 ms).
 */
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <pthread.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

#include <hdf_base.h>
#include "ivibrator_interface_vdi.h"
#include "vibrator_uhdf_log.h"

#define HDF_LOG_TAG larry_vibrator

namespace OHOS {
namespace HDI {
namespace Vibrator {
namespace V1_1 {
namespace {
#ifndef LARRY_VIBRATOR_SYSFS_DIR    /* tests/vdi_harness.cpp builds this file against named pipes */
#define LARRY_VIBRATOR_SYSFS_DIR "/sys/class/leds/vibrator/"
#endif
constexpr const char *SYSFS_DIR = LARRY_VIBRATOR_SYSFS_DIR;
constexpr uint32_t KERNEL_MIN_MS = 35;       // QPNP_VIB_MIN_PLAY_MS
constexpr uint32_t KERNEL_MAX_MS = 15000;    // QPNP_VIB_MAX_PLAY_MS
constexpr uint64_t REARM_MARGIN_MS = 1000;   // re-arm this long before the kernel timer ends
constexpr int32_t START_UP_TIME_MS = 20;     // OH's default; not measured on this motor

/* Preset names of OH's vibrator API (vibrator_agent_type.h, @ohos.vibrator) and the names the
 * reference HAL knows, with the lengths OH itself uses for them where it has no hardware
 * (miscdevice compatible_connection.cpp, drivers/peripheral/vibrator/hal).  One pulse each. */
struct Preset {
    const char *name;
    uint32_t ms;
};
const Preset PRESETS[] = {
    {"haptic.clock.timer", 2000},
    {"haptic.default.effect", 804},
    {"haptic.fail", 60},
    {"haptic.charging", 100},
    {"haptic.calib.charge", 100},
    {"haptic.threshold", 42},
    {"haptic.common.threshold", 42},
    {"haptic.slide", 35},
    {"haptic.slide.light", 35},
    {"haptic.long_press.light", 80},
    {"haptic.long_press.medium", 80},
    {"haptic.long_press.heavy", 80},
    {"haptic.long_press_light", 80},
    {"haptic.long_press_medium", 80},
    {"haptic.long_press_heavy", 80},
    {"haptic.effect.hard", 50},
    {"haptic.effect.soft", 35},
    {"haptic.effect.sharp", 35},
    {"haptic.notice.success", 139},
    {"haptic.notice.fail", 277},
    {"haptic.notice.warning", 2200},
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

uint64_t NowMs()
{
    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

bool WriteAttr(const char *attr, uint32_t value)
{
    char path[64];
    char text[16];
    if (snprintf(path, sizeof(path), "%s%s", SYSFS_DIR, attr) < 0) {
        return false;
    }
    int len = snprintf(text, sizeof(text), "%u", value);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        HDF_LOGE("open %{public}s: %{public}s (uid %{public}d)", path, strerror(errno), static_cast<int>(getuid()));
        return false;
    }
    ssize_t done = write(fd, text, static_cast<size_t>(len));
    int err = errno;
    close(fd);
    if (done != len) {
        HDF_LOGE("write %{public}s to %{public}s: %{public}s", text, path, strerror(err));
        return false;
    }
    return true;
}

bool ReadAttr(const char *attr, long &value)
{
    char path[64];
    char text[24] = {0};
    if (snprintf(path, sizeof(path), "%s%s", SYSFS_DIR, attr) < 0) {
        return false;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        HDF_LOGE("open %{public}s: %{public}s", path, strerror(errno));
        return false;
    }
    ssize_t done = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (done <= 0) {
        return false;
    }
    value = strtol(text, nullptr, 10);
    return true;
}

bool Usable()
{
    char path[64];
    for (const char *attr : {"activate", "duration"}) {
        if (snprintf(path, sizeof(path), "%s%s", SYSFS_DIR, attr) < 0 || access(path, W_OK) != 0) {
            HDF_LOGE("%{public}s is not writable for uid %{public}d: %{public}s", path,
                static_cast<int>(getuid()), strerror(errno));
            return false;
        }
    }
    return true;
}
} // namespace

class LarryVibrator : public IVibratorInterfaceVdi {
public:
    LarryVibrator() = default;
    ~LarryVibrator() override = default;

    int32_t Init() override
    {
        /* Not fatal when the files cannot be written (init has not set their owner): a host
         * without its service would only be restarted over and over.  GetVibratorInfo then
         * reports no vibrator, and asks again the next time. */
        HDF_LOGI("N30 sysfs vibrator at %{public}s, usable: %{public}d", SYSFS_DIR, Usable() ? 1 : 0);
        return HDF_SUCCESS;
    }

    int32_t StartOnce(uint32_t duration) override
    {
        if (duration == 0) {
            return HDF_ERR_INVALID_PARAM;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        HDF_LOGI("StartOnce %{public}u ms", duration);
        return PulseLocked(duration);
    }

    int32_t Start(const std::string &effectType) override
    {
        const Preset *preset = FindPreset(effectType);
        if (preset == nullptr) {
            HDF_LOGE("Start: no preset %{public}s", effectType.c_str());
            return HDF_ERR_NOT_SUPPORT;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        HDF_LOGI("Start %{public}s: one pulse of %{public}u ms", preset->name, preset->ms);
        return PulseLocked(preset->ms);
    }

    int32_t StartByIntensity(const std::string &effectType, uint16_t intensity) override
    {
        if (intensity == 0) {
            return HDF_SUCCESS;
        }
        return Start(effectType);    /* on/off motor: every intensity above 0 is "on" */
    }

    int32_t Stop(HdfVibratorModeVdi mode) override
    {
        if (mode != VDI_VIBRATOR_MODE_ONCE && mode != VDI_VIBRATOR_MODE_PRESET && mode != VDI_VIBRATOR_MODE_HDHAPTIC) {
            return HDF_ERR_INVALID_PARAM;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        HDF_LOGI("Stop (mode %{public}d)", static_cast<int>(mode));
        endMs_ = 0;
        armedUntilMs_ = 0;
        return WriteAttr("activate", 0) ? HDF_SUCCESS : HDF_ERR_IO;
    }

    int32_t GetVibratorInfo(std::vector<HdfVibratorInfoVdi> &vibratorInfo) override
    {
        if (!Usable()) {
            return HDF_SUCCESS;     /* empty list: no vibrator */
        }
        HdfVibratorInfoVdi info = {};
        info.isSupportIntensity = false;
        info.isSupportFrequency = false;
        info.deviceId = -1;         /* the service fills in its defaults for these four */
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
        HDF_LOGE("EnableVibratorModulation(%{public}u ms, intensity %{public}u, frequency %{public}d): "
            "the motor is on/off only", duration, intensity, frequency);
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t EnableCompositeEffect(const HdfCompositeEffectVdi &effect) override
    {
        HDF_LOGE("EnableCompositeEffect (type %{public}d, %{public}zu parts): not supported", effect.type,
            effect.effects.size());
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t GetEffectInfo(const std::string &effectType, HdfEffectInfoVdi &effectInfo) override
    {
        const Preset *preset = FindPreset(effectType);
        effectInfo.isSupportEffect = (preset != nullptr);
        effectInfo.duration = (preset != nullptr) ? static_cast<int32_t>(preset->ms) : 0;
        return HDF_SUCCESS;
    }

    int32_t IsVibratorRunning(bool &state) override
    {
        long on = 0;
        if (!ReadAttr("state", on)) {
            state = false;
            return HDF_ERR_IO;
        }
        state = (on != 0);
        return HDF_SUCCESS;
    }

    int32_t PlayHapticPattern(const HapticPaketVdi &pkg) override
    {
        HDF_LOGE("PlayHapticPattern (%{public}d events): not supported", pkg.eventNum);
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t GetHapticCapacity(HapticCapacityVdi &hapticCapacity) override
    {
        hapticCapacity = {};
        hapticCapacity.isSupportHdHaptic = false;
        hapticCapacity.isSupportPresetMapping = false;
        hapticCapacity.isSupportTimeDelay = false;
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
        info.clear();               /* no waveform library */
        return HDF_SUCCESS;
    }

    /* The session calls reach the VDI in the same form whichever library was loaded. */
    int32_t PlayPatternBySessionId(const DeviceVibratorInfo &deviceVibratorInfo, uint32_t sessionId,
        const HapticPaketVdi &hapticPaketVdi) override
    {
        (void)deviceVibratorInfo;
        (void)hapticPaketVdi;
        HDF_LOGE("PlayPatternBySessionId (session %{public}u): not supported", sessionId);
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t PlayPackageBySession(const DeviceVibratorInfo &deviceVibratorInfo, uint32_t sessionId,
        const VibratorPackageVdi &vibratorPackageVdi) override
    {
        (void)deviceVibratorInfo;
        (void)vibratorPackageVdi;
        HDF_LOGE("PlayPackageBySession (session %{public}u): not supported", sessionId);
        return HDF_ERR_NOT_SUPPORT;
    }

    int32_t StopVibrateBySessionId(const DeviceVibratorInfo &deviceVibratorInfo, uint32_t sessionId) override
    {
        (void)deviceVibratorInfo;
        HDF_LOGE("StopVibrateBySessionId (session %{public}u): not supported", sessionId);
        return HDF_ERR_NOT_SUPPORT;
    }

private:
    /* mutex_ held.  Start the kernel's timer: motor on for `ms` (the kernel makes it 35..15000)
     * from now, whether it was on or off. */
    bool ArmLocked(uint32_t ms)
    {
        if (ms <= KERNEL_MIN_MS) {
            /* See the top of the file: with duration at its minimum the driver ignores activate
             * for as long as its timer runs.  End the running activation first; it would go on
             * to its own end otherwise, and could not be stopped. */
            WriteAttr("activate", 0);
        }
        return WriteAttr("duration", ms) && WriteAttr("activate", 1);
    }

    /* mutex_ held.  Motor on for `ms` from now, replacing whatever was running. */
    int32_t PulseLocked(uint32_t ms)
    {
        uint32_t chunk = (ms > KERNEL_MAX_MS) ? KERNEL_MAX_MS : ms;
        if (!ArmLocked(chunk)) {
            endMs_ = 0;
            armedUntilMs_ = 0;
            return HDF_ERR_IO;
        }
        uint64_t now = NowMs();
        endMs_ = now + ms;
        armedUntilMs_ = now + chunk;
        if (ms > KERNEL_MAX_MS) {
            if (!rearmStarted_) {
                pthread_t thread;
                if (pthread_create(&thread, nullptr, RearmEntry, this) == 0) {
                    pthread_detach(thread);
                    rearmStarted_ = true;
                } else {
                    HDF_LOGE("no re-arm thread: this vibration ends after %{public}u ms", KERNEL_MAX_MS);
                }
            }
            wake_.notify_all();
        }
        return HDF_SUCCESS;
    }

    static void *RearmEntry(void *self)
    {
        pthread_setname_np(pthread_self(), "vib_rearm");
        static_cast<LarryVibrator *>(self)->RearmLoop();
        return nullptr;
    }

    /* Keeps a vibration longer than the kernel's 15 s going: shortly before the kernel timer
     * ends, start it again for the rest. */
    void RearmLoop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            if (endMs_ == 0 || armedUntilMs_ >= endMs_) {
                wake_.wait(lock);
                continue;
            }
            uint64_t now = NowMs();
            uint64_t due = armedUntilMs_ - REARM_MARGIN_MS;
            if (now < due) {
                wake_.wait_for(lock, std::chrono::milliseconds(due - now));
                continue;           /* Stop or a new start may have changed everything */
            }
            if (now >= endMs_) {
                endMs_ = 0;
                continue;
            }
            uint64_t rest = endMs_ - now;
            uint32_t chunk = (rest > KERNEL_MAX_MS) ? KERNEL_MAX_MS : static_cast<uint32_t>(rest);
            if (!ArmLocked(chunk)) {
                endMs_ = 0;
                continue;
            }
            armedUntilMs_ = now + chunk;
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    uint64_t endMs_ = 0;            /* CLOCK_MONOTONIC ms at which the vibration ends; 0: none */
    uint64_t armedUntilMs_ = 0;     /* ... at which the kernel's own timer ends */
    bool rearmStarted_ = false;
};

static int32_t CreateVibratorVdiInstance(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    struct VdiWrapperVibrator *wrapper = reinterpret_cast<VdiWrapperVibrator *>(vdiBase);
    wrapper->vibratorModule = new (std::nothrow) LarryVibrator();
    return (wrapper->vibratorModule != nullptr) ? HDF_SUCCESS : HDF_FAILURE;
}

static int32_t DestroyVibratorVdiInstance(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    struct VdiWrapperVibrator *wrapper = reinterpret_cast<VdiWrapperVibrator *>(vdiBase);
    /* The re-arm thread, once started, uses the object for the life of the process, and the
     * service closes the VDI only when the host exits: the object is left alone. */
    wrapper->vibratorModule = nullptr;
    return HDF_SUCCESS;
}

static struct VdiWrapperVibrator g_vibratorVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "vibrator_service",
        .CreateVdiInstance = CreateVibratorVdiInstance,
        .DestoryVdiInstance = DestroyVibratorVdiInstance,
    },
    .vibratorModule = nullptr,
};

extern "C" HDF_VDI_INIT(g_vibratorVdi);
} // namespace V1_1
} // namespace Vibrator
} // namespace HDI
} // namespace OHOS
