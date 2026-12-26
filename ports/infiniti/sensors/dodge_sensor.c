/*
 * libhdi_sensor.z.so for OnePlus 13 (dodge / SM8750) under OpenHarmony 7.0.
 *
 * Replaces stock drivers/peripheral/sensor/hal (which expects OHOS in-kernel
 * HDF sensor drivers) while keeping stock libhdi_sensor_impl.z.so and
 * libsensor_interface_service_3.1.z.so untouched.
 *
 * Talks directly to Qualcomm's Snapdragon Sensor Core (SSC/SEE) on ADSP via
 * Linux AF_QIPCRTR (QRTR) QMI service 400 with hand-encoded Qualcomm protobuf
 * messages (sns_client.proto, sns_suid.proto, sns_std_sensor.proto,
 * sns_cal.proto, sns_proximity.proto, sns_pedometer.proto), requiring zero
 * Qualcomm userspace libraries on the OpenHarmony side.
 *
 * Struct layouts and method table offsets verified against OH 7.0.0.38's
 * /vendor/lib64/libhdi_sensor.z.so and libhdi_sensor_impl.z.so.
 */
#include <endian.h>
#include <errno.h>
#include <hilog/log.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Linux QRTR ABI (inlined to avoid musl/linux sockaddr_storage collision) */
#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif
#define QRTR_PORT_CTRL       0xfffffffeu
#define QRTR_TYPE_NEW_SERVER 4u
#define QRTR_TYPE_DEL_SERVER 5u
#define QRTR_TYPE_NEW_LOOKUP 10u

struct sockaddr_qrtr {
    sa_family_t sq_family;
    uint32_t    sq_node;
    uint32_t    sq_port;
};

struct qrtr_ctrl_pkt {
    uint32_t cmd;
    union {
        struct { uint32_t service, instance, node, port; } server;
        uint32_t pad[4];
    };
} __attribute__((packed));

/* OpenHarmony 7.0 sensor HAL C ABI (drivers/peripheral/sensor/interfaces/include) */
#define HDF_SUCCESS           0
#define HDF_FAILURE           (-1)
#define HDF_ERR_NOT_SUPPORT   (-2)
#define HDF_ERR_INVALID_PARAM (-3)

#define HDF_SENSOR_TYPE_ACCELEROMETER               1
#define HDF_SENSOR_TYPE_GYROSCOPE                   2
#define HDF_SENSOR_TYPE_AMBIENT_LIGHT               5
#define HDF_SENSOR_TYPE_MAGNETIC_FIELD              6
#define HDF_SENSOR_TYPE_BAROMETER                   8
#define HDF_SENSOR_TYPE_PROXIMITY                   12
#define HDF_SENSOR_TYPE_ORIENTATION                 256
#define HDF_SENSOR_TYPE_GRAVITY                     257
#define HDF_SENSOR_TYPE_LINEAR_ACCELERATION         258
#define HDF_SENSOR_TYPE_ROTATION_VECTOR             259
#define HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED 261
#define HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR        262
#define HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED      263
#define HDF_SENSOR_TYPE_PEDOMETER                   266
#define HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR 277

#define MODE_REALTIME  1
#define MODE_ON_CHANGE 2

struct SensorInformation {
    char     sensorName[32];
    char     vendorName[32];
    char     firmwareVersion[16];
    char     hardwareVersion[16];
    int32_t  sensorTypeId;
    int32_t  sensorId;
    float    maxRange;
    float    accuracy;
    float    power;
    int64_t  minDelay;
    int64_t  maxDelay;
    uint32_t fifoMaxEventCount;
    uint32_t reserved;
};

struct SensorEvents {
    int32_t  sensorId;
    int32_t  version;
    int64_t  timestamp;
    uint32_t option;
    int32_t  mode;
    uint8_t *data;
    uint32_t dataLen;
};

typedef int32_t (*RecordDataCallback)(const struct SensorEvents *event);

struct SensorInterface {
    int32_t (*GetAllSensors)(struct SensorInformation **sensorInfo, int32_t *count);
    int32_t (*Enable)(int32_t sensorId);
    int32_t (*Disable)(int32_t sensorId);
    int32_t (*SetBatch)(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval);
    int32_t (*SetMode)(int32_t sensorId, int32_t mode);
    int32_t (*SetOption)(int32_t sensorId, uint32_t option);
    int32_t (*Register)(int32_t groupId, RecordDataCallback cb);
    int32_t (*Unregister)(int32_t groupId, RecordDataCallback cb);
    int32_t (*ReadData)(int32_t sensorId, struct SensorEvents *event);
    int32_t (*SetSdcSensor)(int32_t sensorId, uint8_t enabled, int32_t rateLevel);
};

_Static_assert(sizeof(struct SensorInformation) == 144, "SensorInformation ABI mismatch");
_Static_assert(offsetof(struct SensorInformation, sensorTypeId) == 96, "sensorTypeId offset");
_Static_assert(offsetof(struct SensorInformation, minDelay) == 120, "minDelay offset");
_Static_assert(offsetof(struct SensorInformation, fifoMaxEventCount) == 136, "fifoMaxEventCount offset");
_Static_assert(offsetof(struct SensorEvents, data) == 24, "SensorEvents.data offset");
_Static_assert(offsetof(struct SensorEvents, dataLen) == 32, "SensorEvents.dataLen offset");
_Static_assert(sizeof(struct SensorInterface) == 80, "SensorInterface vtable size");

#define LOG_DOMAIN_SENSOR 0xD002516u
#define LOG_TAG_SENSOR    "dodge_sensor"

static void slog(LogLevel level, const char *fmt, ...) {
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    OH_LOG_Print(LOG_APP, level, LOG_DOMAIN_SENSOR, LOG_TAG_SENSOR, "%{public}s", msg);
}

/* ---- Qualcomm SSC/SEE QMI service 400 protocol ---- */

#define SNS_SERVICE                     400u
#define QMI_SNS_CLIENT_REQ              0x0020u
#define QMI_SNS_CLIENT_REPORT_IND       0x0021u
#define QMI_SNS_CLIENT_JUMBO_REPORT_IND 0x0022u
#define QMI_REQUEST                     0u
#define QMI_RESPONSE                    2u
#define QMI_INDICATION                  4u

#define MSG_DISABLE_REQ       10u
#define MSG_ERROR_EVENT       130u
#define MSG_SUID_REQ          512u
#define MSG_SUID_EVENT        768u
#define MSG_STD_SENSOR_CONFIG 513u
#define MSG_ON_CHANGE_CONFIG  514u
#define MSG_STD_SENSOR_EVENT  1025u
#define MSG_CAL_EVENT         1022u
#define MSG_PROXIMITY_EVENT   769u
#define MSG_STEP_EVENT        1028u

#define SUID_LOOKUP 0xababababababababULL

struct qmi_hdr {
    uint8_t  type;
    uint16_t txn;
    uint16_t msg;
    uint16_t len;
} __attribute__((packed));

struct pb_buf {
    uint8_t data[512];
    size_t  len;
};

static void pb_varint(struct pb_buf *p, uint64_t v) {
    do {
        if (p->len >= sizeof(p->data)) return;
        uint8_t b = (uint8_t)(v & 0x7fu);
        v >>= 7;
        p->data[p->len++] = b | (v ? 0x80u : 0u);
    } while (v);
}

static void pb_key(struct pb_buf *p, uint32_t field, uint32_t wire) {
    pb_varint(p, ((uint64_t)field << 3) | wire);
}

static void pb_uint(struct pb_buf *p, uint32_t field, uint64_t v) {
    pb_key(p, field, 0);
    pb_varint(p, v);
}

static void pb_fixed32(struct pb_buf *p, uint32_t field, uint32_t v) {
    pb_key(p, field, 5);
    if (p->len + 4 > sizeof(p->data)) return;
    v = htole32(v);
    memcpy(p->data + p->len, &v, 4);
    p->len += 4;
}

static void pb_fixed64(struct pb_buf *p, uint32_t field, uint64_t v) {
    pb_key(p, field, 1);
    if (p->len + 8 > sizeof(p->data)) return;
    v = htole64(v);
    memcpy(p->data + p->len, &v, 8);
    p->len += 8;
}

static void pb_float(struct pb_buf *p, uint32_t field, float fl) {
    uint32_t v;
    memcpy(&v, &fl, 4);
    pb_fixed32(p, field, v);
}

static void pb_bytes(struct pb_buf *p, uint32_t field, const void *d, size_t n) {
    pb_key(p, field, 2);
    pb_varint(p, n);
    if (p->len + n > sizeof(p->data)) return;
    memcpy(p->data + p->len, d, n);
    p->len += n;
}

static void pb_msg(struct pb_buf *p, uint32_t field, const struct pb_buf *m) {
    pb_bytes(p, field, m->data, m->len);
}

struct pb_field {
    uint32_t       num;
    uint32_t       wire;
    uint64_t       val;
    const uint8_t *data;
    size_t         len;
};

static int pb_rd_varint(const uint8_t **p, const uint8_t *end, uint64_t *v) {
    *v = 0;
    for (int sh = 0; sh < 64 && *p < end; sh += 7) {
        uint8_t b = *(*p)++;
        *v |= (uint64_t)(b & 0x7fu) << sh;
        if (!(b & 0x80u)) return 1;
    }
    return 0;
}

static int pb_next(const uint8_t **p, const uint8_t *end, struct pb_field *f) {
    uint64_t key = 0;
    if (*p >= end || !pb_rd_varint(p, end, &key)) return 0;
    f->num = (uint32_t)(key >> 3);
    f->wire = (uint32_t)(key & 7u);
    f->val = 0;
    f->data = NULL;
    f->len = 0;
    switch (f->wire) {
    case 0:
        return pb_rd_varint(p, end, &f->val);
    case 1:
        if (end - *p < 8) return 0;
        memcpy(&f->val, *p, 8);
        f->val = le64toh(f->val);
        *p += 8;
        return 1;
    case 5: {
        if (end - *p < 4) return 0;
        uint32_t v;
        memcpy(&v, *p, 4);
        f->val = le32toh(v);
        *p += 4;
        return 1;
    }
    case 2: {
        uint64_t n = 0;
        if (!pb_rd_varint(p, end, &n) || (uint64_t)(end - *p) < n) return 0;
        f->data = *p;
        f->len = (size_t)n;
        *p += n;
        return 1;
    }
    default:
        return 0;
    }
}

static void pb_floats(const struct pb_field *f, float *out, int *n, int max) {
    if (f->wire == 5 && *n < max) {
        uint32_t v = (uint32_t)f->val;
        memcpy(&out[(*n)++], &v, 4);
    } else if (f->wire == 2) {
        for (size_t i = 0; i + 4 <= f->len && *n < max; i += 4) {
            uint32_t v;
            memcpy(&v, f->data + i, 4);
            v = le32toh(v);
            memcpy(&out[(*n)++], &v, 4);
        }
    }
}

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static uint64_t timer_count(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
}

static uint64_t timer_hz(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

/* ---- Sensor catalog ---- */

enum src_id {
    SRC_ACCEL = 0,
    SRC_GYRO,
    SRC_GYRO_CAL,
    SRC_MAG,
    SRC_MAG_CAL,
    SRC_LIGHT,
    SRC_LIGHT_REAR,
    SRC_PROXIMITY,
    SRC_PRESSURE,
    SRC_GRAVITY,
    SRC_ROTV,
    SRC_GAME_RV,
    SRC_GEOMAG_RV,
    SRC_PEDOMETER,
    SRC_COUNT,
    SRC_NONE = SRC_COUNT
};

struct hub_source {
    const char *data_type;
    int         on_change;
    float       max_hz;
    int         wakeup;
    int         default_only;
    /* live state */
    int         known;
    uint64_t    suid_low;
    uint64_t    suid_high;
    int         active;
    float       active_hz;
};

static const struct hub_source g_sources_init[SRC_COUNT] = {
    [SRC_ACCEL]      = { "accel",              0, 200.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_GYRO]       = { "gyro",               0, 200.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_GYRO_CAL]   = { "gyro_cal",           1,   0.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_MAG]        = { "mag",                0, 100.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_MAG_CAL]    = { "mag_cal",            1,   0.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_LIGHT]      = { "ambient_light",      1,   0.0f, 0, 0, 0, 0, 0, 0, 0.0f },
    [SRC_LIGHT_REAR] = { "ambient_light_rear", 1,   0.0f, 0, 0, 0, 0, 0, 0, 0.0f },
    [SRC_PROXIMITY]  = { "proximity",          1,   0.0f, 1, 1, 0, 0, 0, 0, 0.0f },
    [SRC_PRESSURE]   = { "pressure",           0,  25.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_GRAVITY]    = { "gravity",            0, 200.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_ROTV]       = { "rotv",               0, 200.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_GAME_RV]    = { "game_rv",            0, 200.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_GEOMAG_RV]  = { "geomag_rv",          0, 100.0f, 0, 1, 0, 0, 0, 0, 0.0f },
    [SRC_PEDOMETER]  = { "pedometer",          1,   0.0f, 0, 1, 0, 0, 0, 0, 0.0f },
};

#define MS_NS                1000000LL
#define DEFAULT_SAMPLING_NS  (200LL * MS_NS)
#define PROXIMITY_NEAR       0.0f
#define PROXIMITY_FAR        5.0f

struct sensor_def {
    int32_t     type;
    const char *name;
    enum src_id src;
    enum src_id alt_src; /* fallback hub source if primary is absent */
    enum src_id cal;
    int32_t     mode;
    float       max_range;
    float       accuracy;
    float       power;
    int64_t     min_delay;
    int64_t     max_delay;
};

static const struct sensor_def g_sensors[] = {
    { HDF_SENSOR_TYPE_ACCELEROMETER,               "accelerometer",               SRC_ACCEL,     SRC_NONE,       SRC_NONE,     MODE_REALTIME,   78.4532f,     0.0024f, 0.15f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_GYROSCOPE,                   "gyroscope",                   SRC_GYRO,      SRC_NONE,       SRC_GYRO_CAL, MODE_REALTIME,   34.9066f,     0.0011f, 0.55f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_AMBIENT_LIGHT,               "ambient light",               SRC_LIGHT,     SRC_LIGHT_REAR, SRC_NONE,     MODE_ON_CHANGE,  65535.0f,     1.0f,    0.10f,  0,         0            },
    { HDF_SENSOR_TYPE_MAGNETIC_FIELD,              "magnetic field",              SRC_MAG,       SRC_NONE,       SRC_MAG_CAL,  MODE_REALTIME,   4912.0f,      0.15f,   0.90f, 10 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_BAROMETER,                   "barometer",                   SRC_PRESSURE,  SRC_NONE,       SRC_NONE,     MODE_REALTIME,   1260.0f,      0.01f,   0.01f, 40 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_PROXIMITY,                   "proximity",                   SRC_PROXIMITY, SRC_NONE,       SRC_NONE,     MODE_ON_CHANGE,  5.0f,         5.0f,    0.10f,  0,         0            },
    { HDF_SENSOR_TYPE_ORIENTATION,                 "orientation",                 SRC_ROTV,      SRC_NONE,       SRC_NONE,     MODE_REALTIME,   360.0f,       0.1f,    1.60f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_GRAVITY,                     "gravity",                     SRC_GRAVITY,   SRC_NONE,       SRC_NONE,     MODE_REALTIME,   9.80665f,     0.0024f, 0.70f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_LINEAR_ACCELERATION,         "linear acceleration",         SRC_GRAVITY,   SRC_NONE,       SRC_NONE,     MODE_REALTIME,   78.4532f,     0.0024f, 0.70f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_ROTATION_VECTOR,             "rotation vector",             SRC_ROTV,      SRC_NONE,       SRC_NONE,     MODE_REALTIME,   1.0f,         0.0001f, 1.60f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED, "magnetic field uncalibrated", SRC_MAG,       SRC_NONE,       SRC_MAG_CAL,  MODE_REALTIME,   4912.0f,      0.15f,   0.90f, 10 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR,        "game rotation vector",        SRC_GAME_RV,   SRC_NONE,       SRC_NONE,     MODE_REALTIME,   1.0f,         0.0001f, 0.70f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED,      "gyroscope uncalibrated",      SRC_GYRO,      SRC_NONE,       SRC_GYRO_CAL, MODE_REALTIME,   34.9066f,     0.0011f, 0.55f,  5 * MS_NS, 1000 * MS_NS },
    { HDF_SENSOR_TYPE_PEDOMETER,                   "pedometer",                   SRC_PEDOMETER, SRC_NONE,       SRC_NONE,     MODE_ON_CHANGE,  4294967296.0f,1.0f,    0.15f,  0,         0            },
    { HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, "geomagnetic rotation vector", SRC_GEOMAG_RV, SRC_NONE,       SRC_NONE,     MODE_REALTIME,   1.0f,         0.0001f, 1.10f, 10 * MS_NS, 1000 * MS_NS },
};

#define SENSOR_COUNT ((int)(sizeof(g_sensors) / sizeof(g_sensors[0])))
#define MAX_READINGS 64

struct reading {
    int32_t type;
    int32_t mode;
    int64_t time;
    int     n;
    float   v[6];
};

struct calibration {
    int   valid;
    float bias[3];
};

/* ---- Global state ---- */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t       g_worker;
static int             g_started = 0;
static volatile int    g_stop = 0;

static int      g_fd = -1;
static int      g_open_failed = 0;
static int      g_have_hub = 0;
static uint32_t g_hub_node = 0;
static uint32_t g_hub_port = 0;
static uint16_t g_txn = 1;

static struct hub_source g_sources[SRC_COUNT];
static int               g_enabled[SENSOR_COUNT];
static int64_t           g_sampling_ns[SENSOR_COUNT];
static int64_t           g_last_ns[SENSOR_COUNT];
static int64_t           g_src_last_ns[SRC_COUNT];
static int64_t           g_src_period_ns[SRC_COUNT];

static int64_t            g_now_ns = 0;
static uint64_t           g_now_count = 0;
static uint64_t           g_timer_hz = 19200000ULL;
static int64_t            g_event_ns = 0;
static int64_t            g_hub_since_ns = 0;
static int64_t            g_lookup_ns = 0;
static float              g_last_light = -1.0f;
static struct calibration g_gyro_cal;
static struct calibration g_mag_cal;

static RecordDataCallback       g_trad_cb = NULL;
static struct SensorInformation g_info_cache[SENSOR_COUNT];

static int find_sensor(int32_t type) {
    for (int i = 0; i < SENSOR_COUNT; i++) {
        if (g_sensors[i].type == type) return i;
    }
    return -1;
}

static enum src_id effective_src(int idx) {
    enum src_id primary = g_sensors[idx].src;
    enum src_id alt = g_sensors[idx].alt_src;
    if (g_sources[primary].known) return primary;
    if (alt != SRC_NONE && g_sources[alt].known) return alt;
    return primary;
}

static void orientation_from_quat(const float *q, float *out) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r1 = 2.0f * (x * y - z * w);
    const float r4 = 1.0f - 2.0f * (x * x + z * z);
    const float r6 = 2.0f * (x * z - y * w);
    const float r7 = 2.0f * (y * z + x * w);
    const float r8 = 1.0f - 2.0f * (x * x + y * y);
    const float deg = 57.29578f;
    float az = atan2f(r1, r4) * deg;
    if (az < 0.0f) az += 360.0f;
    float p = -r7;
    if (p < -1.0f) p = -1.0f;
    if (p > 1.0f) p = 1.0f;
    out[0] = az;
    out[1] = asinf(p) * deg;
    out[2] = atan2f(-r6, r8) * deg;
}

/* ---- QMI / QRTR TX (g_mu held) ---- */

static int send_sns_locked(uint64_t suid_low, uint64_t suid_high, uint32_t msg_id,
                           const struct pb_buf *payload, int wakeup) {
    if (g_fd < 0 || !g_have_hub) return 0;

    struct pb_buf suid = { {0}, 0 }, susp = { {0}, 0 }, req = { {0}, 0 }, msg = { {0}, 0 };
    pb_fixed64(&suid, 1, suid_low);
    pb_fixed64(&suid, 2, suid_high);
    pb_uint(&susp, 1, 1); /* client_proc = APSS */
    pb_uint(&susp, 2, wakeup ? 0 : 1);
    if (payload) pb_bytes(&req, 2, payload->data, payload->len);

    pb_msg(&msg, 1, &suid);
    pb_fixed32(&msg, 2, msg_id);
    pb_msg(&msg, 3, &susp);
    pb_msg(&msg, 4, &req);

    uint8_t out[640];
    uint16_t n = (uint16_t)msg.len;
    uint16_t tlv_len = htole16((uint16_t)(n + 2));
    uint16_t inner = htole16(n);
    struct qmi_hdr h;
    h.type = QMI_REQUEST;
    h.txn = htole16(g_txn++);
    h.msg = htole16(QMI_SNS_CLIENT_REQ);
    h.len = htole16((uint16_t)(3 + 2 + n));
    memcpy(out, &h, sizeof(h));
    out[7] = 0x01;
    memcpy(out + 8, &tlv_len, 2);
    memcpy(out + 10, &inner, 2);
    memcpy(out + 12, msg.data, n);

    struct sockaddr_qrtr to;
    memset(&to, 0, sizeof(to));
    to.sq_family = AF_QIPCRTR;
    to.sq_node = g_hub_node;
    to.sq_port = g_hub_port;
    if (sendto(g_fd, out, 12 + n, 0, (const struct sockaddr *)&to, sizeof(to)) < 0) {
        slog(LOG_ERROR, "QRTR sendto(msg=%u) failed: errno=%d", msg_id, errno);
        return 0;
    }
    return 1;
}

static void send_lookups_locked(void) {
    g_lookup_ns = now_ns();
    for (int s = 0; s < SRC_COUNT; s++) {
        if (g_sources[s].known) continue;
        struct pb_buf req = { {0}, 0 };
        pb_bytes(&req, 1, g_sources[s].data_type, strlen(g_sources[s].data_type));
        pb_uint(&req, 2, 1); /* register_updates */
        if (g_sources[s].default_only) pb_uint(&req, 3, 1);
        (void)send_sns_locked(SUID_LOOKUP, SUID_LOOKUP, MSG_SUID_REQ, &req, 0);
    }
}

static void sync_locked(void) {
    for (int s = 0; s < SRC_COUNT; s++) {
        struct hub_source *src = &g_sources[s];
        int want = 0;
        float hz = 0.0f;
        for (int i = 0; i < SENSOR_COUNT; i++) {
            if (!g_enabled[i]) continue;
            if ((int)g_sensors[i].cal == s) want = 1;
            if ((int)effective_src(i) == s) {
                want = 1;
                int64_t min_ns = g_sensors[i].min_delay > 0 ? g_sensors[i].min_delay : MS_NS;
                int64_t ns = g_sampling_ns[i] > min_ns ? g_sampling_ns[i] : min_ns;
                float req_hz = 1e9f / (float)ns;
                if (req_hz > hz) hz = req_hz;
            }
        }
        if (!src->known) continue;
        if (!want) {
            if (src->active && send_sns_locked(src->suid_low, src->suid_high, MSG_DISABLE_REQ, NULL, src->wakeup)) {
                src->active = 0;
            }
            continue;
        }
        if (src->on_change) {
            if (!src->active && send_sns_locked(src->suid_low, src->suid_high, MSG_ON_CHANGE_CONFIG, NULL, src->wakeup)) {
                src->active = 1;
            }
            continue;
        }
        if (hz < 1.0f) hz = 1.0f;
        if (hz > src->max_hz) hz = src->max_hz;
        if (src->active && src->active_hz == hz) continue;
        struct pb_buf cfg = { {0}, 0 };
        pb_float(&cfg, 1, hz);
        if (send_sns_locked(src->suid_low, src->suid_high, MSG_STD_SENSOR_CONFIG, &cfg, src->wakeup)) {
            src->active = 1;
            src->active_hz = hz;
        }
    }
}

static void forget_hub_locked(void) {
    g_have_hub = 0;
    for (int s = 0; s < SRC_COUNT; s++) {
        g_sources[s].known = 0;
        g_sources[s].active = 0;
    }
    g_gyro_cal.valid = 0;
    g_mag_cal.valid = 0;
}

/* ---- QMI / QRTR RX (g_mu held) ---- */

static int64_t sample_time_locked(uint64_t stamp) {
    int64_t age = (int64_t)(g_now_count - stamp);
    int64_t hz = (int64_t)g_timer_hz;
    if (stamp == 0 || hz <= 0 || age < 0 || age > 10 * hz) return g_now_ns;
    return g_now_ns - (age / hz) * 1000000000LL - (age % hz) * 1000000000LL / hz;
}

static void add_reading_locked(struct reading *out, int *out_cnt, int32_t type,
                               const float *v, int n) {
    if (*out_cnt >= MAX_READINGS) return;
    int i = find_sensor(type);
    if (i < 0 || !g_enabled[i]) return;

    enum src_id src = effective_src(i);
    if (g_sensors[i].mode == MODE_REALTIME) {
        int64_t half = g_src_period_ns[src] / 2;
        if (half <= 0 || half > g_sampling_ns[i] / 2) half = g_sampling_ns[i] / 10;
        if (g_last_ns[i] != 0 && g_event_ns - g_last_ns[i] + half < g_sampling_ns[i]) return;
    } else if (type == HDF_SENSOR_TYPE_AMBIENT_LIGHT) {
        if (g_last_ns[i] != 0 && v[0] == g_last_light && g_event_ns - g_last_ns[i] < 1000LL * MS_NS) {
            return;
        }
        g_last_light = v[0];
    }
    g_last_ns[i] = g_event_ns;

    struct reading *r = &out[(*out_cnt)++];
    memset(r, 0, sizeof(*r));
    r->type = type;
    r->mode = g_sensors[i].mode;
    r->time = g_event_ns;
    r->n = n;
    memcpy(r->v, v, (size_t)n * sizeof(float));
}

static void handle_suid_event_locked(const uint8_t *data, size_t len) {
    struct pb_field f, g;
    const uint8_t *p = data, *end = data + len;
    const uint8_t *name = NULL;
    size_t name_len = 0;
    int found = 0;
    uint64_t low = 0, high = 0;
    while (pb_next(&p, end, &f)) {
        if (f.num == 1 && f.wire == 2) {
            name = f.data;
            name_len = f.len;
        } else if (f.num == 2 && f.wire == 2 && !found) {
            const uint8_t *q = f.data;
            while (pb_next(&q, f.data + f.len, &g)) {
                if (g.num == 1) low = g.val;
                else if (g.num == 2) high = g.val;
            }
            found = 1;
        }
    }
    if (!name || !found) return;
    for (int s = 0; s < SRC_COUNT; s++) {
        if (strlen(g_sources[s].data_type) != name_len ||
            memcmp(g_sources[s].data_type, name, name_len) != 0) {
            continue;
        }
        if (g_sources[s].known && g_sources[s].suid_low == low && g_sources[s].suid_high == high) {
            return;
        }
        g_sources[s].known = 1;
        g_sources[s].suid_low = low;
        g_sources[s].suid_high = high;
        g_sources[s].active = 0;
        slog(LOG_INFO, "SSC hub found sensor \"%s\"", g_sources[s].data_type);
        sync_locked();
        return;
    }
}

static void handle_event_locked(enum src_id src, uint32_t msg_id,
                                const uint8_t *payload, size_t len,
                                struct reading *out, int *out_cnt) {
    if (msg_id == MSG_ERROR_EVENT) {
        slog(LOG_ERROR, "SSC hub error for \"%s\"", g_sources[src].data_type);
        return;
    }
    if (!payload) return;

    struct pb_field f;
    const uint8_t *p = payload, *end = payload + len;
    float v[16];
    memset(v, 0, sizeof(v));
    int n = 0;

    if (msg_id == MSG_CAL_EVENT && (src == SRC_GYRO_CAL || src == SRC_MAG_CAL)) {
        while (pb_next(&p, end, &f)) {
            if (f.num == 1) pb_floats(&f, v, &n, 3);
        }
        struct calibration *cal = (src == SRC_GYRO_CAL) ? &g_gyro_cal : &g_mag_cal;
        cal->valid = (n == 3);
        if (cal->valid) memcpy(cal->bias, v, sizeof(cal->bias));
        return;
    }
    if (msg_id == MSG_PROXIMITY_EVENT && src == SRC_PROXIMITY) {
        int near = 0;
        while (pb_next(&p, end, &f)) {
            if (f.num == 1 && f.wire == 0) near = (f.val == 1);
        }
        v[0] = near ? PROXIMITY_NEAR : PROXIMITY_FAR;
        add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_PROXIMITY, v, 1);
        return;
    }
    if (msg_id == MSG_STEP_EVENT && src == SRC_PEDOMETER) {
        while (pb_next(&p, end, &f)) {
            if (f.num == 1 && f.wire == 0) v[0] = (float)f.val;
        }
        add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_PEDOMETER, v, 1);
        return;
    }
    if (msg_id != MSG_STD_SENSOR_EVENT) return;

    while (pb_next(&p, end, &f)) {
        if (f.num == 1) pb_floats(&f, v, &n, 16);
    }

    switch (src) {
    case SRC_ACCEL:
        if (n >= 3) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_ACCELEROMETER, v, 3);
        break;
    case SRC_GYRO:
    case SRC_MAG:
        if (n >= 3) {
            const struct calibration *cal = (src == SRC_GYRO) ? &g_gyro_cal : &g_mag_cal;
            float b[3] = { 0.0f, 0.0f, 0.0f };
            if (cal->valid) memcpy(b, cal->bias, sizeof(b));
            float uncal[6] = { v[0], v[1], v[2], b[0], b[1], b[2] };
            float fixed[3] = { v[0] - b[0], v[1] - b[1], v[2] - b[2] };
            add_reading_locked(out, out_cnt,
                               src == SRC_GYRO ? HDF_SENSOR_TYPE_GYROSCOPE : HDF_SENSOR_TYPE_MAGNETIC_FIELD,
                               fixed, 3);
            add_reading_locked(out, out_cnt,
                               src == SRC_GYRO ? HDF_SENSOR_TYPE_GYROSCOPE_UNCALIBRATED : HDF_SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED,
                               uncal, 6);
        }
        break;
    case SRC_LIGHT:
    case SRC_LIGHT_REAR:
        if (n >= 1) {
            float light[3] = { v[0], 0.0f, 0.0f };
            add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_AMBIENT_LIGHT, light, 3);
        }
        break;
    case SRC_PRESSURE:
        if (n >= 1) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_BAROMETER, v, 1);
        break;
    case SRC_GRAVITY:
        if (n >= 3) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_GRAVITY, v, 3);
        if (n >= 6) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_LINEAR_ACCELERATION, v + 3, 3);
        break;
    case SRC_ROTV:
        if (n >= 4) {
            add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_ROTATION_VECTOR, v, 4);
            int oi = find_sensor(HDF_SENSOR_TYPE_ORIENTATION);
            if (oi >= 0 && g_enabled[oi]) {
                float angles[3];
                orientation_from_quat(v, angles);
                add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_ORIENTATION, angles, 3);
            }
        }
        break;
    case SRC_GAME_RV:
        if (n >= 4) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_GAME_ROTATION_VECTOR, v, 4);
        break;
    case SRC_GEOMAG_RV:
        if (n >= 4) add_reading_locked(out, out_cnt, HDF_SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, v, 4);
        break;
    default:
        break;
    }
}

static void handle_report_locked(const uint8_t *data, size_t len,
                                 struct reading *out, int *out_cnt) {
    uint64_t low = 0, high = 0;
    struct pb_field f, g;
    const uint8_t *p = data, *end = data + len;
    while (pb_next(&p, end, &f)) {
        if (f.num == 1 && f.wire == 2) {
            const uint8_t *q = f.data;
            while (pb_next(&q, f.data + f.len, &g)) {
                if (g.num == 1) low = g.val;
                else if (g.num == 2) high = g.val;
            }
        }
    }

    enum src_id src = SRC_NONE;
    if (low != SUID_LOOKUP || high != SUID_LOOKUP) {
        for (int s = 0; s < SRC_COUNT; s++) {
            if (g_sources[s].known && g_sources[s].suid_low == low && g_sources[s].suid_high == high) {
                src = (enum src_id)s;
                break;
            }
        }
        if (src == SRC_NONE) return;
    }

    p = data;
    while (pb_next(&p, end, &f)) {
        if (f.num != 2 || f.wire != 2) continue;
        uint32_t msg_id = 0;
        uint64_t stamp = 0;
        const uint8_t *payload = NULL;
        size_t payload_len = 0;
        const uint8_t *q = f.data;
        while (pb_next(&q, f.data + f.len, &g)) {
            if (g.num == 1) msg_id = (uint32_t)g.val;
            else if (g.num == 2 && g.wire == 1) stamp = g.val;
            else if (g.num == 3 && g.wire == 2) { payload = g.data; payload_len = g.len; }
        }
        if (src == SRC_NONE) {
            if (msg_id == MSG_SUID_EVENT && payload) {
                handle_suid_event_locked(payload, payload_len);
            }
        } else {
            g_event_ns = sample_time_locked(stamp);
            if (msg_id == MSG_STD_SENSOR_EVENT) {
                int64_t since = g_event_ns - g_src_last_ns[src];
                g_src_period_ns[src] = (g_src_last_ns[src] != 0 && since > 0 && since < 2000LL * MS_NS)
                                       ? since : 0;
                g_src_last_ns[src] = g_event_ns;
            }
            handle_event_locked(src, msg_id, payload, payload_len, out, out_cnt);
        }
    }
}

static void handle_qmi_locked(const uint8_t *data, size_t len,
                              struct reading *out, int *out_cnt) {
    if (len < sizeof(struct qmi_hdr)) return;
    struct qmi_hdr h;
    memcpy(&h, data, sizeof(h));
    uint16_t msg = le16toh(h.msg);
    const uint8_t *p = data + sizeof(h), *end = data + len;
    while (end - p >= 3) {
        uint8_t tp = p[0];
        uint16_t tl;
        memcpy(&tl, p + 1, 2);
        tl = le16toh(tl);
        p += 3;
        if (end - p < tl) return;
        if (h.type == QMI_INDICATION && tp == 0x02 && tl >= 2 &&
            (msg == QMI_SNS_CLIENT_REPORT_IND || msg == QMI_SNS_CLIENT_JUMBO_REPORT_IND)) {
            uint16_t inner;
            memcpy(&inner, p, 2);
            inner = le16toh(inner);
            if (inner <= tl - 2) {
                handle_report_locked(p + 2, inner, out, out_cnt);
            }
        }
        p += tl;
    }
}

static void handle_ctrl_locked(const uint8_t *data, size_t len) {
    struct qrtr_ctrl_pkt pkt;
    if (len < sizeof(pkt)) return;
    memcpy(&pkt, data, sizeof(pkt));
    uint32_t cmd = le32toh(pkt.cmd);
    uint32_t svc = le32toh(pkt.server.service);
    uint32_t node = le32toh(pkt.server.node);
    uint32_t port = le32toh(pkt.server.port);
    if (svc != SNS_SERVICE) return;
    if (cmd == QRTR_TYPE_NEW_SERVER && !g_have_hub) {
        forget_hub_locked();
        g_hub_node = node;
        g_hub_port = port;
        g_have_hub = 1;
        g_hub_since_ns = now_ns();
        slog(LOG_INFO, "connected to SSC hub at QRTR %u:%u", node, port);
        send_lookups_locked();
    } else if (cmd == QRTR_TYPE_DEL_SERVER && g_have_hub &&
               node == g_hub_node && port == g_hub_port) {
        slog(LOG_WARN, "SSC hub went away (ADSP restart)");
        forget_hub_locked();
    }
}

static int open_qrtr(void) {
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (!g_open_failed) {
            slog(LOG_ERROR, "socket(AF_QIPCRTR) failed: errno=%d", errno);
            g_open_failed = 1;
        }
        return 0;
    }
    struct sockaddr_qrtr self;
    socklen_t slen = sizeof(self);
    memset(&self, 0, sizeof(self));
    if (getsockname(fd, (struct sockaddr *)&self, &slen) < 0) {
        close(fd);
        return 0;
    }
    struct qrtr_ctrl_pkt pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.cmd = htole32(QRTR_TYPE_NEW_LOOKUP);
    pkt.server.service = htole32(SNS_SERVICE);
    self.sq_port = QRTR_PORT_CTRL;
    if (sendto(fd, &pkt, sizeof(pkt), 0, (const struct sockaddr *)&self, sizeof(self)) < 0) {
        slog(LOG_ERROR, "QRTR lookup sendto failed: errno=%d", errno);
        close(fd);
        return 0;
    }
    pthread_mutex_lock(&g_mu);
    g_fd = fd;
    g_open_failed = 0;
    pthread_mutex_unlock(&g_mu);
    return 1;
}

static void *worker_main(void *arg) {
    (void)arg;
    uint8_t *buf = (uint8_t *)malloc(65536u);
    if (!buf) return NULL;

    while (!__atomic_load_n(&g_stop, __ATOMIC_SEQ_CST)) {
        if (g_fd < 0 && !open_qrtr()) {
            sleep(1);
            continue;
        }

        pthread_mutex_lock(&g_mu);
        if (g_have_hub) {
            int missing = 0;
            for (int s = 0; s < SRC_COUNT; s++) {
                if (!g_sources[s].known) { missing = 1; break; }
            }
            int64_t now = now_ns();
            int64_t wait = (now - g_hub_since_ns < 120000LL * MS_NS) ? (5000LL * MS_NS) : (60000LL * MS_NS);
            if (missing && now - g_lookup_ns >= wait) send_lookups_locked();
        }
        int fd = g_fd;
        pthread_mutex_unlock(&g_mu);

        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 500) <= 0) continue;

        struct sockaddr_qrtr from;
        socklen_t flen = sizeof(from);
        ssize_t n = recvfrom(fd, buf, 65536u, 0, (struct sockaddr *)&from, &flen);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            slog(LOG_ERROR, "QRTR recvfrom failed: errno=%d", errno);
            pthread_mutex_lock(&g_mu);
            close(g_fd);
            g_fd = -1;
            forget_hub_locked();
            pthread_mutex_unlock(&g_mu);
            continue;
        }

        struct reading readings[MAX_READINGS];
        int rcnt = 0;
        RecordDataCallback cb = NULL;

        pthread_mutex_lock(&g_mu);
        g_now_ns = now_ns();
        g_now_count = timer_count();
        if (from.sq_port == QRTR_PORT_CTRL) {
            handle_ctrl_locked(buf, (size_t)n);
        } else if (g_have_hub && from.sq_node == g_hub_node && from.sq_port == g_hub_port) {
            handle_qmi_locked(buf, (size_t)n, readings, &rcnt);
        }
        if (rcnt > 0) cb = g_trad_cb;
        pthread_mutex_unlock(&g_mu);

        if (cb) {
            for (int i = 0; i < rcnt; i++) {
                struct SensorEvents ev;
                memset(&ev, 0, sizeof(ev));
                ev.sensorId = readings[i].type;
                ev.version = 0;
                ev.timestamp = readings[i].time;
                ev.option = 0;
                ev.mode = readings[i].mode;
                ev.data = (uint8_t *)readings[i].v;
                ev.dataLen = (uint32_t)((size_t)readings[i].n * sizeof(float));
                (void)cb(&ev);
            }
        }
    }

    free(buf);
    return NULL;
}

/* ---- OpenHarmony HAL SensorInterface methods ---- */

static int32_t hal_get_all_sensors(struct SensorInformation **sensorInfo, int32_t *count) {
    if (!sensorInfo || !count) return HDF_ERR_INVALID_PARAM;

    pthread_mutex_lock(&g_mu);
    int settled = g_have_hub && (now_ns() - g_hub_since_ns >= 120000LL * MS_NS);
    int any = 0;
    for (int s = 0; s < SRC_COUNT; s++) {
        if (g_sources[s].known) { any = 1; break; }
    }

    int out_n = 0;
    for (int i = 0; i < SENSOR_COUNT; i++) {
        const struct sensor_def *d = &g_sensors[i];
        int avail = g_sources[d->src].known || (d->alt_src != SRC_NONE && g_sources[d->alt_src].known);
        if (settled && any && !avail) continue;

        struct SensorInformation *info = &g_info_cache[out_n++];
        memset(info, 0, sizeof(*info));
        strncpy(info->sensorName, d->name, sizeof(info->sensorName) - 1);
        strncpy(info->vendorName, "Qualcomm SSC (infiniti)", sizeof(info->vendorName) - 1);
        strncpy(info->firmwareVersion, "1.0", sizeof(info->firmwareVersion) - 1);
        strncpy(info->hardwareVersion, "1.0", sizeof(info->hardwareVersion) - 1);
        info->sensorTypeId = d->type;
        info->sensorId = d->type;
        info->maxRange = d->max_range;
        info->accuracy = d->accuracy;
        info->power = d->power;
        info->minDelay = d->min_delay;
        info->maxDelay = d->max_delay;
        info->fifoMaxEventCount = 0;
        info->reserved = 0;
    }
    pthread_mutex_unlock(&g_mu);

    *sensorInfo = g_info_cache;
    *count = out_n;
    slog(LOG_INFO, "GetAllSensors -> %d sensors (hub=%d)", out_n, any);
    return HDF_SUCCESS;
}

static int32_t hal_switch(int32_t sensorId, int on) {
    pthread_mutex_lock(&g_mu);
    int i = find_sensor(sensorId);
    if (i < 0) {
        pthread_mutex_unlock(&g_mu);
        return HDF_ERR_NOT_SUPPORT;
    }
    g_enabled[i] = on;
    g_last_ns[i] = 0;
    sync_locked();
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t hal_enable(int32_t sensorId) { return hal_switch(sensorId, 1); }
static int32_t hal_disable(int32_t sensorId) { return hal_switch(sensorId, 0); }

static int32_t hal_set_batch(int32_t sensorId, int64_t samplingInterval, int64_t reportInterval) {
    (void)reportInterval;
    pthread_mutex_lock(&g_mu);
    int i = find_sensor(sensorId);
    if (i < 0) {
        pthread_mutex_unlock(&g_mu);
        return HDF_ERR_NOT_SUPPORT;
    }
    g_sampling_ns[i] = (samplingInterval > 0) ? samplingInterval : DEFAULT_SAMPLING_NS;
    sync_locked();
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t hal_set_mode(int32_t sensorId, int32_t mode) {
    (void)mode;
    return find_sensor(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
}

static int32_t hal_set_option(int32_t sensorId, uint32_t option) {
    (void)option;
    return find_sensor(sensorId) < 0 ? HDF_ERR_NOT_SUPPORT : HDF_SUCCESS;
}

static int32_t hal_register(int32_t groupId, RecordDataCallback cb) {
    if (!cb) return HDF_ERR_INVALID_PARAM;
    if (groupId != 0) return HDF_SUCCESS;
    pthread_mutex_lock(&g_mu);
    g_trad_cb = cb;
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t hal_unregister(int32_t groupId, RecordDataCallback cb) {
    (void)cb;
    if (groupId != 0) return HDF_SUCCESS;
    pthread_mutex_lock(&g_mu);
    g_trad_cb = NULL;
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t hal_read_data(int32_t sensorId, struct SensorEvents *event) {
    (void)sensorId; (void)event;
    return HDF_ERR_NOT_SUPPORT;
}

static int32_t hal_set_sdc(int32_t sensorId, uint8_t enabled, int32_t rateLevel) {
    (void)sensorId; (void)enabled; (void)rateLevel;
    return HDF_ERR_NOT_SUPPORT;
}

static struct SensorInterface g_iface = {
    .GetAllSensors = hal_get_all_sensors,
    .Enable        = hal_enable,
    .Disable       = hal_disable,
    .SetBatch      = hal_set_batch,
    .SetMode       = hal_set_mode,
    .SetOption     = hal_set_option,
    .Register      = hal_register,
    .Unregister    = hal_unregister,
    .ReadData      = hal_read_data,
    .SetSdcSensor  = hal_set_sdc,
};

__attribute__((visibility("default")))
const struct SensorInterface *NewSensorInterfaceInstance(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_started) {
        memcpy(g_sources, g_sources_init, sizeof(g_sources));
        for (int i = 0; i < SENSOR_COUNT; i++) {
            g_enabled[i] = 0;
            g_sampling_ns[i] = DEFAULT_SAMPLING_NS;
            g_last_ns[i] = 0;
        }
        memset(g_src_last_ns, 0, sizeof(g_src_last_ns));
        memset(g_src_period_ns, 0, sizeof(g_src_period_ns));
        g_timer_hz = timer_hz();
        if (g_timer_hz == 0) g_timer_hz = 19200000ULL;
        __atomic_store_n(&g_stop, 0, __ATOMIC_SEQ_CST);
        if (pthread_create(&g_worker, NULL, worker_main, NULL) == 0) {
            g_started = 1;
        } else {
            slog(LOG_ERROR, "pthread_create for SSC worker failed");
        }
    }
    pthread_mutex_unlock(&g_mu);
    return &g_iface;
}

__attribute__((visibility("default")))
int32_t FreeSensorInterfaceInstance(void) {
    pthread_mutex_lock(&g_mu);
    int running = g_started;
    g_started = 0;
    pthread_mutex_unlock(&g_mu);

    if (running) {
        __atomic_store_n(&g_stop, 1, __ATOMIC_SEQ_CST);
        pthread_join(g_worker, NULL);
    }

    pthread_mutex_lock(&g_mu);
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    forget_hub_locked();
    g_trad_cb = NULL;
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

__attribute__((visibility("default")))
void SensorDevRegisterDump(void) {
    /* Optional HDF dump hook called by stock libhdi_sensor_impl.z.so::Init() */
}
