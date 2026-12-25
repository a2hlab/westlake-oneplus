/*
 * vendorGnssAdapter.so for OnePlus 13 (CPH2653 / SM8750 / dodge).
 *
 * Implements OpenHarmony 7.0's GNSS vendor HDI interface (exported symbol
 * "GnssVendorInterface") directly over Linux AF_QIPCRTR (QRTR) QMI LOC
 * service 0x10 on the SM8750 modem (4080000.remoteproc-mss).
 *
 * SM8750-specific QMI LOC requirements (verified against stock libloc_api_v02.so):
 *   1. Register as master client first: QMI_LOC_REGISTER_MASTER_CLIENT_REQ_V02
 *      (0x00BA, TLV 0x01 = 0xBAABCDEF).
 *   2. Register events (0x0021) including optional TLV 0x10 = "MHAL",
 *      TLV 0x11 = uint32(1), TLV 0x12 = uint8(0); omitting them returns
 *      QMI_ERR_INVALID_ARG (0x30) on SM8750.
 *   3. Unlock GNSS engine on enable: QMI_LOC_SET_ENGINE_LOCK_REQ_V02
 *      (0x003A, TLV 0x01 = 1 [NONE]), and re-lock (4 [ALL]) on disable.
 *
 * All OH 7.0.0.38 ABI struct sizes and offsets are verified with _Static_assert
 * against stock /vendor/lib64/vendorGnssAdapter.so.
 */
#include <errno.h>
#include <hilog/log.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define GNSS_DOMAIN 0xD002511u
#define GNSS_TAG    "DodgeGnss"
#define LOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO,  GNSS_DOMAIN, GNSS_TAG, fmt, ##__VA_ARGS__)
#define LOGE(fmt, ...) OH_LOG_Print(LOG_APP, LOG_ERROR, GNSS_DOMAIN, GNSS_TAG, fmt, ##__VA_ARGS__)

/* -------------------------------------------------------------------------
 * OpenHarmony 7.0.0.38 location_vendor_lib.h ABI (verified via _Static_assert)
 * ------------------------------------------------------------------------- */
#define GNSS_SATELLITE_MAX 128u

#define GNSS_LOC_LAT_VALID         (1u << 0)
#define GNSS_LOC_LON_VALID         (1u << 1)
#define GNSS_LOC_ALT_VALID         (1u << 2)
#define GNSS_LOC_SPEED_VALID       (1u << 3)
#define GNSS_LOC_BEARING_VALID     (1u << 4)
#define GNSS_LOC_HACC_VALID        (1u << 5)
#define GNSS_LOC_VACC_VALID        (1u << 6)
#define GNSS_LOC_SACC_VALID        (1u << 7)
#define GNSS_LOC_BACC_VALID        (1u << 8)
#define GNSS_LOC_TIME_VALID        (1u << 9)
#define GNSS_LOC_BOOTTIME_VALID    (1u << 10)

enum {
    GNSS_STATUS_NONE             = 0,
    GNSS_STATUS_NAVIGATING_BEGIN = 1,
    GNSS_STATUS_NAVIGATING_END   = 2,
    GNSS_STATUS_POWER_ON         = 3,
    GNSS_STATUS_POWER_OFF        = 4,
};

struct gnss_location {
    size_t   size;
    uint32_t field_validity;
    uint32_t _pad0;
    double   latitude;
    double   longitude;
    double   altitude;
    float    speed;
    float    bearing;
    float    horizontal_accuracy;
    float    vertical_accuracy;
    float    speed_accuracy;
    float    bearing_accuracy;
    int64_t  time_for_fix;
    uint64_t time_since_boot;
    uint64_t time_uncertainty;
};

struct gnss_sv_info {
    size_t   size;
    int16_t  satellite_id;
    uint8_t  constellation;
    uint8_t  _pad0;
    float    cn0;
    float    elevation;
    float    azimuth;
    float    carrier_frequency;
    uint32_t additional_info;
};

struct gnss_satellite_status {
    size_t              size;
    uint32_t            satellites_num;
    uint32_t            _pad0;
    struct gnss_sv_info list[GNSS_SATELLITE_MAX];
};

struct gnss_basic_cb {
    size_t size;
    void (*location_update)(struct gnss_location *loc);
    void (*working_status_update)(uint16_t *status);
    void (*satellite_status_update)(struct gnss_satellite_status *sats);
    void (*nmea_update)(int64_t timestamp, const char *nmea, int length);
    void (*capabilities_update)(uint32_t caps);
    void (*request_ref_info)(uint32_t type);
    void (*request_ephemeris)(void);
    void (*gnss_ni_notify)(void *ni);
};

struct gnss_callback_struct {
    size_t               size;
    struct gnss_basic_cb gnss_cb;
    void                *gnss_measurement_cb;
};

struct gnss_vendor_interface {
    size_t size;
    int (*enable_gnss)(struct gnss_callback_struct *cb);
    int (*disable_gnss)(void);
    int (*start_gnss)(uint32_t category);
    int (*stop_gnss)(uint32_t category);
    int (*inject_ref_info)(int category, void *info);
    int (*set_config_para)(void *para);
    void (*remove_aux_data)(uint16_t flags);
    int (*inject_ext_ephemeris)(char *data, int length);
    int (*get_cached_locations_size)(void);
    void (*flush_cached_locations)(void);
    const void *(*get_module_iface)(int iface);
};

struct gnss_vendor_device {
    size_t size;
    const struct gnss_vendor_interface *(*get_gnss_interface)(void);
};

_Static_assert(sizeof(struct gnss_location) == 88, "GnssLocation must be 88 bytes");
_Static_assert(offsetof(struct gnss_location, latitude) == 16, "latitude offset");
_Static_assert(offsetof(struct gnss_location, speed) == 40, "speed offset");
_Static_assert(offsetof(struct gnss_location, horizontal_accuracy) == 48, "hacc offset");
_Static_assert(offsetof(struct gnss_location, time_for_fix) == 64, "timeForFix offset");
_Static_assert(offsetof(struct gnss_location, time_since_boot) == 72, "timeSinceBoot offset");
_Static_assert(sizeof(struct gnss_sv_info) == 32, "SatelliteStatusInfo must be 32 bytes");
_Static_assert(sizeof(struct gnss_satellite_status) == 4112, "GnssSatelliteStatus must be 4112 bytes");
_Static_assert(sizeof(struct gnss_callback_struct) == 88, "GnssCallbackStruct must be 88 bytes");
_Static_assert(offsetof(struct gnss_callback_struct, gnss_cb) + offsetof(struct gnss_basic_cb, location_update) == 16, "locationUpdate offset");
_Static_assert(offsetof(struct gnss_callback_struct, gnss_cb) + offsetof(struct gnss_basic_cb, working_status_update) == 24, "workingStatus offset");
_Static_assert(offsetof(struct gnss_callback_struct, gnss_cb) + offsetof(struct gnss_basic_cb, satellite_status_update) == 32, "satelliteStatus offset");
_Static_assert(offsetof(struct gnss_callback_struct, gnss_cb) + offsetof(struct gnss_basic_cb, nmea_update) == 40, "nmeaUpdate offset");
_Static_assert(sizeof(struct gnss_vendor_interface) == 96, "GnssVendorInterface must be 96 bytes");
_Static_assert(sizeof(struct gnss_vendor_device) == 16, "GnssVendorDevice must be 16 bytes");

/* -------------------------------------------------------------------------
 * Linux AF_QIPCRTR & QMI LOC v02 wire definitions
 * ------------------------------------------------------------------------- */
#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

struct dodge_sockaddr_qrtr {
    unsigned short sq_family;
    uint32_t       sq_node;
    uint32_t       sq_port;
};

struct dodge_qrtr_ctrl_pkt {
    uint32_t cmd;
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
} __attribute__((packed));

struct qmi_hdr {
    uint8_t  type;
    uint16_t txn;
    uint16_t msg_id;
    uint16_t len;
} __attribute__((packed));

#define QRTR_PORT_CTRL             0xfffffffeu
#define QRTR_TYPE_NEW_SERVER       4u
#define QRTR_TYPE_NEW_LOOKUP       10u
#define QMI_SERVICE_LOC            0x10u

#define QMI_TYPE_REQ               0u
#define QMI_TYPE_RESP              2u
#define QMI_TYPE_IND               4u

#define LOC_REG_EVENTS             0x0021u
#define LOC_START                  0x0022u
#define LOC_STOP                   0x0023u
#define LOC_POSITION_REPORT_IND    0x0024u
#define LOC_GNSS_SV_INFO_IND       0x0025u
#define LOC_NMEA_IND               0x0026u
#define LOC_ENGINE_STATE_IND       0x002Bu
#define LOC_SET_ENGINE_LOCK        0x003Au
#define LOC_SET_OPERATION_MODE     0x004Au
#define LOC_REGISTER_MASTER_CLIENT 0x00BAu

#define LOC_MASTER_KEY             0xBAABCDEFu
#define LOC_EVENT_POS              (1ull << 0)
#define LOC_EVENT_SV               (1ull << 1)
#define LOC_EVENT_NMEA             (1ull << 2)
#define LOC_EVENT_ENGINE_STATE     (1ull << 7)
#define LOC_EVENT_FIX_SESSION      (1ull << 8)
#define LOC_LOCK_NONE              1u
#define LOC_LOCK_ALL               4u
#define LOC_OP_STANDALONE          4u
#define LOC_SESSION_SUCCESS        0u
#define LOC_SESSION_IN_PROGRESS    1u
#define LOC_SESSION_ID             1u

static struct gnss_callback_struct g_cb;
static int g_have_cb = 0;
static int g_fd = -1;
static int g_stop_pipe[2] = { -1, -1 };
static struct dodge_sockaddr_qrtr g_loc;
static pthread_t g_reader;
static int g_reader_running = 0;
static uint16_t g_txn = 1;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct gnss_satellite_status g_sats;

static uint64_t boot_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int64_t real_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void notify_status(uint16_t st) {
    if (g_have_cb && g_cb.gnss_cb.working_status_update) {
        g_cb.gnss_cb.working_status_update(&st);
    }
}

struct qmi_msg {
    uint8_t buf[512];
    size_t  len;
};

static void msg_begin(struct qmi_msg *m) {
    m->len = sizeof(struct qmi_hdr);
}

static void msg_tlv(struct qmi_msg *m, uint8_t type, const void *val, uint16_t len) {
    if (m->len + 3u + len > sizeof(m->buf)) return;
    m->buf[m->len] = type;
    memcpy(m->buf + m->len + 1u, &len, 2);
    if (len) memcpy(m->buf + m->len + 3u, val, len);
    m->len += 3u + len;
}

static int qmi_request(uint16_t msg_id, struct qmi_msg *m) {
    pthread_mutex_lock(&g_lock);
    struct qmi_hdr h = { QMI_TYPE_REQ, g_txn++, msg_id, (uint16_t)(m->len - sizeof(struct qmi_hdr)) };
    memcpy(m->buf, &h, sizeof(h));
    int fd = g_fd;
    pthread_mutex_unlock(&g_lock);
    if (fd < 0) return -1;
    if (sendto(fd, m->buf, m->len, 0, (const struct sockaddr *)&g_loc, sizeof(g_loc)) < 0) {
        LOGE("send 0x%{public}04x failed errno=%{public}d", msg_id, errno);
        return -1;
    }
    return 0;
}

static const uint8_t *find_tlv(const uint8_t *body, size_t len, uint8_t type, uint16_t *out_len) {
    size_t off = 0;
    while (off + 3u <= len) {
        uint16_t l;
        memcpy(&l, body + off + 1u, 2);
        if (off + 3u + l > len) return NULL;
        if (body[off] == type) {
            *out_len = l;
            return body + off + 3u;
        }
        off += 3u + l;
    }
    return NULL;
}

static int get_u32(const uint8_t *b, size_t l, uint8_t t, uint32_t *out) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(b, l, t, &tl);
    if (!v || tl < 4) return 0;
    memcpy(out, v, 4);
    return 1;
}

static int get_u64(const uint8_t *b, size_t l, uint8_t t, uint64_t *out) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(b, l, t, &tl);
    if (!v || tl < 8) return 0;
    memcpy(out, v, 8);
    return 1;
}

static int get_f32(const uint8_t *b, size_t l, uint8_t t, float *out) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(b, l, t, &tl);
    if (!v || tl < 4) return 0;
    memcpy(out, v, 4);
    return 1;
}

static int get_f64(const uint8_t *b, size_t l, uint8_t t, double *out) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(b, l, t, &tl);
    if (!v || tl < 8) return 0;
    memcpy(out, v, 8);
    return 1;
}

static void on_position_report(const uint8_t *body, size_t len) {
    uint32_t status = 0xffffffffu;
    double lat = 0.0, lon = 0.0;
    if (!get_u32(body, len, 0x01, &status) || status != LOC_SESSION_SUCCESS ||
        !get_f64(body, len, 0x10, &lat) || !get_f64(body, len, 0x11, &lon)) {
        return;
    }
    struct gnss_location loc;
    memset(&loc, 0, sizeof(loc));
    loc.size = sizeof(loc);
    loc.latitude = lat;
    loc.longitude = lon;
    loc.field_validity = GNSS_LOC_LAT_VALID | GNSS_LOC_LON_VALID;

    float f = 0.0f;
    uint64_t utc = 0;
    if (get_f32(body, len, 0x1A, &f)) { loc.altitude = f; loc.field_validity |= GNSS_LOC_ALT_VALID; }
    if (get_f32(body, len, 0x12, &f)) { loc.horizontal_accuracy = f; loc.field_validity |= GNSS_LOC_HACC_VALID; }
    if (get_f32(body, len, 0x1C, &f)) { loc.vertical_accuracy = f; loc.field_validity |= GNSS_LOC_VACC_VALID; }
    if (get_f32(body, len, 0x18, &f)) { loc.speed = f; loc.field_validity |= GNSS_LOC_SPEED_VALID; }
    if (get_f32(body, len, 0x19, &f)) { loc.speed_accuracy = f; loc.field_validity |= GNSS_LOC_SACC_VALID; }
    if (get_f32(body, len, 0x20, &f)) { loc.bearing = f; loc.field_validity |= GNSS_LOC_BEARING_VALID; }
    if (get_f32(body, len, 0x21, &f)) { loc.bearing_accuracy = f; loc.field_validity |= GNSS_LOC_BACC_VALID; }
    loc.time_for_fix = get_u64(body, len, 0x25, &utc) ? (int64_t)utc : real_time_ms();
    loc.field_validity |= GNSS_LOC_TIME_VALID;
    loc.time_since_boot = boot_time_ns();
    loc.field_validity |= GNSS_LOC_BOOTTIME_VALID;

    LOGI("fix accuracy=%.0fm", loc.horizontal_accuracy);
    if (g_have_cb && g_cb.gnss_cb.location_update) {
        g_cb.gnss_cb.location_update(&loc);
    }
}

static void on_nmea(const uint8_t *body, size_t len) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(body, len, 0x01, &tl);
    if (!v || tl == 0) return;
    char s[256];
    size_t n = tl < sizeof(s) - 1u ? tl : sizeof(s) - 1u;
    memcpy(s, v, n);
    s[n] = '\0';
    if (g_have_cb && g_cb.gnss_cb.nmea_update) {
        g_cb.gnss_cb.nmea_update(real_time_ms(), s, (int)strlen(s));
    }
}

static void on_sv_info(const uint8_t *body, size_t len) {
    uint16_t tl = 0;
    const uint8_t *v = find_tlv(body, len, 0x10, &tl);
    if (!v || tl < 1) {
        /* Empty SV epoch */
        memset(&g_sats, 0, sizeof(g_sats));
        g_sats.size = sizeof(g_sats);
        if (g_have_cb && g_cb.gnss_cb.satellite_status_update) {
            g_cb.gnss_cb.satellite_status_update(&g_sats);
        }
        return;
    }
    /* QMI LOC SV info TLV 0x10: uint8 count + count * qmiLocSvInfoStructT_v02 (37 B) */
    uint8_t cnt = v[0];
    size_t pos = 1;
    memset(&g_sats, 0, sizeof(g_sats));
    g_sats.size = sizeof(g_sats);
    for (uint8_t i = 0; i < cnt && g_sats.satellites_num < GNSS_SATELLITE_MAX; i++) {
        if (pos + 37u > tl) break;
        const uint8_t *e = v + pos;
        uint32_t valid_mask = 0, system = 0;
        uint16_t sv_id = 0;
        float elev = 0.0f, azim = 0.0f, snr = 0.0f;
        memcpy(&valid_mask, e + 0, 4);
        memcpy(&system, e + 4, 4);
        memcpy(&sv_id, e + 8, 2);
        memcpy(&elev, e + 24, 4);
        memcpy(&azim, e + 28, 4);
        memcpy(&snr, e + 32, 4);
        struct gnss_sv_info *dst = &g_sats.list[g_sats.satellites_num++];
        dst->size = sizeof(*dst);
        dst->satellite_id = (int16_t)sv_id;
        dst->constellation = (system == 1) ? 1 : (system == 2) ? 3 :
                             (system == 3) ? 6 : (system == 4) ? 5 :
                             (system == 5) ? 4 : 0;
        dst->elevation = (valid_mask & 0x20u) ? elev : 0.0f;
        dst->azimuth = (valid_mask & 0x40u) ? azim : 0.0f;
        dst->cn0 = (valid_mask & 0x80u) ? snr : 0.0f;
        pos += 37u;
    }
    if (g_have_cb && g_cb.gnss_cb.satellite_status_update) {
        g_cb.gnss_cb.satellite_status_update(&g_sats);
    }
}

static void *reader_thread(void *arg) {
    (void)arg;
    uint8_t buf[4096];
    struct pollfd fds[2] = {
        { .fd = g_fd, .events = POLLIN },
        { .fd = g_stop_pipe[0], .events = POLLIN },
    };
    LOGI("reader running");
    for (;;) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[1].revents) break;
        if (!(fds[0].revents & POLLIN)) continue;

        ssize_t n = recv(g_fd, buf, sizeof(buf), 0);
        if (n < (ssize_t)sizeof(struct qmi_hdr)) continue;
        struct qmi_hdr h;
        memcpy(&h, buf, sizeof(h));
        const uint8_t *body = buf + sizeof(h);
        size_t len = (size_t)n - sizeof(h);
        if (h.len < len) len = h.len;

        if (h.type == QMI_TYPE_RESP) {
            uint16_t tl = 0;
            const uint8_t *rv = find_tlv(body, len, 0x02, &tl);
            if (rv && tl >= 4) {
                uint16_t r[2];
                memcpy(r, rv, 4);
                if (r[0] != 0) {
                    LOGE("req 0x%{public}04x failed err=%{public}u", h.msg_id, r[1]);
                }
            }
        } else if (h.type == QMI_TYPE_IND) {
            if (h.msg_id == LOC_POSITION_REPORT_IND) {
                on_position_report(body, len);
            } else if (h.msg_id == LOC_GNSS_SV_INFO_IND) {
                on_sv_info(body, len);
            } else if (h.msg_id == LOC_NMEA_IND) {
                on_nmea(body, len);
            } else if (h.msg_id == LOC_ENGINE_STATE_IND) {
                uint32_t st = 0;
                if (get_u32(body, len, 0x01, &st)) {
                    LOGI("engine %{public}s", st == 1 ? "on" : "off");
                    notify_status(st == 1 ? GNSS_STATUS_POWER_ON : GNSS_STATUS_POWER_OFF);
                }
            }
        }
    }
    LOGI("reader stopped");
    return NULL;
}

static int find_loc_service(int fd) {
    struct dodge_sockaddr_qrtr me;
    socklen_t sl = sizeof(me);
    if (getsockname(fd, (struct sockaddr *)&me, &sl) < 0) return 0;
    struct dodge_sockaddr_qrtr ns = { AF_QIPCRTR, me.sq_node, QRTR_PORT_CTRL };
    struct dodge_qrtr_ctrl_pkt pkt = { QRTR_TYPE_NEW_LOOKUP, QMI_SERVICE_LOC, 0, 0, 0 };
    if (sendto(fd, &pkt, sizeof(pkt), 0, (const struct sockaddr *)&ns, sizeof(ns)) < 0) return 0;

    struct pollfd p = { .fd = fd, .events = POLLIN };
    int found = 0;
    while (poll(&p, 1, 3000) > 0) {
        struct dodge_qrtr_ctrl_pkt r;
        if (recv(fd, &r, sizeof(r), 0) < (ssize_t)sizeof(r) || r.cmd != QRTR_TYPE_NEW_SERVER) continue;
        if (r.service == 0 && r.node == 0 && r.port == 0) break;
        if (r.service == QMI_SERVICE_LOC && !found) {
            g_loc.sq_family = AF_QIPCRTR;
            g_loc.sq_node = r.node;
            g_loc.sq_port = r.port;
            found = 1;
        }
    }
    return found;
}

static int dodge_enable_gnss(struct gnss_callback_struct *cb) {
    if (cb) {
        g_cb = *cb;
        g_have_cb = 1;
    }
    if (g_fd >= 0) return 0;

    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        LOGE("AF_QIPCRTR socket failed errno=%{public}d", errno);
        return -1;
    }
    if (!find_loc_service(fd)) {
        LOGE("QMI LOC service 0x10 not found on QRTR");
        close(fd);
        return -1;
    }
    LOGI("QMI LOC found at node=%{public}u port=%{public}u", g_loc.sq_node, g_loc.sq_port);

    if (pipe(g_stop_pipe) != 0) {
        close(fd);
        return -1;
    }
    g_fd = fd;
    if (pthread_create(&g_reader, NULL, reader_thread, NULL) == 0) {
        g_reader_running = 1;
    }

    struct qmi_msg m;
    /* 1. Register as QMI LOC master client (SM8750 prerequisite) */
    msg_begin(&m);
    uint32_t mkey = LOC_MASTER_KEY;
    msg_tlv(&m, 0x01, &mkey, sizeof(mkey));
    qmi_request(LOC_REGISTER_MASTER_CLIENT, &m);
    usleep(100000);

    /* 2. Register events with MHAL client descriptors required by SM8750 */
    msg_begin(&m);
    uint64_t mask = LOC_EVENT_POS | LOC_EVENT_SV | LOC_EVENT_NMEA |
                    LOC_EVENT_ENGINE_STATE | LOC_EVENT_FIX_SESSION;
    uint32_t v11 = 1u;
    uint8_t v12 = 0u;
    msg_tlv(&m, 0x01, &mask, sizeof(mask));
    msg_tlv(&m, 0x10, "MHAL", 4);
    msg_tlv(&m, 0x11, &v11, sizeof(v11));
    msg_tlv(&m, 0x12, &v12, sizeof(v12));
    qmi_request(LOC_REG_EVENTS, &m);

    /* 3. Standalone operation mode */
    msg_begin(&m);
    uint32_t op = LOC_OP_STANDALONE;
    msg_tlv(&m, 0x01, &op, sizeof(op));
    qmi_request(LOC_SET_OPERATION_MODE, &m);

    /* 4. Unlock GNSS engine */
    msg_begin(&m);
    uint32_t lk = LOC_LOCK_NONE;
    msg_tlv(&m, 0x01, &lk, sizeof(lk));
    qmi_request(LOC_SET_ENGINE_LOCK, &m);
    usleep(100000);

    if (g_have_cb && g_cb.gnss_cb.capabilities_update) {
        g_cb.gnss_cb.capabilities_update(0);
    }
    return 0;
}

static int dodge_start_gnss(uint32_t category) {
    (void)category;
    struct qmi_msg m;
    msg_begin(&m);
    uint8_t sid = LOC_SESSION_ID;
    uint32_t rec = 1u, inter = 1u, interval = 1000u;
    msg_tlv(&m, 0x01, &sid, sizeof(sid));
    msg_tlv(&m, 0x10, &rec, sizeof(rec));
    msg_tlv(&m, 0x12, &inter, sizeof(inter));
    msg_tlv(&m, 0x13, &interval, sizeof(interval));
    int rc = qmi_request(LOC_START, &m);
    LOGI("start_gnss rc=%{public}d", rc);
    notify_status(GNSS_STATUS_NAVIGATING_BEGIN);
    return rc;
}

static int dodge_stop_gnss(uint32_t category) {
    (void)category;
    struct qmi_msg m;
    msg_begin(&m);
    uint8_t sid = LOC_SESSION_ID;
    msg_tlv(&m, 0x01, &sid, sizeof(sid));
    int rc = qmi_request(LOC_STOP, &m);
    LOGI("stop_gnss rc=%{public}d", rc);
    notify_status(GNSS_STATUS_NAVIGATING_END);
    return rc;
}

static int dodge_disable_gnss(void) {
    if (g_fd < 0) return 0;
    dodge_stop_gnss(0);

    struct qmi_msg m;
    msg_begin(&m);
    uint32_t lk = LOC_LOCK_ALL;
    msg_tlv(&m, 0x01, &lk, sizeof(lk));
    qmi_request(LOC_SET_ENGINE_LOCK, &m);

    if (g_reader_running) {
        char c = 1;
        (void)write(g_stop_pipe[1], &c, 1);
        pthread_join(g_reader, NULL);
        g_reader_running = 0;
    }
    pthread_mutex_lock(&g_lock);
    close(g_fd);
    g_fd = -1;
    pthread_mutex_unlock(&g_lock);
    close(g_stop_pipe[0]);
    close(g_stop_pipe[1]);
    g_stop_pipe[0] = g_stop_pipe[1] = -1;
    notify_status(GNSS_STATUS_POWER_OFF);
    return 0;
}

static int dodge_inject_ref(int cat, void *info) { (void)cat; (void)info; return 0; }
static int dodge_set_config(void *para) { (void)para; return 0; }
static void dodge_remove_aux(uint16_t flags) { (void)flags; }
static int dodge_inject_eph(char *d, int l) { (void)d; (void)l; return 0; }
static int dodge_cached_size(void) { return 0; }
static void dodge_flush_cached(void) {}
static const void *dodge_get_module(int iface) { (void)iface; return NULL; }

static const struct gnss_vendor_interface g_iface = {
    .size = sizeof(struct gnss_vendor_interface),
    .enable_gnss = dodge_enable_gnss,
    .disable_gnss = dodge_disable_gnss,
    .start_gnss = dodge_start_gnss,
    .stop_gnss = dodge_stop_gnss,
    .inject_ref_info = dodge_inject_ref,
    .set_config_para = dodge_set_config,
    .remove_aux_data = dodge_remove_aux,
    .inject_ext_ephemeris = dodge_inject_eph,
    .get_cached_locations_size = dodge_cached_size,
    .flush_cached_locations = dodge_flush_cached,
    .get_module_iface = dodge_get_module,
};

static const struct gnss_vendor_interface *dodge_get_gnss_interface(void) {
    return &g_iface;
}

__attribute__((visibility("default")))
const struct gnss_vendor_device GnssVendorInterface = {
    .size = sizeof(struct gnss_vendor_device),
    .get_gnss_interface = dodge_get_gnss_interface,
};
