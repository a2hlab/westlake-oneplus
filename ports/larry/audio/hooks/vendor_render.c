/*
 * Copyright (c) 2022 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* OnePlus Nord N30 5G render hooks (OH 7.0 ALSA adapter): the speaker, see common.h.
 * Same shape as the OnePlus 6 hooks (device/board/oneplus/fajita/audio_alsa). */

#include "alsa_snd_render.h"
#include "common.h"

#define HDF_LOG_TAG HDF_AUDIO_HAL_RENDER

typedef struct _RENDER_DATA_ {
    long volume;
    long tempVolume;
} RenderData;

static int32_t WriteRoute(struct AlsaSoundCard *cardIns, const struct LarryCtl *route, size_t count)
{
    int32_t result = HDF_SUCCESS;
    for (size_t i = 0; i < count; i++) {
        struct AlsaMixerCtlElement elem;
        SndElementItemInit(&elem);
        elem.numid = 0;   /* look the element up by name */
        elem.name = route[i].name;
        elem.value = (char *)route[i].value;
        if (SndElementWrite(cardIns, &elem) != HDF_SUCCESS) {
            AUDIO_FUNC_LOGE("write %{public}s = %{public}s failed", route[i].name, route[i].value);
            result = HDF_FAILURE;
        }
    }
    return result;
}

static int32_t SpeakerRoute(struct AlsaRender *renderIns)
{
    return WriteRoute((struct AlsaSoundCard *)renderIns, g_spkRouteOn, sizeof(g_spkRouteOn) / sizeof(g_spkRouteOn[0]));
}

static int32_t RenderInitImpl(struct AlsaRender *renderIns)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    /* the route goes in before the adapter's snd_pcm_hw_params, which also prepares the stream: a front end with
     * no route fails prepare ("no backend DAIs enabled for MultiMedia1"). It stays on: DAPM powers the codec path
     * and the amplifiers only while a stream runs */
    (void)SpeakerRoute(renderIns);
    if (renderIns->priData != NULL) {
        return HDF_SUCCESS;
    }
    RenderData *priData = (RenderData *)OsalMemCalloc(sizeof(RenderData));
    if (priData == NULL) {
        AUDIO_FUNC_LOGE("Failed to allocate memory!");
        return HDF_FAILURE;
    }
    priData->volume = SND_VOLUME_MAX;
    priData->tempVolume = SND_VOLUME_MAX;
    RenderSetPriData(renderIns, (RenderPriData)priData);
    return HDF_SUCCESS;
}

static int32_t RenderSelectSceneImpl(struct AlsaRender *renderIns, const struct AudioHwRenderParam *handleData)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(handleData);
    renderIns->descPins = handleData->renderMode.hwInfo.deviceDescript.pins;
    return HDF_SUCCESS;
}

static int32_t RenderGetVolThresholdImpl(struct AlsaRender *renderIns, long *volMin, long *volMax)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    *volMin = SND_VOLUME_MIN;
    *volMax = SND_VOLUME_MAX;
    return HDF_SUCCESS;
}

static int32_t RenderGetVolumeImpl(struct AlsaRender *renderIns, long *volume)
{
    RenderData *priData = RenderGetPriData(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    *volume = priData->volume;
    return HDF_SUCCESS;
}

static int32_t RenderSetVolumeImpl(struct AlsaRender *renderIns, long volume)
{
    RenderData *priData = RenderGetPriData(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    if (volume < SND_VOLUME_MIN) {
        volume = SND_VOLUME_MIN;
    } else if (volume > SND_VOLUME_MAX) {
        volume = SND_VOLUME_MAX;
    }
    priData->volume = volume;   /* see common.h: no hardware gain is changed */
    return HDF_SUCCESS;
}

static bool RenderGetMuteImpl(struct AlsaRender *renderIns)
{
    return renderIns->muteState;
}

static int32_t RenderSetMuteImpl(struct AlsaRender *renderIns, bool muteFlag)
{
    RenderData *priData = RenderGetPriData(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    if (muteFlag) {
        priData->tempVolume = priData->volume;
        priData->volume = SND_VOLUME_MIN;
    } else {
        priData->volume = priData->tempVolume;
    }
    renderIns->muteState = muteFlag;
    return HDF_SUCCESS;
}

static int32_t RenderStartImpl(struct AlsaRender *renderIns, const struct AudioHwRenderParam *handleData)
{
    (void)handleData;
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    /* the speaker for every output pin: earpiece and headset routes are not wired up yet */
    return SpeakerRoute(renderIns);
}

static int32_t RenderStopImpl(struct AlsaRender *renderIns)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(renderIns->soundCard.pcmHandle);
    snd_pcm_drain(renderIns->soundCard.pcmHandle);
    return HDF_SUCCESS;
}

static int32_t RenderGetGainThresholdImpl(struct AlsaRender *renderIns, float *gainMin, float *gainMax)
{
    AUDIO_FUNC_LOGI("Not yet realized");
    return HDF_SUCCESS;
}

static int32_t RenderGetGainImpl(struct AlsaRender *renderIns, float *volume)
{
    AUDIO_FUNC_LOGI("Not yet realized");
    return HDF_SUCCESS;
}

static int32_t RenderSetGainImpl(struct AlsaRender *renderIns, float volume)
{
    AUDIO_FUNC_LOGI("Not yet realized");
    return HDF_SUCCESS;
}

static int32_t RenderGetChannelModeImpl(struct AlsaRender *renderIns, enum AudioChannelMode *mode)
{
    return HDF_SUCCESS;
}

static int32_t RenderSetChannelModeImpl(struct AlsaRender *renderIns, enum AudioChannelMode mode)
{
    return HDF_SUCCESS;
}

int32_t RenderOverrideFunc(struct AlsaRender *renderIns)
{
    struct AlsaSoundCard *cardIns = (struct AlsaSoundCard *)renderIns;

    if (cardIns->cardType == SND_CARD_PRIMARY) {
        renderIns->Init = RenderInitImpl;
        renderIns->SelectScene = RenderSelectSceneImpl;
        renderIns->Start = RenderStartImpl;
        renderIns->Stop = RenderStopImpl;
        renderIns->GetVolThreshold = RenderGetVolThresholdImpl;
        renderIns->GetVolume = RenderGetVolumeImpl;
        renderIns->SetVolume = RenderSetVolumeImpl;
        renderIns->GetGainThreshold = RenderGetGainThresholdImpl;
        renderIns->GetGain = RenderGetGainImpl;
        renderIns->SetGain = RenderSetGainImpl;
        renderIns->GetMute = RenderGetMuteImpl;
        renderIns->SetMute = RenderSetMuteImpl;
        renderIns->GetChannelMode = RenderGetChannelModeImpl;
        renderIns->SetChannelMode = RenderSetChannelModeImpl;
    }

    return HDF_SUCCESS;
}

/* PCM device for a scene: the first one (MultiMedia1) for all; voice calls are not wired up yet */
int32_t RenderGetSceneDev(enum AudioCategory scene)
{
    (void)scene;
    return SND_DEFAULT_PCM_DEV;
}
