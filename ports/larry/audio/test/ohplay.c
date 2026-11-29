/* Play a sine tone through OpenHarmony's audio service (OHAudio renderer), to prove sound
 * goes through OH's own stack (audio_server -> audio HDI -> ALSA adapter -> sound card)
 * and not just through ALSA.
 * usage: ohplay [hz] [seconds] [dBFS]        default: 1000 Hz, 2 s, -30 dBFS */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiorenderer.h>

#define RATE 48000
static double g_phase, g_step, g_amp;
static long g_frames, g_calls;

static int32_t OnWrite(OH_AudioRenderer *renderer, void *userData, void *buffer, int32_t length)
{
    (void)renderer; (void)userData;
    int16_t *out = buffer;
    int32_t frames = length / 4;
    for (int32_t i = 0; i < frames; i++) {
        int16_t s = (int16_t)(g_amp * sin(g_phase));
        g_phase += g_step;
        if (g_phase > 2 * M_PI) g_phase -= 2 * M_PI;
        out[2 * i] = s;
        out[2 * i + 1] = s;
    }
    g_frames += frames;
    g_calls++;
    return 0;
}

int main(int argc, char **argv)
{
    double hz = argc > 1 ? atof(argv[1]) : 1000;
    double secs = argc > 2 ? atof(argv[2]) : 2;
    double db = argc > 3 ? atof(argv[3]) : -30;
    g_step = 2 * M_PI * hz / RATE;
    g_amp = 32767 * pow(10, db / 20);

    OH_AudioStreamBuilder *builder = NULL;
    OH_AudioRenderer *renderer = NULL;
    OH_AudioStream_Result r = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
    printf("builder create: %d\n", r);
    if (r != AUDIOSTREAM_SUCCESS) return 1;
    OH_AudioStreamBuilder_SetSamplingRate(builder, RATE);
    OH_AudioStreamBuilder_SetChannelCount(builder, 2);
    OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MUSIC);
    OH_AudioRenderer_Callbacks cb = {0};
    cb.OH_AudioRenderer_OnWriteData = OnWrite;
    OH_AudioStreamBuilder_SetRendererCallback(builder, cb, NULL);
    r = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
    printf("generate renderer: %d\n", r);
    if (r != AUDIOSTREAM_SUCCESS) return 2;
    r = OH_AudioRenderer_Start(renderer);
    printf("start: %d\n", r);
    if (r != AUDIOSTREAM_SUCCESS) return 3;
    usleep((useconds_t)(secs * 1e6));
    r = OH_AudioRenderer_Stop(renderer);
    printf("stop: %d; callbacks %ld, frames %ld (%.2f s of audio)\n", r, g_calls, g_frames, (double)g_frames / RATE);
    OH_AudioRenderer_Release(renderer);
    OH_AudioStreamBuilder_Destroy(builder);
    return g_frames > 0 ? 0 : 4;
}
