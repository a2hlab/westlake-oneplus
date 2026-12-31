// SPDX-License-Identifier: Apache-2.0
/*
 * libhdi_sensor_impl.z.so for CMF Phone 1 ("tetris", MediaTek MT6878 SCP /dev/hf_manager).
 *
 * Talks directly to the MediaTek high-frequency sensor manager (/dev/hf_manager from
 * hf_manager.ko + sensorhub.ko on the MT6878 SCP) with no Android daemon dependency.
 */
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "isensor_interface_vdi.h"
#include "sensor_uhdf_log.h"

#define HDF_LOG_TAG tetris_sensor

namespace OHOS {
namespace HDI {
namespace Sensor {
namespace V1_1 {
namespace {

constexpr const char *HF_DEV = "/dev/hf_manager";
constexpr unsigned long HF_IOCTL_REGISTER_STATUS = 0xc0446101UL;
constexpr unsigned long HF_IOCTL_SENSOR_INFO     = 0xc0446106UL;
constexpr unsigned long HF_IOCTL_READY_STATUS    = 0xc0446108UL;

constexpr uint8_t HF_ACTION_DISABLE = 0;
constexpr uint8_t HF_ACTION_ENABLE  = 1;

constexpr int32_t MODE_REALTIME  = 1;
constexpr int32_t MODE_ON_CHANGE = 2;
constexpr int64_t MS = 1000000LL;
constexpr int64_t DEFAULT_SAMPLING_NS = 200 * MS;

struct __attribute__((packed)) HfIoctlPkt {
    uint8_t sensorType;
    uint8_t pad[3];
    uint8_t data[64];
};

struct __attribute__((packed)) HfCmd {
    uint8_t sensorType;
    uint8_t action;
    uint8_t downSample;
    uint8_t length;
    int64_t delay;
    int64_t latency;
    uint8_t data[32];
};

struct __attribute__((packed)) HfEvent {
    int64_t timestamp;
    uint8_t sensorType;
    uint8_t accuracy;
    uint8_t action;
    uint8_t reserved;
    int32_t word[16];
};

static_assert(sizeof(HfIoctlPkt) == 68, "HfIoctlPkt ABI mismatch");
static_assert(sizeof(HfCmd) == 52, "HfCmd ABI mismatch");
static_assert(sizeof(HfEvent) == 76, "HfEvent ABI mismatch");

struct SensorMap {
    int32_t ohType;
    uint8_t hfType;
    int32_t numValues;
    int32_t mode;
    const char *name;
    float maxRange;
    float accuracy;
    float power;
    int64_t minDelay;
    int64_t maxDelay;
};

/* Maps standard OpenHarmony sensor types to MT6878 SCP hf_manager sensor types. */
const SensorMap SENSOR_TABLE[] = {
    {HDF_SENSOR_TYPE_ACCELEROMETER,               1,  3, MODE_REALTIME,  "icm4n607_acc",    78.4532f,    0.0024f, 0.15f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_MAGNETIC_FIELD,              2,  3, MODE_REALTIME,  "qmc6308_mag",     4912.0f,     0.15f,   0.90f, 10 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_ORIENTATION,                 3,  3, MODE_REALTIME,  "orientation",     360.0f,      0.1f,    1.60f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GYROSCOPE,                   4,  3, MODE_REALTIME,  "icm4n607_gyro",   34.9066f,    0.0011f, 0.55f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_AMBIENT_LIGHT,               5,  3, MODE_ON_CHANGE, "sip3510_als",     65535.0f,    1.0f,    0.10f,  0,      0},
    {HDF_SENSOR_TYPE_PROXIMITY,                   8,  1, MODE_ON_CHANGE, "sip3510_ps",      5.0f,        5.0f,    0.10f,  0,      0},
    {HDF_SENSOR_TYPE_GRAVITY,                     9,  3, MODE_REALTIME,  "gravity",         9.80665f,    0.0024f, 0.70f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_LINEAR_ACCELERATION,        10,  3, MODE_REALTIME,  "linear_acc",      78.4532f,    0.0024f, 0.70f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_ROTATION_VECTOR,            11,  4, MODE_REALTIME,  "rot_vec",         1.0f,        0.0001f, 1.60f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED,14,  6, MODE_REALTIME,  "uncali_mag",      4912.0f,     0.15f,   0.90f, 10 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR,       15,  4, MODE_REALTIME,  "game_rotvec",     1.0f,        0.0001f, 0.70f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED,     16,  6, MODE_REALTIME,  "uncali_gyro",     34.9066f,    0.0011f, 0.55f,  5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_PEDOMETER_DETECTION,        18,  1, MODE_ON_CHANGE, "step_detect",     1.0f,        1.0f,    0.15f,  0,      0},
    {HDF_SENSOR_TYPE_PEDOMETER,                  19,  1, MODE_ON_CHANGE, "step_count",      4294967296.f,1.0f,    0.15f,  0,      0},
    {HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR,20,  4, MODE_REALTIME,  "geo_rotvec",      1.0f,        0.0001f, 1.10f, 10 * MS, 1000 * MS},
};
constexpr int SENSOR_COUNT = static_cast<int>(sizeof(SENSOR_TABLE) / sizeof(SENSOR_TABLE[0]));

struct Reading {
    int32_t ohType;
    int32_t mode;
    int64_t timestamp;
    int32_t n;
    float v[6];
};

class TetrisSensorVdi : public ISensorInterfaceVdi {
public:
    TetrisSensorVdi()
    {
        for (int i = 0; i < SENSOR_COUNT; i++) {
            registered_[i] = false;
            enabled_[i] = false;
            gain_[i] = 1.0f;
            samplingNs_[i] = DEFAULT_SAMPLING_NS;
            lastNs_[i] = 0;
        }
    }

    ~TetrisSensorVdi() override
    {
        stop_ = true;
        if (worker_.joinable()) {
            worker_.join();
        }
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
    }

    int32_t Init() override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        EnsureOpenLocked();
        if (!worker_.joinable()) {
            worker_ = std::thread([this] { Run(); });
        }
        return HDF_SUCCESS;
    }

    int32_t GetAllSensorInfo(std::vector<HdfSensorInformationVdi> &info) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        EnsureOpenLocked();
        for (int i = 0; i < SENSOR_COUNT; i++) {
            if (probed_ && !registered_[i]) {
                continue;
            }
            const SensorMap &d = SENSOR_TABLE[i];
            HdfSensorInformationVdi one;
            one.sensorName = sensorName_[i].empty() ? d.name : sensorName_[i];
            one.vendorName = sensorVendor_[i].empty() ? "MediaTek SCP (tetris)" : sensorVendor_[i];
            one.firmwareVersion = "1.0";
            one.hardwareVersion = "1.0";
            one.sensorTypeId = d.ohType;
            one.sensorId = d.ohType;
            one.sensorHandle.deviceId = DEFAULT_DEVICE_ID;
            one.sensorHandle.sensorType = d.ohType;
            one.sensorHandle.sensorId = DEFAULT_SENSOR_ID;
            one.sensorHandle.location = DEFAULT_LOCATION;
            one.maxRange = d.maxRange;
            one.accuracy = d.accuracy;
            one.power = d.power;
            one.minDelay = d.minDelay;
            one.maxDelay = d.maxDelay;
            one.fifoMaxEventCount = 0;
            one.reserved = 0;
            info.push_back(one);
        }
        HDF_LOGI("GetAllSensorInfo: %{public}zu sensors (probed=%{public}d)", info.size(), probed_ ? 1 : 0);
        return HDF_SUCCESS;
    }

    int32_t Enable(int32_t sensorId) override { return SetEnabled(sensorId, true); }
    int32_t Disable(int32_t sensorId) override { return SetEnabled(sensorId, false); }

    int32_t SetBatch(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval) override
    {
        (void)reportInterval;
        std::lock_guard<std::mutex> lock(mutex_);
        int idx = FindByOhType(sensorId);
        if (idx < 0) {
            return HDF_ERR_NOT_SUPPORT;
        }
        int64_t ns = samplingInterval > 0 ? samplingInterval : DEFAULT_SAMPLING_NS;
        if (SENSOR_TABLE[idx].minDelay > 0 && ns < SENSOR_TABLE[idx].minDelay) {
            ns = SENSOR_TABLE[idx].minDelay;
        }
        samplingNs_[idx] = ns;
        if (enabled_[idx]) {
            SendCmdLocked(idx, true);
        }
        return HDF_SUCCESS;
    }

    int32_t SetSaBatch(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval) override
    {
        (void)samplingInterval;
        (void)reportInterval;
        return FindByOhType(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
    }

    int32_t SetMode(int32_t sensorId, int32_t mode) override
    {
        (void)mode;
        return FindByOhType(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
    }

    int32_t SetOption(int32_t sensorId, uint32_t option) override
    {
        (void)option;
        return FindByOhType(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
    }

    int32_t Register(int32_t groupId, const sptr<ISensorCallbackVdi> &callbackObj) override
    {
        if (groupId != HDF_TRADITIONAL_SENSOR_TYPE || callbackObj == nullptr) {
            return HDF_ERR_INVALID_PARAM;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (std::find(callbacks_.begin(), callbacks_.end(), callbackObj) == callbacks_.end()) {
            callbacks_.push_back(callbackObj);
        }
        return HDF_SUCCESS;
    }

    int32_t Unregister(int32_t groupId, const sptr<ISensorCallbackVdi> &callbackObj) override
    {
        if (groupId != HDF_TRADITIONAL_SENSOR_TYPE || callbackObj == nullptr) {
            return HDF_ERR_INVALID_PARAM;
        }
        sptr<IRemoteObject> remote = callbackObj->HandleCallbackDeath();
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = callbacks_.begin(); it != callbacks_.end(); ++it) {
            if (*it == callbackObj || (remote != nullptr && (*it)->HandleCallbackDeath() == remote)) {
                callbacks_.erase(it);
                return HDF_SUCCESS;
            }
        }
        return HDF_FAILURE;
    }

private:
    static int FindByOhType(int32_t ohType)
    {
        for (int i = 0; i < SENSOR_COUNT; i++) {
            if (SENSOR_TABLE[i].ohType == ohType) {
                return i;
            }
        }
        return -1;
    }

    static int FindByHfType(uint8_t hfType)
    {
        for (int i = 0; i < SENSOR_COUNT; i++) {
            if (SENSOR_TABLE[i].hfType == hfType) {
                return i;
            }
        }
        return -1;
    }

    void EnsureOpenLocked()
    {
        if (fd_ < 0) {
            fd_ = open(HF_DEV, O_RDWR | O_CLOEXEC);
            if (fd_ < 0) {
                HDF_LOGE("open %{public}s failed: %{public}s", HF_DEV, strerror(errno));
                return;
            }
        }
        if (probed_) {
            return;
        }
        HfIoctlPkt ready = {};
        if (ioctl(fd_, HF_IOCTL_READY_STATUS, &ready) != 0 || ready.data[0] == 0) {
            return;
        }
        int found = 0;
        for (int i = 0; i < SENSOR_COUNT; i++) {
            HfIoctlPkt reg = {};
            reg.sensorType = SENSOR_TABLE[i].hfType;
            if (ioctl(fd_, HF_IOCTL_REGISTER_STATUS, &reg) == 0 && reg.data[0] != 0) {
                registered_[i] = true;
                found++;
                HfIoctlPkt info = {};
                info.sensorType = SENSOR_TABLE[i].hfType;
                if (ioctl(fd_, HF_IOCTL_SENSOR_INFO, &info) == 0) {
                    uint32_t g = 0;
                    memcpy(&g, info.data + 4, sizeof(g));
                    gain_[i] = (g > 0) ? static_cast<float>(g) : 1.0f;
                    char name[17] = {0};
                    char vendor[17] = {0};
                    memcpy(name, info.data + 8, 16);
                    memcpy(vendor, info.data + 24, 16);
                    if (name[0] != '\0') sensorName_[i] = name;
                    if (vendor[0] != '\0') sensorVendor_[i] = vendor;
                }
            }
        }
        if (found > 0) {
            probed_ = true;
            HDF_LOGI("MT6878 SCP hf_manager ready: %{public}d mapped sensors registered", found);
        }
    }

    int32_t SendCmdLocked(int idx, bool on)
    {
        EnsureOpenLocked();
        if (fd_ < 0) {
            return HDF_ERR_IO;
        }
        HfCmd cmd = {};
        cmd.sensorType = SENSOR_TABLE[idx].hfType;
        cmd.action = on ? HF_ACTION_ENABLE : HF_ACTION_DISABLE;
        cmd.delay = on ? samplingNs_[idx] : 0;
        cmd.latency = 0;
        ssize_t w = write(fd_, &cmd, sizeof(cmd));
        if (w != static_cast<ssize_t>(sizeof(cmd))) {
            HDF_LOGE("hf_manager write type=%{public}u on=%{public}d failed: %{public}s",
                cmd.sensorType, on ? 1 : 0, strerror(errno));
            return HDF_ERR_IO;
        }
        return HDF_SUCCESS;
    }

    int32_t SetEnabled(int32_t sensorId, bool on)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        int idx = FindByOhType(sensorId);
        if (idx < 0) {
            return HDF_ERR_NOT_SUPPORT;
        }
        enabled_[idx] = on;
        lastNs_[idx] = 0;
        return SendCmdLocked(idx, on);
    }

    void Run()
    {
        HfEvent events[32];
        while (!stop_) {
            int fd = -1;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                EnsureOpenLocked();
                fd = fd_;
            }
            if (fd < 0) {
                usleep(200 * 1000);
                continue;
            }
            struct pollfd p = { .fd = fd, .events = POLLIN };
            int pr = poll(&p, 1, 200);
            if (pr <= 0) {
                continue;
            }
            ssize_t nbytes = read(fd, events, sizeof(events));
            if (nbytes <= 0) {
                continue;
            }
            int count = static_cast<int>(nbytes / static_cast<ssize_t>(sizeof(HfEvent)));
            std::vector<Reading> readings;
            std::vector<sptr<ISensorCallbackVdi>> cbs;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                cbs = callbacks_;
                for (int k = 0; k < count; k++) {
                    const HfEvent &ev = events[k];
                    int idx = FindByHfType(ev.sensorType);
                    if (idx < 0 || !enabled_[idx]) {
                        continue;
                    }
                    const SensorMap &d = SENSOR_TABLE[idx];
                    float invGain = 1.0f / gain_[idx];
                    Reading r = {};
                    r.ohType = d.ohType;
                    r.mode = d.mode;
                    r.timestamp = ev.timestamp;
                    r.n = d.numValues;
                    if (d.ohType == HDF_SENSOR_TYPE_AMBIENT_LIGHT) {
                        r.v[0] = static_cast<float>(ev.word[0]) * invGain;
                        r.v[1] = 0.0f;
                        r.v[2] = 0.0f;
                    } else if (d.ohType == HDF_SENSOR_TYPE_PROXIMITY) {
                        r.v[0] = (ev.word[0] == 0) ? 0.0f : 5.0f;
                    } else {
                        for (int j = 0; j < d.numValues && j < 6; j++) {
                            r.v[j] = static_cast<float>(ev.word[j]) * invGain;
                        }
                    }
                    lastNs_[idx] = ev.timestamp;
                    readings.push_back(r);
                }
            }
            for (const Reading &r : readings) {
                HdfSensorEventsVdi out;
                out.sensorId = r.ohType;
                out.deviceSensorInfo.deviceId = DEFAULT_DEVICE_ID;
                out.deviceSensorInfo.sensorType = r.ohType;
                out.deviceSensorInfo.sensorId = DEFAULT_SENSOR_ID;
                out.deviceSensorInfo.location = DEFAULT_LOCATION;
                out.version = 0;
                out.timestamp = r.timestamp;
                out.option = 0;
                out.mode = r.mode;
                out.dataLen = static_cast<uint32_t>(sizeof(float) * r.n);
                const uint8_t *bytes = reinterpret_cast<const uint8_t *>(r.v);
                out.data.assign(bytes, bytes + out.dataLen);
                for (const auto &cb : cbs) {
                    cb->OnDataEventVdi(out);
                }
            }
        }
    }

    std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    int fd_ = -1;
    bool probed_ = false;
    bool registered_[SENSOR_COUNT];
    bool enabled_[SENSOR_COUNT];
    float gain_[SENSOR_COUNT];
    int64_t samplingNs_[SENSOR_COUNT];
    int64_t lastNs_[SENSOR_COUNT];
    std::string sensorName_[SENSOR_COUNT];
    std::string sensorVendor_[SENSOR_COUNT];
    std::vector<sptr<ISensorCallbackVdi>> callbacks_;
};

int32_t CreateTetrisSensorVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    auto *vdi = reinterpret_cast<struct WrapperSensorVdi *>(vdiBase);
    vdi->sensorModule = new (std::nothrow) TetrisSensorVdi();
    return vdi->sensorModule != nullptr ? HDF_SUCCESS : HDF_FAILURE;
}

int32_t DestroyTetrisSensorVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    auto *vdi = reinterpret_cast<struct WrapperSensorVdi *>(vdiBase);
    delete static_cast<TetrisSensorVdi *>(vdi->sensorModule);
    vdi->sensorModule = nullptr;
    return HDF_SUCCESS;
}

struct WrapperSensorVdi g_tetrisSensorVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "sensor_Service",
        .CreateVdiInstance = CreateTetrisSensorVdi,
        .DestoryVdiInstance = DestroyTetrisSensorVdi,
    },
    .sensorModule = nullptr,
};

} // namespace

extern "C" HDF_VDI_INIT(g_tetrisSensorVdi);

} // namespace V1_1
} // namespace Sensor
} // namespace HDI
} // namespace OHOS
