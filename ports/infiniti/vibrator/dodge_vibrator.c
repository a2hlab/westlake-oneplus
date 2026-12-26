/*
 * libhdi_vibrator.z.so for OnePlus 13 (dodge / SM8750) under OpenHarmony 7.0.
 *
 * Replaces stock drivers/peripheral/vibrator/hal (which talks to OHOS's
 * in-kernel hdf_misc_vibrator driver) while keeping stock
 * libhdi_vibrator_impl.z.so and libvibrator_interface_service_2.0.z.so intact.
 *
 * Drives the OnePlus 13 linear resonant actuator (PMIH010x qcom-hv-haptics,
 * Linux EV_FF force feedback with FF_CONSTANT + FF_GAIN intensity modulation).
 *
 * Struct layout and method table offsets verified against OH 7.0.0.38's
 * /vendor/lib64/libhdi_vibrator.z.so and libhdi_vibrator_impl.z.so.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define HDF_SUCCESS           0
#define HDF_FAILURE           (-1)
#define HDF_ERR_NOT_SUPPORT   (-2)
#define HDF_ERR_INVALID_PARAM (-3)

#define VIB_MIN_MS            10u
#define VIB_MAX_MS            15000u
#define VIB_DEFAULT_INTENSITY 65u
#define VIB_STARTUP_MS        15

struct VibratorInfo {
    uint8_t  isSupportIntensity;
    uint8_t  isSupportFrequency;
    uint16_t intensityMaxValue;
    uint16_t intensityMinValue;
    int16_t  frequencyMaxValue;
    int16_t  frequencyMinValue;
};

struct EffectInfo {
    int32_t duration;
    uint8_t isSupportEffect;
};

struct VibratorInterface {
    int32_t (*StartOnce)(uint32_t duration);
    int32_t (*Start)(const char *effectType);
    int32_t (*Stop)(int32_t mode);
    int32_t (*GetVibratorInfo)(struct VibratorInfo **vibratorInfo);
    int32_t (*EnableVibratorModulation)(uint32_t duration, uint16_t intensity, int16_t frequency);
    int32_t (*EnableCompositeEffect)(void *effect);
    int32_t (*GetEffectInfo)(const char *effectType, struct EffectInfo *info);
    int32_t (*IsVibratorRunning)(uint8_t *state);
    int32_t (*PlayHapticPattern)(void *pkg);
    int32_t (*GetHapticCapacity)(void *cap);
    int32_t (*GetHapticStartUpTime)(int32_t mode, int32_t *time);
};

struct preset_entry {
    const char *name;
    uint32_t    ms;
    uint16_t    intensity; /* 1..100 */
};

static const struct preset_entry g_presets[] = {
    { "haptic.clock.timer",      1500, 75 },
    { "haptic.default.effect",    300, 65 },
    { "haptic.fail",               60, 75 },
    { "haptic.charging",           80, 60 },
    { "haptic.calib.charge",       80, 60 },
    { "haptic.threshold",          30, 55 },
    { "haptic.common.threshold",   30, 55 },
    { "haptic.slide",              18, 40 },
    { "haptic.slide.light",        15, 30 },
    { "haptic.long_press.light",   40, 45 },
    { "haptic.long_press.medium",  55, 65 },
    { "haptic.long_press.heavy",   70, 85 },
    { "haptic.long_press_light",   40, 45 },
    { "haptic.long_press_medium",  55, 65 },
    { "haptic.long_press_heavy",   70, 85 },
    { "haptic.effect.hard",        40, 85 },
    { "haptic.effect.soft",        25, 45 },
    { "haptic.effect.sharp",       20, 65 },
    { "haptic.notice.success",    100, 60 },
    { "haptic.notice.fail",       180, 75 },
    { "haptic.notice.warning",    400, 80 },
};

static struct VibratorInfo g_info = {
    .isSupportIntensity = 1,
    .isSupportFrequency = 0,
    .intensityMaxValue = 100,
    .intensityMinValue = 1,
    .frequencyMaxValue = 0,
    .frequencyMinValue = 0,
};

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int      g_fd = -1;
static int      g_eff_id = -1;
static uint64_t g_end_ms = 0;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static const struct preset_entry *find_preset(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(g_presets) / sizeof(g_presets[0]); i++) {
        if (strcmp(g_presets[i].name, name) == 0) return &g_presets[i];
    }
    return NULL;
}

static int ensure_open_locked(void) {
    if (g_fd >= 0) return 0;
    for (int i = 0; i < 32; i++) {
        char path[48];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        char name[128];
        memset(name, 0, sizeof(name));
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strstr(name, "qcom-hv-haptics") != NULL) {
            g_fd = fd;
            g_eff_id = -1;
            return 0;
        }
        close(fd);
    }
    return -1;
}

static void stop_locked(void) {
    if (g_fd >= 0 && g_eff_id >= 0) {
        struct input_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = EV_FF;
        ev.code = (uint16_t)g_eff_id;
        ev.value = 0;
        (void)write(g_fd, &ev, sizeof(ev));
        (void)ioctl(g_fd, EVIOCRMFF, g_eff_id);
        g_eff_id = -1;
    }
    g_end_ms = 0;
}

static int play_locked(uint32_t duration_ms, uint16_t intensity) {
    if (ensure_open_locked() != 0) return HDF_FAILURE;
    if (duration_ms < VIB_MIN_MS) duration_ms = VIB_MIN_MS;
    if (duration_ms > VIB_MAX_MS) duration_ms = VIB_MAX_MS;
    if (intensity < 1) intensity = 1;
    if (intensity > 100) intensity = 100;

    stop_locked();

    /* Scale 1..100 intensity to Linux FF_GAIN range [0x1400 .. 0xFFFF]. */
    uint32_t gain_val = 0x1400u + ((uint32_t)(intensity - 1u) * (0xFFFFu - 0x1400u)) / 99u;
    struct input_event gain;
    memset(&gain, 0, sizeof(gain));
    gain.type = EV_FF;
    gain.code = FF_GAIN;
    gain.value = (int32_t)gain_val;
    (void)write(g_fd, &gain, sizeof(gain));

    struct ff_effect eff;
    memset(&eff, 0, sizeof(eff));
    eff.type = FF_CONSTANT;
    eff.id = -1;
    eff.replay.length = (uint16_t)duration_ms;
    eff.replay.delay = 0;
    eff.u.constant.level = (int16_t)((intensity * 0x7FFFu) / 100u);

    if (ioctl(g_fd, EVIOCSFF, &eff) < 0) {
        close(g_fd);
        g_fd = -1;
        return HDF_FAILURE;
    }

    struct input_event play;
    memset(&play, 0, sizeof(play));
    play.type = EV_FF;
    play.code = (uint16_t)eff.id;
    play.value = 1;
    if (write(g_fd, &play, sizeof(play)) != (ssize_t)sizeof(play)) {
        (void)ioctl(g_fd, EVIOCRMFF, eff.id);
        return HDF_FAILURE;
    }

    g_eff_id = eff.id;
    g_end_ms = now_ms() + (uint64_t)duration_ms;
    return HDF_SUCCESS;
}

static int32_t vib_start_once(uint32_t duration) {
    if (duration == 0) return HDF_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    int32_t rc = play_locked(duration, VIB_DEFAULT_INTENSITY);
    pthread_mutex_unlock(&g_mu);
    return rc;
}

static int32_t vib_start(const char *effectType) {
    const struct preset_entry *p = find_preset(effectType);
    if (!p) return HDF_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    int32_t rc = play_locked(p->ms, p->intensity);
    pthread_mutex_unlock(&g_mu);
    return rc;
}

static int32_t vib_stop(int32_t mode) {
    (void)mode;
    pthread_mutex_lock(&g_mu);
    stop_locked();
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t vib_get_info(struct VibratorInfo **vibratorInfo) {
    if (!vibratorInfo) return HDF_ERR_INVALID_PARAM;
    *vibratorInfo = &g_info;
    return HDF_SUCCESS;
}

static int32_t vib_enable_modulation(uint32_t duration, uint16_t intensity, int16_t frequency) {
    (void)frequency;
    if (duration == 0 || intensity < 1 || intensity > 100) return HDF_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    int32_t rc = play_locked(duration, intensity);
    pthread_mutex_unlock(&g_mu);
    return rc;
}

static int32_t vib_enable_composite(void *effect) {
    (void)effect;
    return HDF_ERR_NOT_SUPPORT;
}

static int32_t vib_get_effect_info(const char *effectType, struct EffectInfo *info) {
    if (!effectType || !info) return HDF_ERR_INVALID_PARAM;
    const struct preset_entry *p = find_preset(effectType);
    if (p) {
        info->duration = (int32_t)p->ms;
        info->isSupportEffect = 1;
    } else {
        info->duration = 0;
        info->isSupportEffect = 0;
    }
    return HDF_SUCCESS;
}

static int32_t vib_is_running(uint8_t *state) {
    if (!state) return HDF_ERR_INVALID_PARAM;
    pthread_mutex_lock(&g_mu);
    *state = (g_eff_id >= 0 && now_ms() < g_end_ms) ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}

static int32_t vib_play_pattern(void *pkg) {
    (void)pkg;
    return HDF_ERR_NOT_SUPPORT;
}

static int32_t vib_get_capacity(void *cap) {
    (void)cap;
    return HDF_ERR_NOT_SUPPORT;
}

static int32_t vib_get_startup_time(int32_t mode, int32_t *time) {
    (void)mode;
    if (!time) return HDF_ERR_INVALID_PARAM;
    *time = VIB_STARTUP_MS;
    return HDF_SUCCESS;
}

static struct VibratorInterface g_iface = {
    .StartOnce                = vib_start_once,
    .Start                    = vib_start,
    .Stop                     = vib_stop,
    .GetVibratorInfo          = vib_get_info,
    .EnableVibratorModulation = vib_enable_modulation,
    .EnableCompositeEffect    = vib_enable_composite,
    .GetEffectInfo            = vib_get_effect_info,
    .IsVibratorRunning        = vib_is_running,
    .PlayHapticPattern        = vib_play_pattern,
    .GetHapticCapacity        = vib_get_capacity,
    .GetHapticStartUpTime     = vib_get_startup_time,
};

const struct VibratorInterface *NewVibratorInterfaceInstance(void) {
    return &g_iface;
}

int32_t FreeVibratorInterfaceInstance(void) {
    pthread_mutex_lock(&g_mu);
    stop_locked();
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    pthread_mutex_unlock(&g_mu);
    return HDF_SUCCESS;
}
