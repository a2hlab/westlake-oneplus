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

/* OnePlus Nord N30 5G capture hooks (OH 7.0 ALSA adapter): the two built-in microphones, see common.h.
 * Same shape as the OnePlus 6 hooks (device/board/oneplus/fajita/audio_alsa). */

#include "alsa_snd_capture.h"
#include "common.h"

#define HDF_LOG_TAG HDF_AUDIO_HAL_CAPTURE

typedef struct _CAPTURE_DATA_ {
    long volume;
    long tempVolume;
} CaptureData;

static int32_t CaptureRoute(struct AlsaCapture *captureIns)
{
    int32_t result = HDF_SUCCESS;
    for (size_t i = 0; i < sizeof(g_micRouteOn) / sizeof(g_micRouteOn[0]); i++) {
        struct AlsaMixerCtlElement elem;
        SndElementItemInit(&elem);
        elem.numid = 0;   /* look the element up by name */
        elem.name = g_micRouteOn[i].name;
        elem.value = (char *)g_micRouteOn[i].value;
        if (SndElementWrite(&captureIns->soundCard, &elem) != HDF_SUCCESS) {
            AUDIO_FUNC_LOGE("write %{public}s = %{public}s failed", g_micRouteOn[i].name, g_micRouteOn[i].value);
            result = HDF_FAILURE;
        }
    }
    return result;
}

static int32_t CaptureInitImpl(struct AlsaCapture *captureIns)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    /* the route goes in before the adapter's snd_pcm_hw_params, which also prepares the stream: a front end with
     * no route fails prepare. It stays on: DAPM powers the path only while a stream runs */
    (void)CaptureRoute(captureIns);
    /* see common.h */
    captureIns->periodTime = SND_CAPTURE_PERIOD_US;
    captureIns->bufferTime = SND_CAPTURE_BUFFER_US;
    if (captureIns->priData != NULL) {
        return HDF_SUCCESS;
    }
    CaptureData *priData = (CaptureData *)OsalMemCalloc(sizeof(CaptureData));
    if (priData == NULL) {
        AUDIO_FUNC_LOGE("Failed to allocate memory!");
        return HDF_FAILURE;
    }
    priData->volume = SND_VOLUME_MAX;
    priData->tempVolume = SND_VOLUME_MAX;
    CaptureSetPriData(captureIns, (CapturePriData)priData);
    return HDF_SUCCESS;
}

static int32_t CaptureSelectSceneImpl(struct AlsaCapture *captureIns, const struct AudioHwCaptureParam *handleData)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(handleData);
    captureIns->descPins = handleData->captureMode.hwInfo.deviceDescript.pins;
    return HDF_SUCCESS;
}

static int32_t CaptureGetVolThresholdImpl(struct AlsaCapture *captureIns, long *volMin, long *volMax)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    *volMin = SND_VOLUME_MIN;
    *volMax = SND_VOLUME_MAX;
    return HDF_SUCCESS;
}

static int32_t CaptureGetVolumeImpl(struct AlsaCapture *captureIns, long *volume)
{
    CaptureData *priData = CaptureGetPriData(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    *volume = priData->volume;
    return HDF_SUCCESS;
}

static int32_t CaptureSetVolumeImpl(struct AlsaCapture *captureIns, long volume)
{
    CaptureData *priData = CaptureGetPriData(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    if (volume < SND_VOLUME_MIN) {
        volume = SND_VOLUME_MIN;
    } else if (volume > SND_VOLUME_MAX) {
        volume = SND_VOLUME_MAX;
    }
    priData->volume = volume;   /* microphone gains stay at the phone's own values from the route */
    return HDF_SUCCESS;
}

static bool CaptureGetMuteImpl(struct AlsaCapture *captureIns)
{
    return captureIns->muteState;
}

static int32_t CaptureSetMuteImpl(struct AlsaCapture *captureIns, bool muteFlag)
{
    CaptureData *priData = CaptureGetPriData(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(priData);
    if (muteFlag) {
        priData->tempVolume = priData->volume;
        priData->volume = SND_VOLUME_MIN;
    } else {
        priData->volume = priData->tempVolume;
    }
    captureIns->muteState = muteFlag;
    return HDF_SUCCESS;
}

static int32_t CaptureStartImpl(struct AlsaCapture *captureIns, const struct AudioHwCaptureParam *handleData)
{
    (void)handleData;
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    return CaptureRoute(captureIns);
}

static int32_t CaptureStopImpl(struct AlsaCapture *captureIns)
{
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns);
    CHECK_NULL_PTR_RETURN_DEFAULT(captureIns->soundCard.pcmHandle);
    snd_pcm_drop(captureIns->soundCard.pcmHandle);
    return HDF_SUCCESS;
}

static int32_t CaptureGetGainThresholdImpl(struct AlsaCapture *captureIns, float *gainMin, float *gainMax)
{
    AUDIO_FUNC_LOGI("Not support gain operation");
    return HDF_SUCCESS;
}

static int32_t CaptureGetGainImpl(struct AlsaCapture *captureIns, float *volume)
{
    AUDIO_FUNC_LOGI("Not support gain operation");
    return HDF_SUCCESS;
}

static int32_t CaptureSetGainImpl(struct AlsaCapture *captureIns, float volume)
{
    AUDIO_FUNC_LOGI("Not support gain operation");
    return HDF_SUCCESS;
}

int32_t CaptureOverrideFunc(struct AlsaCapture *captureIns)
{
    if (captureIns == NULL) {
        return HDF_FAILURE;
    }
    struct AlsaSoundCard *cardIns = (struct AlsaSoundCard *)captureIns;
    if (cardIns->cardType == SND_CARD_PRIMARY) {
        captureIns->Init = CaptureInitImpl;
        captureIns->SelectScene = CaptureSelectSceneImpl;
        captureIns->Start = CaptureStartImpl;
        captureIns->Stop = CaptureStopImpl;
        captureIns->GetVolThreshold = CaptureGetVolThresholdImpl;
        captureIns->GetVolume = CaptureGetVolumeImpl;
        captureIns->SetVolume = CaptureSetVolumeImpl;
        captureIns->GetGainThreshold = CaptureGetGainThresholdImpl;
        captureIns->GetGain = CaptureGetGainImpl;
        captureIns->SetGain = CaptureSetGainImpl;
        captureIns->GetMute = CaptureGetMuteImpl;
        captureIns->SetMute = CaptureSetMuteImpl;
    }
    return HDF_SUCCESS;
}

/* PCM device for a scene: the first capture device (MultiMedia1, hw:0,0) for all. Unlike the OnePlus 6's mainline
 * q6asm, this phone's DSP driver runs playback and capture on MultiMedia1 at the same time (measured) */
int32_t CaptureGetSceneDev(enum AudioCategory scene)
{
    (void)scene;
    return SND_DEFAULT_PCM_DEV;
}
