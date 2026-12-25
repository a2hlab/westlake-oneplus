/*
 * Shared Unix-socket IPC protocol between OnePlus 13 (dodge / SM8750)
 * OpenHarmony audio adapters (libaudio_render_adapter.z.so,
 * libaudio_capture_adapter.z.so) and the bionic AudioReach daemon
 * (dodge-audiod running inside the read-only Android chroot).
 */
#ifndef DODGE_AUDIO_PROTO_H
#define DODGE_AUDIO_PROTO_H

#include <stdint.h>

#define DODGE_AUDIO_SOCK_PATH   "/dev/dodge_audio.sock"
#define DODGE_AUDIO_MAGIC       0x44415544u /* "DAUD" */

/* AudioReach PCM defaults matching /vendor/etc/audio/audio_policy_config.xml */
#define DODGE_AUDIO_RATE        48000u
#define DODGE_AUDIO_CHANNELS    2u
#define DODGE_AUDIO_BITS        16u
#define DODGE_AUDIO_PERIOD_FR   960u        /* 20 ms @ 48 kHz */
#define DODGE_AUDIO_PERIOD_CNT  4u
#define DODGE_AUDIO_PERIOD_B    (DODGE_AUDIO_PERIOD_FR * DODGE_AUDIO_CHANNELS * (DODGE_AUDIO_BITS / 8u))
#define DODGE_AUDIO_MAX_CHUNK   (64u * 1024u)

enum dodge_audio_cmd {
    DODGE_AUD_PING       = 0,
    DODGE_AUD_PLAY_OPEN  = 1,
    DODGE_AUD_PLAY_WRITE = 2,
    DODGE_AUD_PLAY_STOP  = 3,
    DODGE_AUD_PLAY_CLOSE = 4,
    DODGE_AUD_PLAY_ROUTE = 5,
    DODGE_AUD_CAP_OPEN   = 11,
    DODGE_AUD_CAP_READ   = 12,
    DODGE_AUD_CAP_STOP   = 13,
    DODGE_AUD_CAP_CLOSE  = 14,
    DODGE_AUD_CAP_ROUTE  = 15,
};

enum dodge_play_route {
    DODGE_PLAY_SPEAKER  = 0, /* Dual aw882xx stereo smart PAs (MI2S-LPAIF-RX-SECONDARY) */
    DODGE_PLAY_EARPIECE = 1, /* Top aw882xx Receiver profile (MI2S-LPAIF-RX-SECONDARY) */
    DODGE_PLAY_HEADSET  = 2, /* Analog USB-C headset via WCD939x (CODEC_DMA-LPAIF_RXTX-RX-0) */
    DODGE_PLAY_USB      = 3, /* Digital USB-C UAC headset (direct ALSA card >= 1) */
    DODGE_PLAY_BT_SCO   = 4, /* Bluetooth HFP/SCO proxy (BTFM_PROXY-RX-0) */
};

enum dodge_cap_route {
    DODGE_CAP_MIC         = 0, /* Built-in WCD939x analog mics (CODEC_DMA-LPAIF_RXTX-TX-3) */
    DODGE_CAP_HEADSET_MIC = 1, /* Analog USB-C headset mic (amic2, CODEC_DMA-LPAIF_RXTX-TX-3) */
    DODGE_CAP_USB_MIC     = 2, /* Digital USB-C UAC mic (direct ALSA card >= 1) */
    DODGE_CAP_BT_SCO_MIC  = 3, /* Bluetooth HFP/SCO mic proxy (BTFM_PROXY-TX-0) */
};

struct dodge_audio_req {
    uint32_t magic;
    uint32_t cmd;
    uint32_t arg1; /* sample_rate (OPEN) or byte_len (WRITE/READ) */
    uint32_t arg2; /* channels (OPEN) */
    uint32_t arg3; /* bits per sample (OPEN: 8/16/24/32) */
    uint32_t arg4; /* period_frames (OPEN) */
};

struct dodge_audio_rsp {
    int32_t  status;  /* 0 = OK, <0 = error */
    uint32_t payload; /* payload bytes following header (CAP_READ) */
};

#endif /* DODGE_AUDIO_PROTO_H */
