/*
 * dodge-audiod: OnePlus 13 (CPH2653 / SM8750) AudioReach bridge daemon.
 *
 * Runs inside the read-only Android chroot (/vendor/android/system) where stock
 * Qualcomm AudioReach libraries (libagm.so, libar-gsl.so, libar-acdb.so,
 * libar-gpr.so, libagmmixer.so, libtinyalsa.so) operate completely in-process
 * with zero Binder/HIDL dependencies.
 *
 * Launching with LD_PRELOAD=/vendor/lib64/libagm.so (and linking libagm.so
 * first in DT_NEEDED) places libagm.so in bionic's global symbol group before
 * libtinyalsa.so dlopens libagm_mixer_plugin.so and libagm_pcm_plugin.so, so
 * all agm_* calls resolve in-process to libagm.so instead of binder-backed
 * libagmclient.so.
 *
 * Exposes a minimal Unix domain socket (/dev/dodge_audio.sock) consumed by
 * OpenHarmony's libaudio_render_adapter.z.so and libaudio_capture_adapter.z.so.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "dodge_audio_proto.h"

/* -------------------------------------------------------------------------
 * Minimal Linux/Bionic AArch64 ABI declarations (compiled without Android NDK)
 * ------------------------------------------------------------------------- */
typedef int64_t ssize_t;
typedef uint32_t socklen_t;
typedef uint32_t mode_t;
typedef uint64_t pthread_t;
typedef struct { char opaque[64]; } bionic_mutex_t;
typedef struct { char opaque[64]; } bionic_attr_t;

struct sockaddr_un {
    uint16_t sun_family;
    char     sun_path[108];
};

#define AF_UNIX         1
#define SOCK_STREAM     1
#define MSG_NOSIGNAL    0x4000
#define SIGPIPE         13
#define SIGTERM         15
#define SIGINT          2
#define SIG_IGN         ((void (*)(int))1)
#define F_OK            0
#define O_WRONLY        1
#define EINTR           4
#define PTHREAD_CREATE_DETACHED 1

extern void __libc_init(void *raw_args, void (*onexit)(void),
                        int (*slingshot)(int, char **, char **),
                        const void *structors) __attribute__((noreturn));
extern int *__errno(void);
extern int open(const char *path, int flags, ...);
extern int access(const char *path, int mode);
extern int unlink(const char *path);
extern int chmod(const char *path, mode_t mode);
extern int usleep(uint32_t usec);
extern int socket(int domain, int type, int protocol);
extern int bind(int fd, const void *addr, socklen_t len);
extern int listen(int fd, int backlog);
extern int accept(int fd, void *addr, socklen_t *len);
extern ssize_t recv(int fd, void *buf, size_t len, int flags);
extern ssize_t send(int fd, const void *buf, size_t len, int flags);
extern ssize_t write(int fd, const void *buf, size_t len);
extern int close(int fd);
extern void (*signal(int sig, void (*handler)(int)))(int);
extern void *malloc(size_t size);
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern char *strncpy(char *dst, const char *src, size_t n);
extern char *getenv(const char *name);
extern int snprintf(char *buf, size_t size, const char *fmt, ...);
extern int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
extern int pthread_mutex_init(bionic_mutex_t *m, const void *attr);
extern int pthread_mutex_lock(bionic_mutex_t *m);
extern int pthread_mutex_unlock(bionic_mutex_t *m);
extern int pthread_attr_init(bionic_attr_t *attr);
extern int pthread_attr_setdetachstate(bionic_attr_t *attr, int state);
extern int pthread_attr_destroy(bionic_attr_t *attr);
extern int pthread_create(pthread_t *t, const bionic_attr_t *attr,
                          void *(*fn)(void *), void *arg);

/* Bionic dynamic executable entry point */
__attribute__((used)) const void *const g_bionic_structors[4] = { 0, 0, 0, 0 };
int main(int argc, char **argv);

__asm__(
    ".text\n"
    ".globl _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "  mov x0, sp\n"
    "  mov x1, #0\n"
    "  adrp x2, main\n"
    "  add x2, x2, :lo12:main\n"
    "  adrp x3, g_bionic_structors\n"
    "  add x3, x3, :lo12:g_bionic_structors\n"
    "  bl __libc_init\n"
);

/* -------------------------------------------------------------------------
 * Stock Qualcomm AGM / TinyALSA / agmmixer declarations (from vendor/lib64)
 * ------------------------------------------------------------------------- */
struct mixer;
struct mixer_ctl;
struct pcm;

struct device_config {
    char     name[80];
    uint32_t rate;
    uint32_t ch;
    uint32_t bits;
    int32_t  format;
};

struct pcm_config {
    uint32_t channels;
    uint32_t rate;
    uint32_t period_size;
    uint32_t period_count;
    int32_t  format;
    uint32_t start_threshold;
    uint32_t stop_threshold;
    uint32_t silence_threshold;
    uint32_t silence_size;
    int32_t  avail_min;
};

#define PCM_OUT            0x00000000u
#define PCM_IN             0x10000000u
#define PCM_FORMAT_S16_LE  0

/* AudioReach card/device & Graph Key-Values from /odm/etc/usecaseKvManager.xml */
#define AGM_CARD           100
#define AGM_PLAY_DEV       100
#define AGM_CAP_DEV        101

#define SPK_INTF           "MI2S-LPAIF-RX-SECONDARY"
#define SPK_DKV            0xA2000001u /* DEVICERX - SPEAKER */
#define EAR_DKV            0xA2000004u /* DEVICERX - HANDSET (top aw882xx Receiver) */
#define HPH_INTF           "CODEC_DMA-LPAIF_RXTX-RX-0"
#define HPH_DKV            0xA2000002u /* DEVICERX - HEADPHONES (WCD939x) */
#define BT_RX_INTF         "BTFM_PROXY-RX-0"
#define BT_RX_DKV          0xA2000003u /* DEVICERX - BT_RX (SCO) */
#define SPK_DPPKV          0xAC000002u /* DEVICEPP_RX - DEVICEPP_RX_AUDIO_MBDRC */
#define SPK_SKV            0xA100000Eu /* STREAMRX - PCM_LL_PLAYBACK */
#define SPK_IKV            1u          /* INSTANCE_1 */
#define TAG_DEVICE_MFC     0xC0000019u /* MODULE_ID_MFC before I2S_SINK */

#define MIC_INTF           "CODEC_DMA-LPAIF_RXTX-TX-3"
#define MIC_DKV            0xA3000001u /* DEVICETX - SPEAKER_MIC */
#define HSMIC_DKV          0xA3000003u /* DEVICETX - HEADPHONE_MIC */
#define BT_TX_INTF         "BTFM_PROXY-TX-0"
#define BT_TX_DKV          0xA3000002u /* DEVICETX - BT_TX (SCO) */
#define MIC_SKV            0xB1000001u /* STREAMTX - PCM_RECORD */
#define MIC_IKV            1u          /* INSTANCE_1 */

extern int agm_init(void);
extern int agm_deinit(void);

extern struct mixer *mixer_open(unsigned int card);
extern void mixer_close(struct mixer *mixer);
extern struct mixer_ctl *mixer_get_ctl_by_name(struct mixer *mixer, const char *name);
extern int mixer_ctl_set_enum_by_string(struct mixer_ctl *ctl, const char *str);
extern int mixer_ctl_set_value(struct mixer_ctl *ctl, unsigned int id, int value);

extern int set_agm_device_media_config(struct mixer *mixer, const char *intf,
                                       struct device_config *cfg);
extern int set_agm_audio_intf_metadata(struct mixer *mixer, const char *intf,
                                       uint32_t dkv, uint32_t dir, uint32_t rate,
                                       uint32_t bits, uint32_t skv);
extern int set_agm_stream_metadata(struct mixer *mixer, int dev, uint32_t skv,
                                   uint32_t dir, uint32_t stream_type, uint32_t ikv);
extern int set_agm_capture_stream_metadata(struct mixer *mixer, int dev, uint32_t skv,
                                           uint32_t dir, uint32_t stream_type, uint32_t ikv);
extern int set_agm_streamdevice_metadata(struct mixer *mixer, int dev, uint32_t skv,
                                         uint32_t dir, uint32_t stream_type,
                                         const char *intf, uint32_t dppkv);
extern int connect_agm_audio_intf_to_stream(struct mixer *mixer, int dev,
                                            const char *intf, uint32_t mode,
                                            uint32_t connect);
extern int agm_mixer_get_miid(struct mixer *mixer, int dev, const char *intf,
                              uint32_t mode, uint32_t tag, uint32_t *miid);
extern int configure_mfc(struct mixer *mixer, int dev, const char *intf,
                         uint32_t tag, uint32_t mode, uint32_t rate,
                         uint32_t ch, uint32_t bits, uint32_t miid);

extern struct pcm *pcm_open(unsigned int card, unsigned int device,
                            unsigned int flags, struct pcm_config *config);
extern int pcm_is_ready(struct pcm *pcm);
extern int pcm_start(struct pcm *pcm);
extern int pcm_stop(struct pcm *pcm);
extern int pcm_close(struct pcm *pcm);
extern int pcm_write(struct pcm *pcm, const void *data, unsigned int count);
extern int pcm_read(struct pcm *pcm, void *data, unsigned int count);
extern const char *pcm_get_error(struct pcm *pcm);

/* -------------------------------------------------------------------------
 * Logging (quiet by default; set DODGE_AUDIOD_VERBOSE=1 for AGM debug logs)
 * ------------------------------------------------------------------------- */
static int g_verbose = 0;

static void dlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(buf) - 1) n = (int)(sizeof(buf) - 2);
        buf[n++] = '\n';
        (void)write(2, buf, (size_t)n);
        int kfd = open("/dev/kmsg", O_WRONLY);
        if (kfd >= 0) {
            (void)write(kfd, buf, (size_t)n);
            close(kfd);
        }
    }
}

/* Intercept Android liblog calls inside chroot so fatal AGM errors are visible */
int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    if (!g_verbose && prio < 6) return 0;
    char msg[512], line[640];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    va_end(ap);
    int n = snprintf(line, sizeof(line), "[agm %d/%s] %s\n", prio, tag ? tag : "?", msg);
    if (n > 0) {
        if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);
        (void)write(2, line, (size_t)n);
    }
    return 0;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    if (!g_verbose && prio < 6) return 0;
    char msg[512], line[640];
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    int n = snprintf(line, sizeof(line), "[agm %d/%s] %s\n", prio, tag ? tag : "?", msg);
    if (n > 0) {
        if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);
        (void)write(2, line, (size_t)n);
    }
    return 0;
}

int __android_log_buf_print(int buf_id, int prio, const char *tag, const char *fmt, ...) {
    (void)buf_id;
    if (!g_verbose && prio < 6) return 0;
    char msg[512], line[640];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    va_end(ap);
    int n = snprintf(line, sizeof(line), "[agm %d/%s] %s\n", prio, tag ? tag : "?", msg);
    if (n > 0) {
        if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);
        (void)write(2, line, (size_t)n);
    }
    return 0;
}

int __android_log_write(int prio, const char *tag, const char *text) {
    if (!g_verbose && prio < 6) return 0;
    char line[640];
    int n = snprintf(line, sizeof(line), "[agm %d/%s] %s\n", prio, tag ? tag : "?", text ? text : "");
    if (n > 0) {
        if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);
        (void)write(2, line, (size_t)n);
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Hardware ALSA card 0 mixer routes (/odm/etc/mixer_paths.xml)
 * ------------------------------------------------------------------------- */
struct ctl_step {
    const char *name;
    const char *enum_val; /* non-NULL => enum string */
    int         int_val;  /* used when enum_val == NULL */
};

static const struct ctl_step g_spk_route[] = {
    { "Speaker_Mute_Switch", "Off",    0 },
    { "aw_dev_0_prof",       "Music",  0 },
    { "aw_dev_1_prof",       "Music",  0 },
    { "aw_dev_0_volume",     NULL,     0 },
    { "aw_dev_1_volume",     NULL,     0 },
    { "aw_dev_0_switch",     "Enable", 0 },
    { "aw_dev_1_switch",     "Enable", 0 },
};

static const struct ctl_step g_earpiece_route[] = {
    { "Speaker_Mute_Switch", "Off",      0 },
    { "aw_dev_1_switch",     "Disable",  0 },
    { "aw_dev_0_prof",       "Receiver", 0 },
    { "aw_dev_0_volume",     NULL,       0 },
    { "aw_dev_0_switch",     "Enable",   0 },
};

static const struct ctl_step g_headset_route[] = {
    { "aw_dev_0_switch",      "Disable",      0 },
    { "aw_dev_1_switch",      "Disable",      0 },
    { "RX_HPH_PWR_MODE",      "LOHIFI",       0 },
    { "RX HPH Mode",          "CLS_H_HIFI",   0 },
    { "RX_MACRO RX0 MUX",     "AIF1_PB",      0 },
    { "RX_MACRO RX1 MUX",     "AIF1_PB",      0 },
    { "RX INT0_1 MIX1 INP0",  "RX0",          0 },
    { "RX INT1_1 MIX1 INP0",  "RX1",          0 },
    { "RX INT0 DEM MUX",      "CLSH_DSM_OUT", 0 },
    { "RX INT1 DEM MUX",      "CLSH_DSM_OUT", 0 },
    { "HPHL Compander",       NULL,           1 },
    { "HPHR Compander",       NULL,           1 },
    { "HPHL XTALK",           NULL,           1 },
    { "HPHR XTALK",           NULL,           1 },
    { "HPHL_RDAC Switch",     NULL,           1 },
    { "HPHR_RDAC Switch",     NULL,           1 },
    { "RX_RX0 Digital Volume", NULL,          82 },
    { "RX_RX1 Digital Volume", NULL,          82 },
    { "HPHL Volume",          NULL,           16 },
    { "HPHR Volume",          NULL,           16 },
};

static const struct ctl_step g_headset_mic_route[] = {
    { "TX DEC0 MUX",            "SWR_MIC",     0 },
    { "TX SMIC MUX0",           "SWR_MIC5",    0 },
    { "DEC0_BCS Switch",        NULL,          1 },
    { "TX_AIF1_CAP Mixer DEC0", NULL,          1 },
    { "ADC2 MUX",               "CH2_AMIC2",   0 },
    { "ADC2 ChMap",             "SWRM_TX2_CH2", 0 },
    { "MBHC ChMap",             "SWRM_TX1_CH3", 0 },
    { "TX1 MODE",               "ADC_LP",      0 },
    { "BCS Channel",            "CH2",         0 },
    { "ADC2_MIXER Switch",      NULL,          1 },
    { "AMIC2_MIXER Switch",     NULL,          1 },
    { "ADC2 Volume",            NULL,          10 },
    { "TX_DEC0 Volume",         NULL,          84 },
};

static int find_usb_audio_card(int is_capture) {
    for (int card = 1; card <= 7; card++) {
        char path[48];
        snprintf(path, sizeof(path), "/dev/snd/pcmC%dD0%c", card, is_capture ? 'c' : 'p');
        if (access(path, F_OK) == 0) return card;
    }
    return -1;
}

static const struct ctl_step g_mic_route[] = {
    { "TX_AIF1_CAP Mixer DEC0", NULL,      1 },
    { "TX DEC0 MUX",            "SWR_MIC", 0 },
    { "TX SMIC MUX0",           "SWR_MIC9", 0 },
    { "ADC4 MUX",               "CH4_AMIC5", 0 },
    { "TX3 MODE",               "ADC_LP",  0 },
    { "ADC4 ChMap",             "SWRM_TX3_CH2", 0 },
    { "ADC4_MIXER Switch",      NULL,      1 },
    { "AMIC5_MIXER Switch",     NULL,      1 },
    { "TX_AIF1_CAP Mixer DEC1", NULL,      1 },
    { "TX DEC1 MUX",            "SWR_MIC", 0 },
    { "TX SMIC MUX1",           "SWR_MIC4", 0 },
    { "ADC1 MUX",               "CH1_AMIC1", 0 },
    { "TX0 MODE",               "ADC_LP",  0 },
    { "ADC1 ChMap",             "SWRM_TX2_CH1", 0 },
    { "ADC1_MIXER Switch",      NULL,      1 },
    { "AMIC1_MIXER Switch",     NULL,      1 },
    { "ADC1 Volume",            NULL,      6 },
    { "ADC4 Volume",            NULL,      6 },
    { "TX_DEC0 Volume",         NULL,      84 },
    { "TX_DEC1 Volume",         NULL,      84 },
};

static void apply_hw_route(const struct ctl_step *steps, size_t count) {
    struct mixer *m0 = mixer_open(0);
    if (!m0) {
        dlog("dodge-audiod: mixer_open(0) failed");
        return;
    }
    for (size_t i = 0; i < count; i++) {
        struct mixer_ctl *ctl = mixer_get_ctl_by_name(m0, steps[i].name);
        if (!ctl) continue;
        if (steps[i].enum_val) {
            (void)mixer_ctl_set_enum_by_string(ctl, steps[i].enum_val);
        } else {
            (void)mixer_ctl_set_value(ctl, 0, steps[i].int_val);
        }
    }
    mixer_close(m0);
}

/* -------------------------------------------------------------------------
 * Global AGM state (single warm agm_init + mixer 100 across entire uptime)
 * ------------------------------------------------------------------------- */
static struct mixer *g_mixer100 = NULL;
static bionic_mutex_t g_mixer_mu;
static bionic_mutex_t g_play_mu;
static bionic_mutex_t g_cap_mu;

struct play_state {
    struct pcm *pcm;
    int         connected;
    int         started;
    int         owner_fd;
    uint32_t    route;
    int         direct_usb;
    char        active_intf[48];
    uint32_t    in_channels;
    uint32_t    in_bits;
    uint8_t     carry[DODGE_AUDIO_PERIOD_B];
    size_t      carry_len;
};

struct cap_state {
    struct pcm *pcm;
    int         connected;
    int         started;
    int         owner_fd;
    uint32_t    route;
    int         direct_usb;
    char        active_intf[48];
    uint32_t    out_channels;
    uint32_t    out_bits;
};

static struct play_state g_play;
static struct cap_state  g_cap;

static void play_close_locked(void) {
    if (g_play.pcm) {
        if (g_play.started) {
            (void)pcm_stop(g_play.pcm);
            g_play.started = 0;
        }
        (void)pcm_close(g_play.pcm);
        g_play.pcm = NULL;
    }
    if (g_play.connected && g_mixer100 && g_play.active_intf[0]) {
        pthread_mutex_lock(&g_mixer_mu);
        (void)connect_agm_audio_intf_to_stream(g_mixer100, AGM_PLAY_DEV,
                                               g_play.active_intf, 0, 0);
        pthread_mutex_unlock(&g_mixer_mu);
        g_play.connected = 0;
    }
    g_play.active_intf[0] = '\0';
    g_play.direct_usb = 0;
    g_play.carry_len = 0;
    g_play.owner_fd = -1;
}

static int play_open_agm_locked(uint32_t route) {
    const char *intf = SPK_INTF;
    uint32_t dkv = SPK_DKV;
    uint32_t dppkv = SPK_DPPKV;
    uint32_t dcfg_ch = 2;
    uint32_t dcfg_bits = 32;
    uint32_t dcfg_rate = DODGE_AUDIO_RATE;

    pthread_mutex_lock(&g_mixer_mu);
    if (route == DODGE_PLAY_EARPIECE) {
        intf = SPK_INTF;
        dkv = EAR_DKV;
        dppkv = SPK_DPPKV;
        dcfg_ch = 2;
        dcfg_bits = 32;
        apply_hw_route(g_earpiece_route, sizeof(g_earpiece_route) / sizeof(g_earpiece_route[0]));
    } else if (route == DODGE_PLAY_HEADSET) {
        intf = HPH_INTF;
        dkv = HPH_DKV;
        dppkv = SPK_DPPKV;
        dcfg_ch = 2;
        dcfg_bits = 24;
        apply_hw_route(g_headset_route, sizeof(g_headset_route) / sizeof(g_headset_route[0]));
    } else if (route == DODGE_PLAY_BT_SCO) {
        intf = BT_RX_INTF;
        dkv = BT_RX_DKV;
        dppkv = SPK_DPPKV;
        dcfg_ch = 1;
        dcfg_bits = 16;
        dcfg_rate = 8000;
    } else {
        apply_hw_route(g_spk_route, sizeof(g_spk_route) / sizeof(g_spk_route[0]));
    }

    struct device_config dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    strncpy(dcfg.name, intf, sizeof(dcfg.name) - 1);
    dcfg.rate = dcfg_rate;
    dcfg.ch = dcfg_ch;
    dcfg.bits = dcfg_bits;
    dcfg.format = -1;

    int rc = set_agm_device_media_config(g_mixer100, intf, &dcfg);
    if (rc == 0)
        rc = set_agm_audio_intf_metadata(g_mixer100, intf, dkv, 0,
                                         dcfg.rate, dcfg.bits, SPK_SKV);
    if (rc == 0)
        rc = set_agm_stream_metadata(g_mixer100, AGM_PLAY_DEV, SPK_SKV, 0, 0, SPK_IKV);
    if (rc == 0)
        rc = set_agm_streamdevice_metadata(g_mixer100, AGM_PLAY_DEV, SPK_SKV, 0, 0,
                                           intf, dppkv);
    if (rc == 0)
        rc = connect_agm_audio_intf_to_stream(g_mixer100, AGM_PLAY_DEV, intf, 0, 1);
    if (rc == 0) {
        /*
         * SM8750 SPEAKER/HANDSET LL+MBDRC graph places a Device MFC
         * (tag 0xC0000019) ahead of MI2S-LPAIF-RX-SECONDARY (32-bit I2S_SINK).
         * Configuring its output media format to match dcfg ensures audio
         * reaches the aw882xx smart PAs (or WCD939x when present).
         */
        uint32_t mfc_miid = 0;
        if (agm_mixer_get_miid(g_mixer100, AGM_PLAY_DEV, intf, 0,
                               TAG_DEVICE_MFC, &mfc_miid) == 0 && mfc_miid != 0) {
            int mrc = configure_mfc(g_mixer100, AGM_PLAY_DEV, intf,
                                    TAG_DEVICE_MFC, 0,
                                    dcfg.rate, dcfg.ch, dcfg.bits, mfc_miid);
            if (mrc != 0) {
                dlog("dodge-audiod: configure_mfc(0x%x) failed rc=%d", mfc_miid, mrc);
                rc = mrc;
            }
        }
    }
    pthread_mutex_unlock(&g_mixer_mu);

    if (rc != 0) {
        dlog("dodge-audiod: AGM play route=%u (%s) setup failed rc=%d", route, intf, rc);
        return -1;
    }
    strncpy(g_play.active_intf, intf, sizeof(g_play.active_intf) - 1);
    g_play.connected = 1;
    return 0;
}

static int play_open_locked(int owner_fd, uint32_t channels, uint32_t bits) {
    play_close_locked();

    if (channels < 1 || channels > 2) channels = 2;
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) bits = 16;

    uint32_t route = g_play.route;
    struct pcm_config pcfg;
    memset(&pcfg, 0, sizeof(pcfg));
    pcfg.channels = DODGE_AUDIO_CHANNELS;
    pcfg.rate = DODGE_AUDIO_RATE;
    pcfg.period_size = DODGE_AUDIO_PERIOD_FR;
    pcfg.period_count = DODGE_AUDIO_PERIOD_CNT;
    pcfg.format = PCM_FORMAT_S16_LE;

    if (route == DODGE_PLAY_USB) {
        int usb_card = find_usb_audio_card(0);
        if (usb_card >= 1) {
            g_play.pcm = pcm_open((unsigned int)usb_card, 0, PCM_OUT, &pcfg);
            if (g_play.pcm && pcm_is_ready(g_play.pcm)) {
                g_play.direct_usb = 1;
                g_play.in_channels = channels;
                g_play.in_bits = bits;
                g_play.carry_len = 0;
                g_play.started = 0;
                g_play.owner_fd = owner_fd;
                dlog("dodge-audiod: opened USB audio playback card=%d", usb_card);
                return 0;
            }
            if (g_play.pcm) {
                (void)pcm_close(g_play.pcm);
                g_play.pcm = NULL;
            }
        }
        route = DODGE_PLAY_SPEAKER;
    }

    if (play_open_agm_locked(route) != 0) {
        if (route == DODGE_PLAY_SPEAKER || play_open_agm_locked(DODGE_PLAY_SPEAKER) != 0)
            return -1;
        route = DODGE_PLAY_SPEAKER;
    }

    g_play.pcm = pcm_open(AGM_CARD, AGM_PLAY_DEV, PCM_OUT, &pcfg);
    if (!g_play.pcm || !pcm_is_ready(g_play.pcm)) {
        dlog("dodge-audiod: play pcm_open(route=%u) failed: %s",
             route, g_play.pcm ? pcm_get_error(g_play.pcm) : "null");
        play_close_locked();
        if (route != DODGE_PLAY_SPEAKER && play_open_agm_locked(DODGE_PLAY_SPEAKER) == 0) {
            g_play.pcm = pcm_open(AGM_CARD, AGM_PLAY_DEV, PCM_OUT, &pcfg);
            if (!g_play.pcm || !pcm_is_ready(g_play.pcm)) {
                play_close_locked();
                return -1;
            }
        } else {
            return -1;
        }
    }
    g_play.in_channels = channels;
    g_play.in_bits = bits;
    g_play.carry_len = 0;
    g_play.started = 0;
    g_play.owner_fd = owner_fd;
    return 0;
}

static int play_write_s16_stereo_locked(const uint8_t *data, size_t len) {
    if (!g_play.pcm) return -1;
    if (!g_play.started) {
        if (pcm_start(g_play.pcm) != 0) {
            dlog("dodge-audiod: speaker pcm_start failed: %s", pcm_get_error(g_play.pcm));
            return -1;
        }
        g_play.started = 1;
    }

    while (len > 0) {
        if (g_play.carry_len == 0 && len >= DODGE_AUDIO_PERIOD_B) {
            if (pcm_write(g_play.pcm, data, DODGE_AUDIO_PERIOD_B) != 0) {
                dlog("dodge-audiod: speaker pcm_write failed: %s", pcm_get_error(g_play.pcm));
                return -1;
            }
            data += DODGE_AUDIO_PERIOD_B;
            len -= DODGE_AUDIO_PERIOD_B;
        } else {
            size_t need = DODGE_AUDIO_PERIOD_B - g_play.carry_len;
            size_t take = len < need ? len : need;
            memcpy(g_play.carry + g_play.carry_len, data, take);
            g_play.carry_len += take;
            data += take;
            len -= take;
            if (g_play.carry_len == DODGE_AUDIO_PERIOD_B) {
                g_play.carry_len = 0;
                if (pcm_write(g_play.pcm, g_play.carry, DODGE_AUDIO_PERIOD_B) != 0) {
                    dlog("dodge-audiod: speaker pcm_write(carry) failed: %s",
                         pcm_get_error(g_play.pcm));
                    return -1;
                }
            }
        }
    }
    return 0;
}

static int play_write_locked(int owner_fd, const uint8_t *in, size_t in_bytes) {
    if (!g_play.pcm) {
        if (play_open_locked(owner_fd, g_play.in_channels ? g_play.in_channels : 2,
                             g_play.in_bits ? g_play.in_bits : 16) != 0) {
            return -1;
        }
    }
    if (g_play.in_channels == 2 && g_play.in_bits == 16) {
        return play_write_s16_stereo_locked(in, in_bytes);
    }

    /* Convert mono or 8/24/32-bit PCM to 16-bit stereo in small stack chunks */
    size_t bps = g_play.in_bits / 8u;
    size_t in_frame = bps * g_play.in_channels;
    if (in_frame == 0) return -1;
    size_t total_frames = in_bytes / in_frame;
    int16_t tmp[512 * 2];
    size_t done = 0;
    while (done < total_frames) {
        size_t chunk = total_frames - done;
        if (chunk > 512) chunk = 512;
        for (size_t f = 0; f < chunk; f++) {
            const uint8_t *fp = in + (done + f) * in_frame;
            int16_t s[2] = { 0, 0 };
            for (uint32_t c = 0; c < g_play.in_channels; c++) {
                const uint8_t *sp = fp + c * bps;
                if (g_play.in_bits == 16) {
                    s[c] = (int16_t)((uint16_t)sp[0] | ((uint16_t)sp[1] << 8));
                } else if (g_play.in_bits == 24) {
                    s[c] = (int16_t)((uint16_t)sp[1] | ((uint16_t)sp[2] << 8));
                } else if (g_play.in_bits == 32) {
                    s[c] = (int16_t)((uint16_t)sp[2] | ((uint16_t)sp[3] << 8));
                } else {
                    s[c] = (int16_t)(((int)sp[0] - 128) << 8);
                }
            }
            if (g_play.in_channels == 1) s[1] = s[0];
            tmp[2 * f] = s[0];
            tmp[2 * f + 1] = s[1];
        }
        if (play_write_s16_stereo_locked((const uint8_t *)tmp, chunk * 4u) != 0)
            return -1;
        done += chunk;
    }
    return 0;
}

static void cap_close_locked(void) {
    if (g_cap.pcm) {
        if (g_cap.started) {
            (void)pcm_stop(g_cap.pcm);
            g_cap.started = 0;
        }
        (void)pcm_close(g_cap.pcm);
        g_cap.pcm = NULL;
    }
    if (g_cap.connected && g_mixer100 && g_cap.active_intf[0]) {
        pthread_mutex_lock(&g_mixer_mu);
        (void)connect_agm_audio_intf_to_stream(g_mixer100, AGM_CAP_DEV,
                                               g_cap.active_intf, 0, 0);
        pthread_mutex_unlock(&g_mixer_mu);
        g_cap.connected = 0;
    }
    g_cap.active_intf[0] = '\0';
    g_cap.direct_usb = 0;
    g_cap.owner_fd = -1;
}

static int cap_open_agm_locked(uint32_t route) {
    const char *intf = MIC_INTF;
    uint32_t dkv = MIC_DKV;
    uint32_t dcfg_ch = 2;
    uint32_t dcfg_bits = 24;
    uint32_t dcfg_rate = DODGE_AUDIO_RATE;

    pthread_mutex_lock(&g_mixer_mu);
    if (route == DODGE_CAP_HEADSET_MIC) {
        intf = MIC_INTF;
        dkv = HSMIC_DKV;
        dcfg_ch = 1;
        dcfg_bits = 24;
        apply_hw_route(g_headset_mic_route,
                       sizeof(g_headset_mic_route) / sizeof(g_headset_mic_route[0]));
    } else if (route == DODGE_CAP_BT_SCO_MIC) {
        intf = BT_TX_INTF;
        dkv = BT_TX_DKV;
        dcfg_ch = 1;
        dcfg_bits = 16;
        dcfg_rate = 8000;
    } else {
        apply_hw_route(g_mic_route, sizeof(g_mic_route) / sizeof(g_mic_route[0]));
    }

    struct device_config dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    strncpy(dcfg.name, intf, sizeof(dcfg.name) - 1);
    dcfg.rate = dcfg_rate;
    dcfg.ch = dcfg_ch;
    dcfg.bits = dcfg_bits;
    dcfg.format = -1;

    int rc = set_agm_device_media_config(g_mixer100, intf, &dcfg);
    if (rc == 0)
        rc = set_agm_audio_intf_metadata(g_mixer100, intf, dkv, 1,
                                         dcfg.rate, dcfg.bits, MIC_SKV);
    if (rc == 0)
        rc = set_agm_capture_stream_metadata(g_mixer100, AGM_CAP_DEV, MIC_SKV, 1, 0, MIC_IKV);
    if (rc == 0)
        rc = connect_agm_audio_intf_to_stream(g_mixer100, AGM_CAP_DEV, intf, 0, 1);
    pthread_mutex_unlock(&g_mixer_mu);

    if (rc != 0) {
        dlog("dodge-audiod: AGM cap route=%u (%s) setup failed rc=%d", route, intf, rc);
        return -1;
    }
    strncpy(g_cap.active_intf, intf, sizeof(g_cap.active_intf) - 1);
    g_cap.connected = 1;
    return 0;
}

static int cap_open_locked(int owner_fd, uint32_t channels, uint32_t bits) {
    cap_close_locked();

    if (channels < 1 || channels > 2) channels = 2;
    if (bits != 16) bits = 16;

    uint32_t route = g_cap.route;
    struct pcm_config pcfg;
    memset(&pcfg, 0, sizeof(pcfg));
    pcfg.channels = DODGE_AUDIO_CHANNELS;
    pcfg.rate = DODGE_AUDIO_RATE;
    pcfg.period_size = DODGE_AUDIO_PERIOD_FR;
    pcfg.period_count = DODGE_AUDIO_PERIOD_CNT;
    pcfg.format = PCM_FORMAT_S16_LE;

    if (route == DODGE_CAP_USB_MIC) {
        int usb_card = find_usb_audio_card(1);
        if (usb_card >= 1) {
            g_cap.pcm = pcm_open((unsigned int)usb_card, 0, PCM_IN, &pcfg);
            if (g_cap.pcm && pcm_is_ready(g_cap.pcm)) {
                g_cap.direct_usb = 1;
                g_cap.out_channels = channels;
                g_cap.out_bits = bits;
                g_cap.started = 0;
                g_cap.owner_fd = owner_fd;
                dlog("dodge-audiod: opened USB audio capture card=%d", usb_card);
                return 0;
            }
            if (g_cap.pcm) {
                (void)pcm_close(g_cap.pcm);
                g_cap.pcm = NULL;
            }
        }
        route = DODGE_CAP_MIC;
    }

    if (cap_open_agm_locked(route) != 0) {
        if (route == DODGE_CAP_MIC || cap_open_agm_locked(DODGE_CAP_MIC) != 0)
            return -1;
        route = DODGE_CAP_MIC;
    }

    g_cap.pcm = pcm_open(AGM_CARD, AGM_CAP_DEV, PCM_IN, &pcfg);
    if (!g_cap.pcm || !pcm_is_ready(g_cap.pcm)) {
        dlog("dodge-audiod: cap pcm_open(route=%u) failed: %s",
             route, g_cap.pcm ? pcm_get_error(g_cap.pcm) : "null");
        cap_close_locked();
        if (route != DODGE_CAP_MIC && cap_open_agm_locked(DODGE_CAP_MIC) == 0) {
            g_cap.pcm = pcm_open(AGM_CARD, AGM_CAP_DEV, PCM_IN, &pcfg);
            if (!g_cap.pcm || !pcm_is_ready(g_cap.pcm)) {
                cap_close_locked();
                return -1;
            }
        } else {
            return -1;
        }
    }
    g_cap.out_channels = channels;
    g_cap.out_bits = bits;
    g_cap.started = 0;
    g_cap.owner_fd = owner_fd;
    return 0;
}

static int cap_read_locked(int owner_fd, uint8_t *out, uint32_t want_bytes, uint32_t *got_bytes) {
    *got_bytes = 0;
    if (!g_cap.pcm) {
        if (cap_open_locked(owner_fd, g_cap.out_channels ? g_cap.out_channels : 2, 16) != 0)
            return -1;
    }
    if (!g_cap.started) {
        if (pcm_start(g_cap.pcm) != 0) {
            dlog("dodge-audiod: mic pcm_start failed: %s", pcm_get_error(g_cap.pcm));
            return -1;
        }
        g_cap.started = 1;
    }

    uint8_t stereo[DODGE_AUDIO_PERIOD_B];
    if (pcm_read(g_cap.pcm, stereo, DODGE_AUDIO_PERIOD_B) != 0) {
        dlog("dodge-audiod: mic pcm_read failed: %s", pcm_get_error(g_cap.pcm));
        return -1;
    }

    if (g_cap.out_channels == 1) {
        uint32_t frames = DODGE_AUDIO_PERIOD_FR;
        uint32_t out_n = frames * 2u;
        if (out_n > want_bytes) {
            frames = want_bytes / 2u;
            out_n = frames * 2u;
        }
        const int16_t *src = (const int16_t *)stereo;
        int16_t *dst = (int16_t *)out;
        for (uint32_t i = 0; i < frames; i++) dst[i] = src[2 * i];
        *got_bytes = out_n;
    } else {
        uint32_t out_n = DODGE_AUDIO_PERIOD_B;
        if (out_n > want_bytes) out_n = want_bytes;
        memcpy(out, stereo, out_n);
        *got_bytes = out_n;
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Socket I/O helpers & per-client handler thread
 * ------------------------------------------------------------------------- */
static int recv_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ssize_t r = recv(fd, p, len, 0);
        if (r < 0) {
            if (*__errno() == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
}

static int send_full(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w < 0) {
            if (*__errno() == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

static void *client_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    uint8_t *io_buf = (uint8_t *)malloc(DODGE_AUDIO_MAX_CHUNK);
    if (!io_buf) {
        close(fd);
        return NULL;
    }

    for (;;) {
        struct dodge_audio_req req;
        struct dodge_audio_rsp rsp;
        memset(&rsp, 0, sizeof(rsp));

        if (recv_full(fd, &req, sizeof(req)) != 0) break;
        if (req.magic != DODGE_AUDIO_MAGIC) break;

        switch (req.cmd) {
        case DODGE_AUD_PING:
            rsp.status = 0;
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_PLAY_OPEN:
            pthread_mutex_lock(&g_play_mu);
            rsp.status = play_open_locked(fd, req.arg2, req.arg3);
            pthread_mutex_unlock(&g_play_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_PLAY_WRITE: {
            uint32_t n = req.arg1;
            if (n == 0 || n > DODGE_AUDIO_MAX_CHUNK) {
                rsp.status = -22;
                (void)send_full(fd, &rsp, sizeof(rsp));
                goto out;
            }
            if (recv_full(fd, io_buf, n) != 0) goto out;
            pthread_mutex_lock(&g_play_mu);
            rsp.status = play_write_locked(fd, io_buf, n);
            pthread_mutex_unlock(&g_play_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;
        }

        case DODGE_AUD_PLAY_STOP:
            pthread_mutex_lock(&g_play_mu);
            if (g_play.pcm && g_play.started) {
                (void)pcm_stop(g_play.pcm);
                g_play.started = 0;
                g_play.carry_len = 0;
            }
            rsp.status = 0;
            pthread_mutex_unlock(&g_play_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_PLAY_CLOSE:
            pthread_mutex_lock(&g_play_mu);
            if (g_play.owner_fd == fd) play_close_locked();
            rsp.status = 0;
            pthread_mutex_unlock(&g_play_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_PLAY_ROUTE:
            pthread_mutex_lock(&g_play_mu);
            if (req.arg1 <= DODGE_PLAY_BT_SCO && g_play.route != req.arg1) {
                int was_open = (g_play.pcm != NULL && g_play.owner_fd == fd);
                uint32_t ch = g_play.in_channels ? g_play.in_channels : DODGE_AUDIO_CHANNELS;
                uint32_t bits = g_play.in_bits ? g_play.in_bits : DODGE_AUDIO_BITS;
                g_play.route = req.arg1;
                if (was_open) {
                    rsp.status = play_open_locked(fd, ch, bits);
                } else {
                    rsp.status = 0;
                }
            } else {
                rsp.status = 0;
            }
            pthread_mutex_unlock(&g_play_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_CAP_OPEN:
            pthread_mutex_lock(&g_cap_mu);
            rsp.status = cap_open_locked(fd, req.arg2, req.arg3);
            pthread_mutex_unlock(&g_cap_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_CAP_READ: {
            uint32_t want = req.arg1;
            if (want == 0 || want > DODGE_AUDIO_MAX_CHUNK) want = DODGE_AUDIO_PERIOD_B;
            uint32_t got = 0;
            pthread_mutex_lock(&g_cap_mu);
            rsp.status = cap_read_locked(fd, io_buf, want, &got);
            pthread_mutex_unlock(&g_cap_mu);
            rsp.payload = (rsp.status == 0) ? got : 0;
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            if (rsp.payload > 0 && send_full(fd, io_buf, rsp.payload) != 0) goto out;
            break;
        }

        case DODGE_AUD_CAP_STOP:
            pthread_mutex_lock(&g_cap_mu);
            if (g_cap.pcm && g_cap.started) {
                (void)pcm_stop(g_cap.pcm);
                g_cap.started = 0;
            }
            rsp.status = 0;
            pthread_mutex_unlock(&g_cap_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_CAP_CLOSE:
            pthread_mutex_lock(&g_cap_mu);
            if (g_cap.owner_fd == fd) cap_close_locked();
            rsp.status = 0;
            pthread_mutex_unlock(&g_cap_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        case DODGE_AUD_CAP_ROUTE:
            pthread_mutex_lock(&g_cap_mu);
            if (req.arg1 <= DODGE_CAP_BT_SCO_MIC && g_cap.route != req.arg1) {
                int was_open = (g_cap.pcm != NULL && g_cap.owner_fd == fd);
                uint32_t ch = g_cap.out_channels ? g_cap.out_channels : DODGE_AUDIO_CHANNELS;
                uint32_t bits = g_cap.out_bits ? g_cap.out_bits : DODGE_AUDIO_BITS;
                g_cap.route = req.arg1;
                if (was_open) {
                    rsp.status = cap_open_locked(fd, ch, bits);
                } else {
                    rsp.status = 0;
                }
            } else {
                rsp.status = 0;
            }
            pthread_mutex_unlock(&g_cap_mu);
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;

        default:
            rsp.status = -38;
            if (send_full(fd, &rsp, sizeof(rsp)) != 0) goto out;
            break;
        }
    }

out:
    pthread_mutex_lock(&g_play_mu);
    if (g_play.owner_fd == fd) play_close_locked();
    pthread_mutex_unlock(&g_play_mu);

    pthread_mutex_lock(&g_cap_mu);
    if (g_cap.owner_fd == fd) cap_close_locked();
    pthread_mutex_unlock(&g_cap_mu);

    free(io_buf);
    close(fd);
    return NULL;
}

static volatile int g_stop = 0;
static void on_term(int sig) { (void)sig; g_stop = 1; }

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *v = getenv("DODGE_AUDIOD_VERBOSE");
    if (v && v[0] == '1') g_verbose = 1;

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    pthread_mutex_init(&g_mixer_mu, NULL);
    pthread_mutex_init(&g_play_mu, NULL);
    pthread_mutex_init(&g_cap_mu, NULL);
    g_play.owner_fd = -1;
    g_cap.owner_fd = -1;

    /* Wait up to 30 s for sun-mtp-snd-card + /dev/aud_pasthru_adsp */
    for (int i = 0; i < 300; i++) {
        if (access("/proc/asound/card0/id", F_OK) == 0 &&
            access("/dev/aud_pasthru_adsp", F_OK) == 0) {
            break;
        }
        usleep(100000);
    }
    if (access("/proc/asound/card0/id", F_OK) != 0) {
        dlog("dodge-audiod: /proc/asound/card0/id not present after 30 s");
        return 1;
    }

    int rc = agm_init();
    if (rc != 0) {
        dlog("dodge-audiod: agm_init() failed rc=%d", rc);
        return 1;
    }

    g_mixer100 = mixer_open(AGM_CARD);
    if (!g_mixer100) {
        dlog("dodge-audiod: mixer_open(%d) failed", AGM_CARD);
        return 1;
    }

    /* Pre-arm speaker smart PAs so card0 is ready immediately */
    apply_hw_route(g_spk_route, sizeof(g_spk_route) / sizeof(g_spk_route[0]));

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        dlog("dodge-audiod: socket() failed errno=%d", *__errno());
        return 1;
    }

    (void)unlink(DODGE_AUDIO_SOCK_PATH);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, DODGE_AUDIO_SOCK_PATH, sizeof(sa.sun_path) - 1);

    if (bind(srv, &sa, (socklen_t)sizeof(sa)) != 0) {
        dlog("dodge-audiod: bind(%s) failed errno=%d", DODGE_AUDIO_SOCK_PATH, *__errno());
        close(srv);
        return 1;
    }
    (void)chmod(DODGE_AUDIO_SOCK_PATH, 0666);

    if (listen(srv, 8) != 0) {
        dlog("dodge-audiod: listen() failed errno=%d", *__errno());
        close(srv);
        return 1;
    }

    dlog("dodge-audiod: ready on %s (card0 + AudioReach AGM warm)", DODGE_AUDIO_SOCK_PATH);

    while (!g_stop) {
        int cfd = accept(srv, NULL, NULL);
        if (cfd < 0) {
            if (*__errno() == EINTR) continue;
            usleep(10000);
            continue;
        }
        bionic_attr_t attr;
        pthread_t tid;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, client_thread, (void *)(intptr_t)cfd) != 0) {
            close(cfd);
        }
        pthread_attr_destroy(&attr);
    }

    close(srv);
    (void)unlink(DODGE_AUDIO_SOCK_PATH);
    pthread_mutex_lock(&g_play_mu);
    play_close_locked();
    pthread_mutex_unlock(&g_play_mu);
    pthread_mutex_lock(&g_cap_mu);
    cap_close_locked();
    pthread_mutex_unlock(&g_cap_mu);
    if (g_mixer100) mixer_close(g_mixer100);
    (void)agm_deinit();
    return 0;
}
