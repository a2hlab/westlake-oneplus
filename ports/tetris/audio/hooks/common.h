/*
 * CMF Phone 1 (tetris, MT6878 / Dimensity 7300) hooks for OH 7.0's ALSA audio adapter.
 *
 * Sound card: "mt6878-mt6369" (ALSA id mt6878mt6369), registered by the phone's
 * stock audio kernel modules (mt6878-mt6369 + snd-soc-aw882xx + snd-soc-mt6369 +
 * mtk-btcvsd + nvmem-mt635x-efuse).
 *
 * Playback: hw:0,0 (Playback_1 / DL0) -> I2SOUT4 -> aw882xx smart PA (bottom speaker).
 * Capture:  hw:0,13 (Capture_1 / VUL9) <- ADDA_UL <- mt6369 AMIC dual mic (AIN0 + AIN2).
 *
 * Verified live on CMF Phone 1 with simultaneous 48 kHz stereo playback + capture:
 * a gentle -28 dBFS 1 kHz tone measures 7948x SNR on ch0 (bottom mic) and 1141x SNR on ch1.
 */
#ifndef ALSA_SND_COMMON_H
#define ALSA_SND_COMMON_H

#include "tetris_routes.h"

/* First PCM device matching the stream direction: hw:0,0 (Playback_1) / hw:0,13 (Capture_1). */
#define     SND_DEFAULT_PCM_DEV             (-1)

/* OH scales stream volume in software; hardware PA attenuation stays fixed at a clean,
 * non-clipping level (aw_dev_0_volume = 24, -3 dB). */
#define     SND_VOLUME_MIN                  0
#define     SND_VOLUME_MAX                  100

/* 20 ms capture periods (audio_server reads 40 ms chunks); 340 ms buffer keeps DRAM
 * allocation (> 49,152 B AFE SRAM) to avoid Device-memory SRAM copy faults. */
#define     SND_CAPTURE_PERIOD_US           20000
#define     SND_CAPTURE_BUFFER_US           340000

#endif /* ALSA_SND_COMMON_H */
