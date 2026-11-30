/*
 * OnePlus Nord N30 5G (larry, SM6375) hooks for OH 7.0's ALSA audio adapter.
 *
 * Sound card: "holi-qrdsku1-snd-card" (ALSA id holiqrdsku1sndc), registered by the phone's
 * own audio kernel modules once its audio DSP is up.  OH plays and records on the card's
 * first PCM device, hw:0,0, the DSP front end MultiMedia1 (as Android does: its
 * "deep-buffer-playback" and "audio-record" routes use MultiMedia1 too).
 *
 * Speaker: WCD937x EAR + AUX outputs into two SIA8159 amplifiers.  Microphones: two analog
 * mics through the codec's ADC1/ADC2 and TX macro decimators 0/1.  The routes are the
 * phone's own (larry_routes.h).
 *
 * Measured on the phone with aplay/arecord on hw:0,0 and these routes: a 1 kHz tone at
 * -30 dBFS on the speaker records at -38 dBFS (channel 0) and -49 dBFS (channel 1).
 */
#ifndef ALSA_SND_COMMON_H
#define ALSA_SND_COMMON_H

#include "larry_routes.h"

#define     SND_DEFAULT_PCM_DEV             (-1)   /* the card's first PCM device: hw:0,0, MultiMedia1 */

/* OH scales stream volume itself.  The hardware gains stay at the phone's own values from
 * the route (0 dB digital): the hooks keep a number in this range and never drive the
 * codec or the amplifiers above what Android uses. */
#define     SND_VOLUME_MIN                  0
#define     SND_VOLUME_MAX                  100

/* Capture periods: the adapter reads one ALSA period per call and the HDI fails a read that
 * is larger than the caller's buffer; audio_server reads 40 ms at a time and the adapter's
 * default period is 100 ms.  20 ms periods: audio_server collects two per read. */
#define     SND_CAPTURE_PERIOD_US           20000
#define     SND_CAPTURE_BUFFER_US           160000

#endif /* ALSA_SND_COMMON_H */
