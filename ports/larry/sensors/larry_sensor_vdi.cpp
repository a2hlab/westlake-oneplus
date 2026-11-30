// SPDX-License-Identifier: Apache-2.0
/*
 * libhdi_sensor_impl.z.so for the OnePlus Nord N30 5G ("larry", SM6375) under OpenHarmony.
 *
 * OpenHarmony's stock library of this name reads sensors from HDF kernel drivers.  This
 * phone has none: all its sensors sit behind the "Snapdragon Sensor Core" (SSC), firmware
 * in the audio DSP that owns the sensor buses.  The DSP offers them as QMI service 400 on
 * QRTR; requests and events are protocol-buffer messages (Qualcomm's public sensor API:
 * sns_client.proto, sns_suid.proto, sns_std_sensor.proto, sns_cal.proto,
 * sns_proximity.proto, sns_pedometer.proto).  The few messages needed are encoded and
 * decoded by hand here, so there is no dependency on Qualcomm's libraries.
 *
 * What has to be running for the hub to have sensors at all: the DSP itself and the
 * phone's own sensor daemon (sscrpcd, started in an Android chroot by larry-bridge.sh),
 * which serves the sensor configuration ("registry") to the DSP.  Until then the hub
 * answers every lookup with "none"; the lookups stay registered, so the sensors turn up
 * here as soon as the hub has them, and anything OpenHarmony enabled in the meantime is
 * started then.  The same happens again if the DSP restarts.
 *
 * The sensor service uses this library in its plain mode: a sensor is identified by its
 * OpenHarmony type number alone.
 *
 * Rates.  The hub runs a sensor at the fastest rate any of its users asked for, and its
 * own algorithms (gravity, rotation vector) are among those users: with the gravity sensor
 * on, an accelerometer asked for at 5 Hz arrives at 50 Hz.  OpenHarmony expects what it
 * asked for, so samples in between are dropped here: of the hub's samples, the one nearest
 * to each requested instant is passed on (a little early rather than late; the hub's own
 * rates are steps such as 12.5, 25, 50 Hz).
 * The light sensor repeats its value several times a second; repeats are passed on once a
 * second.
 *
 * Times.  The hub stamps every sample with the count of the ARM generic timer (19.2 MHz
 * here), the same counter this processor reads as CNTVCT_EL0.  Samples often arrive in
 * pairs, tens of milliseconds late; the stamp, converted to the boot-time clock, is what
 * OpenHarmony gets as the sample's time and what the rate limit above works on.
 *
 * Mapping (OpenHarmony type <- hub data type):
 *   accelerometer <- accel               gravity, linear acceleration <- gravity
 *   gyroscope (+uncalibrated) <- gyro, gyro_cal      rotation vector, orientation <- rotv
 *   magnetic field (+uncalibrated) <- mag, mag_cal   game rotation vector <- game_rv
 *   ambient light <- ambient_light       geomagnetic rotation vector <- geomag_rv
 *   proximity <- proximity               pedometer <- pedometer
 *   barometer <- pressure
 * "orientation" is computed here from the rotation vector (azimuth, pitch, roll in
 * degrees, as Android's SensorManager.getOrientation defines them).
 */
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <endian.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/qrtr.h>

#include "isensor_interface_vdi.h"
#include "sensor_uhdf_log.h"            /* the sensor host's log domain */

#define HDF_LOG_TAG larry_sensor

namespace OHOS {
namespace HDI {
namespace Sensor {
namespace V1_1 {
namespace {

/* ---- the hub's protocol ------------------------------------------------------------ */

constexpr uint32_t SNS_SERVICE = 400;
constexpr uint16_t QMI_SNS_CLIENT_REQ = 0x0020;
constexpr uint16_t QMI_SNS_CLIENT_REPORT_IND = 0x0021;
constexpr uint16_t QMI_SNS_CLIENT_JUMBO_REPORT_IND = 0x0022;
constexpr uint8_t QMI_REQUEST = 0, QMI_RESPONSE = 2, QMI_INDICATION = 4;

constexpr uint32_t MSG_DISABLE_REQ = 10;            /* sns_client.proto */
constexpr uint32_t MSG_ERROR_EVENT = 130;           /* sns_std.proto */
constexpr uint32_t MSG_SUID_REQ = 512;              /* sns_suid.proto */
constexpr uint32_t MSG_SUID_EVENT = 768;
constexpr uint32_t MSG_STD_SENSOR_CONFIG = 513;     /* sns_std_sensor.proto */
constexpr uint32_t MSG_ON_CHANGE_CONFIG = 514;
constexpr uint32_t MSG_STD_SENSOR_EVENT = 1025;
constexpr uint32_t MSG_CAL_EVENT = 1022;            /* sns_cal.proto */
constexpr uint32_t MSG_PROXIMITY_EVENT = 769;       /* sns_proximity.proto */
constexpr uint32_t MSG_STEP_EVENT = 1028;           /* sns_pedometer.proto */

constexpr uint64_t SUID_LOOKUP = 0xababababababababULL;   /* both halves: the lookup sensor */

struct QmiHeader {
    uint8_t type;
    uint16_t txn;
    uint16_t msg;
    uint16_t len;
} __attribute__((packed));

/* protocol-buffer writer */
class Pb {
public:
    void Varint(uint64_t v)
    {
        do {
            uint8_t b = v & 0x7f;
            v >>= 7;
            buf.push_back(b | (v ? 0x80 : 0));
        } while (v);
    }
    void Key(uint32_t field, uint32_t wire) { Varint(static_cast<uint64_t>(field) << 3 | wire); }
    void Uint(uint32_t field, uint64_t v) { Key(field, 0); Varint(v); }
    void Raw(const void *d, size_t n)
    {
        const uint8_t *p = static_cast<const uint8_t *>(d);
        buf.insert(buf.end(), p, p + n);
    }
    void Fixed32(uint32_t field, uint32_t v) { Key(field, 5); v = htole32(v); Raw(&v, 4); }
    void Fixed64(uint32_t field, uint64_t v) { Key(field, 1); v = htole64(v); Raw(&v, 8); }
    void Float(uint32_t field, float f) { uint32_t v; memcpy(&v, &f, 4); Fixed32(field, v); }
    void Bytes(uint32_t field, const void *d, size_t n) { Key(field, 2); Varint(n); Raw(d, n); }
    void Message(uint32_t field, const Pb &m) { Bytes(field, m.buf.data(), m.buf.size()); }
    std::vector<uint8_t> buf;
};

/* protocol-buffer reader: the next field of a message; false at the end or on damage */
struct PbField {
    uint32_t num;
    uint32_t wire;
    uint64_t val;            /* varint, fixed32, fixed64 */
    const uint8_t *data;     /* length-delimited */
    size_t len;
};

bool PbVarint(const uint8_t *&p, const uint8_t *end, uint64_t &v)
{
    v = 0;
    for (int shift = 0; shift < 64 && p < end; shift += 7) {
        uint8_t b = *p++;
        v |= static_cast<uint64_t>(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            return true;
        }
    }
    return false;
}

bool PbNext(const uint8_t *&p, const uint8_t *end, PbField &f)
{
    uint64_t key;
    if (p >= end || !PbVarint(p, end, key)) {
        return false;
    }
    f.num = static_cast<uint32_t>(key >> 3);
    f.wire = key & 7;
    f.val = 0;
    f.data = nullptr;
    f.len = 0;
    switch (f.wire) {
        case 0:
            return PbVarint(p, end, f.val);
        case 1:
            if (end - p < 8) {
                return false;
            }
            memcpy(&f.val, p, 8);
            f.val = le64toh(f.val);
            p += 8;
            return true;
        case 5: {
            if (end - p < 4) {
                return false;
            }
            uint32_t v;
            memcpy(&v, p, 4);
            f.val = le32toh(v);
            p += 4;
            return true;
        }
        case 2: {
            uint64_t n;
            if (!PbVarint(p, end, n) || static_cast<uint64_t>(end - p) < n) {
                return false;
            }
            f.data = p;
            f.len = static_cast<size_t>(n);
            p += n;
            return true;
        }
        default:
            return false;
    }
}

/* "repeated float": packed or one field per value */
void PbFloats(const PbField &f, float *out, int &n, int max)
{
    if (f.wire == 5 && n < max) {
        uint32_t v = static_cast<uint32_t>(f.val);
        memcpy(&out[n++], &v, 4);
    } else if (f.wire == 2) {
        for (size_t i = 0; i + 4 <= f.len && n < max; i += 4) {
            uint32_t v;
            memcpy(&v, f.data + i, 4);
            v = le32toh(v);
            memcpy(&out[n++], &v, 4);
        }
    }
}

int64_t NowNs()
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* the ARM generic timer: its count now and its frequency */
uint64_t TimerCount()
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}

uint64_t TimerHz()
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

/* ---- what the phone has ------------------------------------------------------------ */

enum Src {
    SRC_ACCEL, SRC_GYRO, SRC_GYRO_CAL, SRC_MAG, SRC_MAG_CAL, SRC_LIGHT, SRC_PROXIMITY, SRC_PRESSURE,
    SRC_GRAVITY, SRC_ROTV, SRC_GAME_RV, SRC_GEOMAG_RV, SRC_PEDOMETER, SRC_COUNT, SRC_NONE = SRC_COUNT
};

/* a data type of the hub */
struct Source {
    const char *dataType;
    bool onChange;           /* asked for with an on-change request: no sample rate */
    float maxHz;
    bool wakeup;             /* events may wake the application processor */
    /* state */
    bool known;              /* the hub named a sensor for it */
    uint64_t suidLow, suidHigh;
    bool active;             /* a request is in place */
    float activeHz;
};

const Source SOURCES[SRC_COUNT] = {
    {"accel", false, 200, false},      {"gyro", false, 200, false},
    {"gyro_cal", true, 0, false},      {"mag", false, 100, false},
    {"mag_cal", true, 0, false},       {"ambient_light", true, 0, false},
    {"proximity", true, 0, true},      {"pressure", false, 25, false},
    {"gravity", false, 200, false},    {"rotv", false, 200, false},
    {"game_rv", false, 200, false},    {"geomag_rv", false, 100, false},
    {"pedometer", true, 0, false},
};

constexpr int32_t MODE_REALTIME = 1;      /* sensor_agent_type.h: SENSOR_REALTIME, SENSOR_ON_CHANGE */
constexpr int32_t MODE_ON_CHANGE = 2;
constexpr int64_t MS = 1000000;           /* in nanoseconds */

/* a sensor as OpenHarmony sees it */
struct SensorDef {
    int32_t type;
    const char *name;
    Src src;
    Src cal;                 /* calibration data type that goes with it, or SRC_NONE */
    int32_t mode;
    float maxRange;
    float accuracy;
    float power;             /* mA */
    int64_t minDelay;        /* ns; 0: reports changes */
    int64_t maxDelay;        /* ns; 0: no limit */
};

const SensorDef SENSORS[] = {
    {HDF_SENSOR_TYPE_ACCELEROMETER, "accelerometer", SRC_ACCEL, SRC_NONE, MODE_REALTIME,
        78.4532f, 0.0024f, 0.15f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GYROSCOPE, "gyroscope", SRC_GYRO, SRC_GYRO_CAL, MODE_REALTIME,
        34.9066f, 0.0011f, 0.55f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_AMBIENT_LIGHT, "ambient light", SRC_LIGHT, SRC_NONE, MODE_ON_CHANGE,
        65535.0f, 1.0f, 0.1f, 0, 0},
    {HDF_SENSOR_TYPE_MAGNETIC_FIELD, "magnetic field", SRC_MAG, SRC_MAG_CAL, MODE_REALTIME,
        4912.0f, 0.15f, 0.9f, 10 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_BAROMETER, "barometer", SRC_PRESSURE, SRC_NONE, MODE_REALTIME,
        1260.0f, 0.01f, 0.01f, 40 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_PROXIMITY, "proximity", SRC_PROXIMITY, SRC_NONE, MODE_ON_CHANGE,
        5.0f, 5.0f, 0.1f, 0, 0},
    {HDF_SENSOR_TYPE_ORIENTATION, "orientation (from the rotation vector)", SRC_ROTV, SRC_NONE, MODE_REALTIME,
        360.0f, 0.1f, 1.6f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GRAVITY, "gravity", SRC_GRAVITY, SRC_NONE, MODE_REALTIME,
        9.80665f, 0.0024f, 0.7f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_LINEAR_ACCELERATION, "linear acceleration", SRC_GRAVITY, SRC_NONE, MODE_REALTIME,
        78.4532f, 0.0024f, 0.7f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_ROTATION_VECTOR, "rotation vector", SRC_ROTV, SRC_NONE, MODE_REALTIME,
        1.0f, 0.0001f, 1.6f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED, "magnetic field, uncalibrated", SRC_MAG, SRC_MAG_CAL,
        MODE_REALTIME, 4912.0f, 0.15f, 0.9f, 10 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR, "game rotation vector", SRC_GAME_RV, SRC_NONE, MODE_REALTIME,
        1.0f, 0.0001f, 0.7f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED, "gyroscope, uncalibrated", SRC_GYRO, SRC_GYRO_CAL, MODE_REALTIME,
        34.9066f, 0.0011f, 0.55f, 5 * MS, 1000 * MS},
    {HDF_SENSOR_TYPE_PEDOMETER, "pedometer", SRC_PEDOMETER, SRC_NONE, MODE_ON_CHANGE,
        4294967296.0f, 1.0f, 0.15f, 0, 0},
    {HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, "geomagnetic rotation vector", SRC_GEOMAG_RV, SRC_NONE,
        MODE_REALTIME, 1.0f, 0.0001f, 1.1f, 10 * MS, 1000 * MS},
};
constexpr int SENSOR_COUNT = sizeof(SENSORS) / sizeof(SENSORS[0]);

constexpr float PROXIMITY_NEAR = 0.0f;    /* what OpenHarmony's power manager compares with */
constexpr float PROXIMITY_FAR = 5.0f;
constexpr int64_t DEFAULT_SAMPLING_NS = 200 * MS;

struct Calibration {
    bool valid;
    float bias[3];
};

struct Reading {             /* one event for OpenHarmony */
    int32_t type;
    int32_t mode;
    int64_t time;
    int n;
    float v[6];
};

/* azimuth, pitch, roll in degrees from a rotation vector (x, y, z, w) */
void Orientation(const float *q, float *out)
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r1 = 2 * (x * y - z * w);
    const float r4 = 1 - 2 * (x * x + z * z);
    const float r6 = 2 * (x * z - y * w);
    const float r7 = 2 * (y * z + x * w);
    const float r8 = 1 - 2 * (x * x + y * y);
    const float deg = 57.29578f;
    float azimuth = atan2f(r1, r4) * deg;
    if (azimuth < 0) {
        azimuth += 360.0f;
    }
    out[0] = azimuth;
    out[1] = asinf(std::max(-1.0f, std::min(1.0f, -r7))) * deg;
    out[2] = atan2f(-r6, r8) * deg;
}

/* ---- the library ------------------------------------------------------------------- */

class LarrySensorVdi : public ISensorInterfaceVdi {
public:
    LarrySensorVdi()
    {
        memcpy(sources_, SOURCES, sizeof(sources_));
        for (int i = 0; i < SENSOR_COUNT; i++) {
            enabled_[i] = false;
            samplingNs_[i] = DEFAULT_SAMPLING_NS;
            lastNs_[i] = 0;
        }
        for (int s = 0; s < SRC_COUNT; s++) {
            srcLastNs_[s] = 0;
            srcPeriodNs_[s] = 0;
        }
    }
    ~LarrySensorVdi() override
    {
        stop_ = true;
        if (worker_.joinable()) {
            worker_.join();
        }
        if (fd_ >= 0) {
            close(fd_);
        }
    }

    int32_t Init() override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!worker_.joinable()) {
            worker_ = std::thread([this] { Run(); });
        }
        return HDF_SUCCESS;
    }

    int32_t GetAllSensorInfo(std::vector<HdfSensorInformationVdi> &info) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        /* The sensor service asks once and never again, and at boot it may well ask while
         * the hub is still bringing its sensors up one after the other (or before the DSP
         * or the sensor daemon runs at all).  So list what this phone is known to have;
         * only when the hub has had two minutes and names some sensors but not all, list
         * what it has. */
        bool settled = haveHub_ && NowNs() - hubSinceNs_ >= 120000 * MS;
        bool any = false;
        for (const Source &s : sources_) {
            any = any || s.known;
        }
        for (int i = 0; i < SENSOR_COUNT; i++) {
            const SensorDef &d = SENSORS[i];
            if (settled && any && !sources_[d.src].known) {
                continue;
            }
            HdfSensorInformationVdi one;
            one.sensorName = d.name;
            one.vendorName = "Qualcomm sensor core (larry)";
            one.firmwareVersion = "1.0";
            one.hardwareVersion = "1.0";
            one.sensorTypeId = d.type;
            one.sensorId = d.type;
            one.sensorHandle.deviceId = DEFAULT_DEVICE_ID;
            one.sensorHandle.sensorType = d.type;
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
        HDF_LOGI("%{public}s: %{public}zu sensors (%{public}s)", __func__, info.size(),
            any ? "as the hub lists them" : "the hub has not answered yet");
        return HDF_SUCCESS;
    }

    int32_t Enable(int32_t sensorId) override { return Switch(sensorId, true); }
    int32_t Disable(int32_t sensorId) override { return Switch(sensorId, false); }

    int32_t SetBatch(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval) override
    {
        (void)reportInterval;               /* every sample is delivered as it comes */
        std::lock_guard<std::mutex> lock(mutex_);
        int i = Find(sensorId);
        if (i < 0) {
            return HDF_ERR_NOT_SUPPORT;
        }
        samplingNs_[i] = samplingInterval > 0 ? samplingInterval : DEFAULT_SAMPLING_NS;
        Sync();
        return HDF_SUCCESS;
    }

    int32_t SetSaBatch(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval) override
    {
        (void)samplingInterval;
        (void)reportInterval;
        return Find(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
    }

    int32_t SetMode(int32_t sensorId, int32_t mode) override
    {
        (void)mode;
        return Find(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
    }

    int32_t SetOption(int32_t sensorId, uint32_t option) override
    {
        (void)option;
        return Find(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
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
        /* the service hands in a new wrapper around the same remote object */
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
    static int Find(int32_t type)
    {
        for (int i = 0; i < SENSOR_COUNT; i++) {
            if (SENSORS[i].type == type) {
                return i;
            }
        }
        return -1;
    }

    int32_t Switch(int32_t type, bool on)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        int i = Find(type);
        if (i < 0) {
            HDF_LOGE("no sensor of type %{public}d", type);
            return HDF_ERR_NOT_SUPPORT;
        }
        enabled_[i] = on;
        lastNs_[i] = 0;
        HDF_LOGI("%{public}s %{public}s, every %{public}" PRId64 " ms%{public}s", SENSORS[i].name,
            on ? "on" : "off", samplingNs_[i] / MS,
            sources_[SENSORS[i].src].known ? "" : " (the hub does not list it yet)");
        Sync();
        return HDF_SUCCESS;
    }

    /* ---- requests (mutex_ held) ---- */

    bool Send(uint64_t suidLow, uint64_t suidHigh, uint32_t msgId, const Pb *payload, bool wakeup)
    {
        if (fd_ < 0 || !haveHub_) {
            return false;
        }
        Pb suid, susp, request, msg;
        suid.Fixed64(1, suidLow);
        suid.Fixed64(2, suidHigh);
        susp.Uint(1, 1);                    /* client processor: the application processor */
        susp.Uint(2, wakeup ? 0 : 1);       /* delivery: wake-up / no wake-up */
        if (payload != nullptr) {
            request.Bytes(2, payload->buf.data(), payload->buf.size());
        }
        msg.Message(1, suid);
        msg.Fixed32(2, msgId);
        msg.Message(3, susp);
        msg.Message(4, request);

        std::vector<uint8_t> out(sizeof(QmiHeader));
        uint16_t n = static_cast<uint16_t>(msg.buf.size());
        uint16_t tlvLen = htole16(n + 2), inner = htole16(n);
        out.push_back(0x01);                /* TLV 1: the message, with its own 2-byte length */
        out.insert(out.end(), reinterpret_cast<uint8_t *>(&tlvLen), reinterpret_cast<uint8_t *>(&tlvLen) + 2);
        out.insert(out.end(), reinterpret_cast<uint8_t *>(&inner), reinterpret_cast<uint8_t *>(&inner) + 2);
        out.insert(out.end(), msg.buf.begin(), msg.buf.end());
        QmiHeader h;
        h.type = QMI_REQUEST;
        h.txn = htole16(txn_++);
        h.msg = htole16(QMI_SNS_CLIENT_REQ);
        h.len = htole16(static_cast<uint16_t>(out.size() - sizeof(QmiHeader)));
        memcpy(out.data(), &h, sizeof(h));

        struct sockaddr_qrtr to = {};
        to.sq_family = AF_QIPCRTR;
        to.sq_node = hubNode_;
        to.sq_port = hubPort_;
        if (sendto(fd_, out.data(), out.size(), 0, reinterpret_cast<struct sockaddr *>(&to), sizeof(to)) < 0) {
            HDF_LOGE("request %{public}u to the sensor hub failed: %{public}d", msgId, errno);
            return false;
        }
        return true;
    }

    void SendLookups()
    {
        lookupNs_ = NowNs();
        for (const Source &s : sources_) {
            if (s.known) {
                continue;
            }
            Pb req;
            req.Bytes(1, s.dataType, strlen(s.dataType));
            req.Uint(2, 1);                 /* register_updates: tell us when it turns up */
            req.Uint(3, 1);                 /* default_only */
            Send(SUID_LOOKUP, SUID_LOOKUP, MSG_SUID_REQ, &req, false);
        }
    }

    /* Bring the hub's requests in line with what OpenHarmony has switched on. */
    void Sync()
    {
        for (int s = 0; s < SRC_COUNT; s++) {
            Source &src = sources_[s];
            bool want = false;
            float hz = 0;
            for (int i = 0; i < SENSOR_COUNT; i++) {
                if (!enabled_[i]) {
                    continue;
                }
                if (SENSORS[i].cal == s) {
                    want = true;
                }
                if (SENSORS[i].src == s) {
                    want = true;
                    int64_t ns = std::max(samplingNs_[i], SENSORS[i].minDelay > 0 ? SENSORS[i].minDelay : MS);
                    hz = std::max(hz, 1e9f / static_cast<float>(ns));
                }
            }
            if (!src.known) {
                continue;
            }
            if (!want) {
                if (src.active && Send(src.suidLow, src.suidHigh, MSG_DISABLE_REQ, nullptr, src.wakeup)) {
                    src.active = false;
                }
                continue;
            }
            if (src.onChange) {
                if (!src.active && Send(src.suidLow, src.suidHigh, MSG_ON_CHANGE_CONFIG, nullptr, src.wakeup)) {
                    src.active = true;
                }
                continue;
            }
            hz = std::max(1.0f, std::min(hz, src.maxHz));
            if (src.active && src.activeHz == hz) {
                continue;
            }
            Pb config;
            config.Float(1, hz);            /* sns_std_sensor_config.sample_rate */
            if (Send(src.suidLow, src.suidHigh, MSG_STD_SENSOR_CONFIG, &config, src.wakeup)) {
                src.active = true;
                src.activeHz = hz;
            }
        }
    }

    void ForgetHub()
    {
        haveHub_ = false;
        for (Source &s : sources_) {
            s.known = false;
            s.active = false;
        }
        gyroCal_.valid = false;
        magCal_.valid = false;
    }

    /* ---- the socket (worker thread) ---- */

    bool Open()
    {
        int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            if (!openFailed_) {
                HDF_LOGE("no QRTR socket: %{public}d", errno);
                openFailed_ = true;
            }
            return false;
        }
        struct sockaddr_qrtr self = {};
        socklen_t len = sizeof(self);
        struct qrtr_ctrl_pkt pkt = {};
        pkt.cmd = htole32(QRTR_TYPE_NEW_LOOKUP);
        pkt.server.service = htole32(SNS_SERVICE);
        if (getsockname(fd, reinterpret_cast<struct sockaddr *>(&self), &len) < 0) {
            close(fd);
            return false;
        }
        self.sq_port = QRTR_PORT_CTRL;      /* the name service of this node */
        if (sendto(fd, &pkt, sizeof(pkt), 0, reinterpret_cast<struct sockaddr *>(&self), sizeof(self)) < 0) {
            HDF_LOGE("QRTR lookup failed: %{public}d", errno);
            close(fd);
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        fd_ = fd;
        openFailed_ = false;
        return true;
    }

    void Run()
    {
        std::vector<uint8_t> buf(65536);
        pthread_setname_np(pthread_self(), "larry_sensor");
        while (!stop_) {
            if (fd_ < 0 && !Open()) {
                sleep(1);
                continue;
            }
            AskAgain();
            struct pollfd pfd = {fd_, POLLIN, 0};
            if (poll(&pfd, 1, 500) <= 0) {
                continue;
            }
            struct sockaddr_qrtr from = {};
            socklen_t fromLen = sizeof(from);
            ssize_t n = recvfrom(fd_, buf.data(), buf.size(), 0, reinterpret_cast<struct sockaddr *>(&from), &fromLen);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) {
                    continue;
                }
                HDF_LOGE("QRTR receive failed: %{public}d; starting over", errno);
                std::lock_guard<std::mutex> lock(mutex_);
                close(fd_);
                fd_ = -1;
                ForgetHub();
                continue;
            }
            std::vector<Reading> readings;
            std::vector<sptr<ISensorCallbackVdi>> callbacks;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                nowNs_ = NowNs();
                nowCount_ = TimerCount();
                if (from.sq_port == QRTR_PORT_CTRL) {
                    Control(buf.data(), static_cast<size_t>(n));
                } else if (haveHub_ && from.sq_node == hubNode_ && from.sq_port == hubPort_) {
                    Qmi(buf.data(), static_cast<size_t>(n), readings);
                }
                if (!readings.empty()) {
                    callbacks = callbacks_;
                }
            }
            Deliver(readings, callbacks);
        }
    }

    /* The lookups stay registered with the hub, which reports a sensor when it turns up.
     * In case that report is ever lost: ask again for what is still missing, every 5 s
     * in the hub's first two minutes and once a minute after that. */
    void AskAgain()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!haveHub_) {
            return;
        }
        bool missing = false;
        for (const Source &s : sources_) {
            missing = missing || !s.known;
        }
        int64_t now = NowNs();
        int64_t wait = now - hubSinceNs_ < 120000 * MS ? 5000 * MS : 60000 * MS;
        if (missing && now - lookupNs_ >= wait) {
            SendLookups();
        }
    }

    void Control(const uint8_t *data, size_t len)
    {
        struct qrtr_ctrl_pkt pkt;
        if (len < sizeof(pkt)) {
            return;
        }
        memcpy(&pkt, data, sizeof(pkt));
        uint32_t cmd = le32toh(pkt.cmd);
        uint32_t service = le32toh(pkt.server.service);
        uint32_t node = le32toh(pkt.server.node), port = le32toh(pkt.server.port);
        if (service != SNS_SERVICE) {
            return;                         /* also the empty packet that ends the first list */
        }
        if (cmd == QRTR_TYPE_NEW_SERVER && !haveHub_) {
            ForgetHub();
            hubNode_ = node;
            hubPort_ = port;
            haveHub_ = true;
            hubSinceNs_ = NowNs();
            HDF_LOGI("sensor hub at QRTR %{public}u:%{public}u", node, port);
            SendLookups();
        } else if (cmd == QRTR_TYPE_DEL_SERVER && haveHub_ && node == hubNode_ && port == hubPort_) {
            HDF_LOGW("the sensor hub went away (DSP restart?)");
            ForgetHub();
        }
    }

    void Qmi(const uint8_t *data, size_t len, std::vector<Reading> &readings)
    {
        QmiHeader h;
        if (len < sizeof(h)) {
            return;
        }
        memcpy(&h, data, sizeof(h));
        uint16_t msg = le16toh(h.msg);
        const uint8_t *p = data + sizeof(h), *end = data + len;
        while (end - p >= 3) {              /* TLVs */
            uint8_t type = p[0];
            uint16_t tlvLen;
            memcpy(&tlvLen, p + 1, 2);
            tlvLen = le16toh(tlvLen);
            p += 3;
            if (end - p < tlvLen) {
                return;
            }
            if (h.type == QMI_RESPONSE && type == 0x02 && tlvLen >= 4) {
                uint16_t result, error;
                memcpy(&result, p, 2);
                memcpy(&error, p + 2, 2);
                if (le16toh(result) != 0) {
                    HDF_LOGE("the sensor hub refused a request: QMI error %{public}u", le16toh(error));
                }
            } else if (h.type == QMI_INDICATION && type == 0x02 && tlvLen >= 2 &&
                (msg == QMI_SNS_CLIENT_REPORT_IND || msg == QMI_SNS_CLIENT_JUMBO_REPORT_IND)) {
                uint16_t inner;
                memcpy(&inner, p, 2);
                inner = le16toh(inner);
                if (inner <= tlvLen - 2) {
                    Report(p + 2, inner, readings);
                }
            }
            p += tlvLen;
        }
    }

    /* sns_client_event_msg { suid = 1; repeated event = 2 { msg_id = 1; timestamp = 2; payload = 3 } } */
    void Report(const uint8_t *data, size_t len, std::vector<Reading> &readings)
    {
        uint64_t low = 0, high = 0;
        PbField f, g;
        const uint8_t *p = data, *end = data + len;
        while (PbNext(p, end, f)) {
            if (f.num == 1 && f.wire == 2) {
                const uint8_t *q = f.data;
                while (PbNext(q, f.data + f.len, g)) {
                    if (g.num == 1) {
                        low = g.val;
                    } else if (g.num == 2) {
                        high = g.val;
                    }
                }
            }
        }
        int src = SRC_NONE;
        if (low != SUID_LOOKUP || high != SUID_LOOKUP) {
            for (int s = 0; s < SRC_COUNT; s++) {
                if (sources_[s].known && sources_[s].suidLow == low && sources_[s].suidHigh == high) {
                    src = s;
                }
            }
            if (src == SRC_NONE) {
                return;
            }
        }
        p = data;
        while (PbNext(p, end, f)) {
            if (f.num != 2 || f.wire != 2) {
                continue;
            }
            uint32_t msgId = 0;
            uint64_t stamp = 0;
            const uint8_t *payload = nullptr;
            size_t payloadLen = 0;
            const uint8_t *q = f.data;
            while (PbNext(q, f.data + f.len, g)) {
                if (g.num == 1) {
                    msgId = static_cast<uint32_t>(g.val);
                } else if (g.num == 2 && g.wire == 1) {
                    stamp = g.val;
                } else if (g.num == 3 && g.wire == 2) {
                    payload = g.data;
                    payloadLen = g.len;
                }
            }
            if (src == SRC_NONE) {
                if (msgId == MSG_SUID_EVENT && payload != nullptr) {
                    SuidEvent(payload, payloadLen);
                }
            } else {
                eventNs_ = SampleTime(stamp);
                if (msgId == MSG_STD_SENSOR_EVENT) {    /* a sample: learn the hub's interval */
                    int64_t since = eventNs_ - srcLastNs_[src];
                    srcPeriodNs_[src] = srcLastNs_[src] != 0 && since > 0 && since < 2000 * MS ? since : 0;
                    srcLastNs_[src] = eventNs_;
                }
                Event(static_cast<Src>(src), msgId, payload, payloadLen, readings);
            }
        }
    }

    /* sns_suid_event { data_type = 1; repeated suid = 2 { low = 1; high = 2 } } */
    void SuidEvent(const uint8_t *data, size_t len)
    {
        PbField f, g;
        const uint8_t *p = data, *end = data + len;
        const uint8_t *name = nullptr;
        size_t nameLen = 0;
        bool found = false;
        uint64_t low = 0, high = 0;
        while (PbNext(p, end, f)) {
            if (f.num == 1 && f.wire == 2) {
                name = f.data;
                nameLen = f.len;
            } else if (f.num == 2 && f.wire == 2 && !found) {
                const uint8_t *q = f.data;
                while (PbNext(q, f.data + f.len, g)) {
                    if (g.num == 1) {
                        low = g.val;
                    } else if (g.num == 2) {
                        high = g.val;
                    }
                }
                found = true;
            }
        }
        if (name == nullptr || !found) {
            return;                         /* "none (yet)" */
        }
        for (Source &s : sources_) {
            if (strlen(s.dataType) != nameLen || memcmp(s.dataType, name, nameLen) != 0) {
                continue;
            }
            if (s.known && s.suidLow == low && s.suidHigh == high) {
                return;
            }
            s.known = true;
            s.suidLow = low;
            s.suidHigh = high;
            s.active = false;
            HDF_LOGI("the sensor hub has \"%{public}s\"", s.dataType);
            Sync();
            return;
        }
    }

    /* the hub's time stamp on the boot-time clock; the arrival time if the stamp makes no sense */
    int64_t SampleTime(uint64_t stamp) const
    {
        int64_t age = static_cast<int64_t>(nowCount_ - stamp);
        int64_t hz = static_cast<int64_t>(timerHz_);
        if (stamp == 0 || hz <= 0 || age < 0 || age > 10 * hz) {
            return nowNs_;
        }
        return nowNs_ - age / hz * 1000000000LL - age % hz * 1000000000LL / hz;
    }

    bool On(int32_t type) const
    {
        int i = Find(type);
        return i >= 0 && enabled_[i];
    }

    void Add(std::vector<Reading> &readings, int32_t type, const float *v, int n)
    {
        int i = Find(type);
        if (i < 0 || !enabled_[i]) {
            return;
        }
        if (SENSORS[i].mode == MODE_REALTIME) {
            /* pass on the sample nearest to the requested instant: this one, unless the
             * next one (half of the hub's interval further on) will be nearer */
            int64_t half = srcPeriodNs_[SENSORS[i].src] / 2;
            if (half <= 0 || half > samplingNs_[i] / 2) {
                half = samplingNs_[i] / 10;
            }
            if (lastNs_[i] != 0 && eventNs_ - lastNs_[i] + half < samplingNs_[i]) {
                return;
            }
        } else if (type == HDF_SENSOR_TYPE_AMBIENT_LIGHT) {
            if (lastNs_[i] != 0 && v[0] == lastLight_ && eventNs_ - lastNs_[i] < 1000 * MS) {
                return;
            }
            lastLight_ = v[0];
        }
        lastNs_[i] = eventNs_;
        Reading r = {};
        r.type = type;
        r.mode = SENSORS[i].mode;
        r.time = eventNs_;
        r.n = n;
        memcpy(r.v, v, sizeof(float) * n);
        readings.push_back(r);
    }

    void Event(Src src, uint32_t msgId, const uint8_t *payload, size_t len, std::vector<Reading> &readings)
    {
        PbField f;
        const uint8_t *p = payload, *end = payload + len;
        float v[16] = {};
        int n = 0;

        if (msgId == MSG_ERROR_EVENT) {
            HDF_LOGE("the sensor hub reports an error for \"%{public}s\"", sources_[src].dataType);
            return;
        }
        if (payload == nullptr) {
            return;
        }
        if (msgId == MSG_CAL_EVENT && (src == SRC_GYRO_CAL || src == SRC_MAG_CAL)) {
            while (PbNext(p, end, f)) {     /* sns_cal_event.bias */
                if (f.num == 1) {
                    PbFloats(f, v, n, 3);
                }
            }
            Calibration &cal = src == SRC_GYRO_CAL ? gyroCal_ : magCal_;
            cal.valid = n == 3;
            memcpy(cal.bias, v, sizeof(cal.bias));
            return;
        }
        if (msgId == MSG_PROXIMITY_EVENT && src == SRC_PROXIMITY) {
            bool near = false;
            while (PbNext(p, end, f)) {     /* sns_proximity_event.proximity_event_type: far 0, near 1 */
                if (f.num == 1 && f.wire == 0) {
                    near = f.val == 1;
                }
            }
            v[0] = near ? PROXIMITY_NEAR : PROXIMITY_FAR;
            Add(readings, HDF_SENSOR_TYPE_PROXIMITY, v, 1);
            return;
        }
        if (msgId == MSG_STEP_EVENT && src == SRC_PEDOMETER) {
            while (PbNext(p, end, f)) {     /* sns_step_event.step_count */
                if (f.num == 1 && f.wire == 0) {
                    v[0] = static_cast<float>(f.val);
                }
            }
            Add(readings, HDF_SENSOR_TYPE_PEDOMETER, v, 1);
            return;
        }
        if (msgId != MSG_STD_SENSOR_EVENT) {
            return;                         /* configuration events and the like */
        }
        while (PbNext(p, end, f)) {         /* sns_std_sensor_event.data */
            if (f.num == 1) {
                PbFloats(f, v, n, 16);
            }
        }
        switch (src) {
            case SRC_ACCEL:
                if (n >= 3) {
                    Add(readings, HDF_SENSOR_TYPE_ACCELEROMETER, v, 3);
                }
                break;
            case SRC_GYRO:
            case SRC_MAG:
                if (n >= 3) {
                    const Calibration &cal = src == SRC_GYRO ? gyroCal_ : magCal_;
                    float bias[3] = {0, 0, 0};
                    if (cal.valid) {
                        memcpy(bias, cal.bias, sizeof(bias));
                    }
                    float both[6] = {v[0], v[1], v[2], bias[0], bias[1], bias[2]};
                    float fixed[3] = {v[0] - bias[0], v[1] - bias[1], v[2] - bias[2]};
                    Add(readings, src == SRC_GYRO ? HDF_SENSOR_TYPE_GYROSCOPE : HDF_SENSOR_TYPE_MAGNETIC_FIELD,
                        fixed, 3);
                    Add(readings, src == SRC_GYRO ? HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED :
                        HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED, both, 6);
                }
                break;
            case SRC_LIGHT:
                if (n >= 1) {               /* lux; colour temperature and infrared are not measured */
                    float light[3] = {v[0], 0, 0};
                    Add(readings, HDF_SENSOR_TYPE_AMBIENT_LIGHT, light, 3);
                }
                break;
            case SRC_PRESSURE:
                if (n >= 1) {
                    Add(readings, HDF_SENSOR_TYPE_BAROMETER, v, 1);
                }
                break;
            case SRC_GRAVITY:               /* gravity, then linear acceleration */
                if (n >= 3) {
                    Add(readings, HDF_SENSOR_TYPE_GRAVITY, v, 3);
                }
                if (n >= 6) {
                    Add(readings, HDF_SENSOR_TYPE_LINEAR_ACCELERATION, v + 3, 3);
                }
                break;
            case SRC_ROTV:
                if (n >= 4) {
                    Add(readings, HDF_SENSOR_TYPE_ROTATION_VECTOR, v, 4);
                    if (On(HDF_SENSOR_TYPE_ORIENTATION)) {
                        float angles[3];
                        Orientation(v, angles);
                        Add(readings, HDF_SENSOR_TYPE_ORIENTATION, angles, 3);
                    }
                }
                break;
            case SRC_GAME_RV:
                if (n >= 4) {
                    Add(readings, HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR, v, 4);
                }
                break;
            case SRC_GEOMAG_RV:
                if (n >= 4) {
                    Add(readings, HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, v, 4);
                }
                break;
            default:
                break;
        }
    }

    static void Deliver(const std::vector<Reading> &readings, const std::vector<sptr<ISensorCallbackVdi>> &callbacks)
    {
        if (readings.empty() || callbacks.empty()) {
            return;
        }
        for (const Reading &r : readings) {
            HdfSensorEventsVdi event;
            event.sensorId = r.type;
            event.deviceSensorInfo.deviceId = DEFAULT_DEVICE_ID;
            event.deviceSensorInfo.sensorType = r.type;
            event.deviceSensorInfo.sensorId = DEFAULT_SENSOR_ID;
            event.deviceSensorInfo.location = DEFAULT_LOCATION;
            event.version = 0;
            event.timestamp = r.time;
            event.option = 0;
            event.mode = r.mode;
            event.dataLen = static_cast<uint32_t>(sizeof(float) * r.n);
            const uint8_t *bytes = reinterpret_cast<const uint8_t *>(r.v);
            event.data.assign(bytes, bytes + event.dataLen);
            for (const auto &callback : callbacks) {
                callback->OnDataEventVdi(event);
            }
        }
    }

    std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    int fd_ = -1;
    bool openFailed_ = false;
    bool haveHub_ = false;
    uint32_t hubNode_ = 0, hubPort_ = 0;
    uint16_t txn_ = 1;
    Source sources_[SRC_COUNT];
    bool enabled_[SENSOR_COUNT];
    int64_t samplingNs_[SENSOR_COUNT];
    int64_t lastNs_[SENSOR_COUNT];          /* sample time of a sensor's last event for OpenHarmony */
    int64_t nowNs_ = 0;                     /* arrival of the message being handled: clock, */
    uint64_t nowCount_ = 0;                 /* and timer count */
    const uint64_t timerHz_ = TimerHz();
    int64_t eventNs_ = 0;                   /* sample time of the event being handled */
    int64_t hubSinceNs_ = 0;                /* when the hub appeared */
    int64_t lookupNs_ = 0;                  /* when it was last asked for its sensors */
    int64_t srcLastNs_[SRC_COUNT];          /* per data type: time of the last sample, */
    int64_t srcPeriodNs_[SRC_COUNT];        /* and its distance from the one before */
    float lastLight_ = -1;
    Calibration gyroCal_ = {};
    Calibration magCal_ = {};
    std::vector<sptr<ISensorCallbackVdi>> callbacks_;
};

int32_t CreateLarrySensorVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    struct WrapperSensorVdi *vdi = reinterpret_cast<struct WrapperSensorVdi *>(vdiBase);
    vdi->sensorModule = new (std::nothrow) LarrySensorVdi();
    return vdi->sensorModule != nullptr ? HDF_SUCCESS : HDF_FAILURE;
}

int32_t DestroyLarrySensorVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    struct WrapperSensorVdi *vdi = reinterpret_cast<struct WrapperSensorVdi *>(vdiBase);
    delete static_cast<LarrySensorVdi *>(vdi->sensorModule);
    vdi->sensorModule = nullptr;
    return HDF_SUCCESS;
}

struct WrapperSensorVdi g_larrySensorVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "sensor_Service",
        .CreateVdiInstance = CreateLarrySensorVdi,
        .DestoryVdiInstance = DestroyLarrySensorVdi,
    },
    .sensorModule = nullptr,
};

} // namespace

extern "C" HDF_VDI_INIT(g_larrySensorVdi);

} // namespace V1_1
} // namespace Sensor
} // namespace HDI
} // namespace OHOS
