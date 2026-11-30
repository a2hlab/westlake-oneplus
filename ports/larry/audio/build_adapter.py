#!/usr/bin/env python3
"""Build the N30's two OH audio adapter libraries outside the OH tree.

  libaudio_render_adapter.z.so / libaudio_capture_adapter.z.so
    = OH 7.0's generic ALSA adapter (drivers/peripheral/audio/supportlibs/alsa_adapter)
    + the N30 hooks in ./hooks (routes from the phone's stock mixer file)
    + three changes to the adapter that this phone's sound card and DSP driver need
      (patch_soundcard, patch_render below).

The OH tree ($OH_ROOT) and its fajita output directory are only READ: flags, headers
and the libraries to link against come from the ninja files of the same two targets there.
Everything is written under this script's directory (src/, obj/, out/).

usage (on the host that built the OH tree): OH_ROOT=/path/to/oh/src python3 build_adapter.py
"""
import os, re, shlex, shutil, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
NINJA = OUT / 'obj/drivers/peripheral/audio/hdi_service/supportlibs'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
ADAPTER = TREE / 'drivers/peripheral/audio/supportlibs/alsa_adapter/src'
FAJITA_HOOKS = '-I../../device/board/oneplus/fajita/audio_alsa'

def patch_soundcard(text):
    # 1. The N30's card has 32 capture PCM devices and the table holds 32 (MAX_CARD_NUM)
    #    with no bounds check: stop at the end of the table instead of writing past it.
    old = '''        } else {
            struct AlsaDevInfo *devInfo = &g_alsaCardsDevList.alsaDevIns[g_alsaCardsDevList.num];
'''
    new = '''        } else if (g_alsaCardsDevList.num >= MAX_CARD_NUM) {
            AUDIO_FUNC_LOGW("pcm device table full, skipping device %{public}d", pcmDev);
        } else {
            struct AlsaDevInfo *devInfo = &g_alsaCardsDevList.alsaDevIns[g_alsaCardsDevList.num];
'''
    assert text.count(old) == 1
    text = text.replace(old, new)
    # 2. alsa-lib's "simple mixer" cannot load this card (6651 controls, some of which
    #    answer reads with ENODEV: snd_mixer_load fails, "amixer scontrols" too), and the
    #    adapter never uses the handle: every element access goes through snd_ctl_*.
    old = '''    int32_t ret = snd_mixer_open(&cardIns->mixerHandle, 0);
    if (ret < 0) {
        AUDIO_FUNC_LOGE("Failed to open mixer: %{public}s.", snd_strerror(ret));
        return HDF_FAILURE;
    }
'''
    new = '''    /* N30: no simple-mixer handle (see build_adapter.py); elements are reached with snd_ctl_* */
    if (strlen(cardIns->ctrlName) != 0) {
        cardIns->mixerHandle = NULL;
        return HDF_SUCCESS;
    }
    int32_t ret = snd_mixer_open(&cardIns->mixerHandle, 0);
    if (ret < 0) {
        AUDIO_FUNC_LOGE("Failed to open mixer: %{public}s.", snd_strerror(ret));
        return HDF_FAILURE;
    }
'''
    assert text.count(old) == 1
    text = text.replace(old, new)
    # 3. The sound card is not there at boot: the phone's audio kernel modules register it
    #    a few seconds in, once the audio DSP is up (vendor/bin/larry-bridge.sh).  If
    #    audio_server asks for the adapters before that, it gets none and never asks again
    #    (no sound, and SceneBoard's calls into the audio policy block).  Wait for the card,
    #    bounded: without one after 15 s the answer is "no adapters" as before.
    old = '''    int32_t dev = -1;
    int32_t ret = SndSaveCardListInfo(SND_PCM_STREAM_PLAYBACK, dev);
'''
    new = '''    int32_t dev = -1;
    for (int32_t i = 0; i < 150 && access("/proc/asound/card0", F_OK) != 0; i++) {   /* N30: see build_adapter.py */
        if (i == 0) {
            AUDIO_FUNC_LOGW("no sound card yet, waiting");
        }
        usleep(100000);
    }
    int32_t ret = SndSaveCardListInfo(SND_PCM_STREAM_PLAYBACK, dev);
'''
    assert text.count(old) == 1
    text = text.replace(old, new)
    if '#include <unistd.h>' not in text:
        old = '#include "alsa_soundcard.h"\n'
        assert text.count(old) == 1
        text = text.replace(old, old + '#include <unistd.h>\n')
    return text

def patch_render(text):
    # The phone's DSP PCM driver (techpack/audio msm-pcm-q6-v2) is not a ring buffer: every
    # write() goes to the DSP in one of `periods` buffers, and for every buffer the DSP
    # returns the driver advances the stream position by one whole period, however much
    # was written.  Android's HAL therefore always writes exactly one period.  audio_server
    # writes in its own chunk size, which gave "snd_pcm_writei failed: Operation timed out"
    # (all buffers used before the 500 ms start threshold) or an underrun on every buffer.
    #  1. 20 ms periods, 4 of them (the adapter's default is 125 ms x 4)
    old = """    snd_pcm_hw_params_get_buffer_time_max(hwParams, &renderIns->bufferTime, &dir);
    if (renderIns->bufferTime > AUDIO_BUFFER_TIME_DEF) {
        renderIns->bufferTime = AUDIO_BUFFER_TIME_DEF;
    }
    renderIns->periodTime = renderIns->bufferTime / AUDIO_PERIOD_TIME_RATIO;
"""
    new = """    renderIns->bufferTime = N30_RENDER_BUFFER_US;   /* N30: see build_adapter.py */
    renderIns->periodTime = N30_RENDER_PERIOD_US;
"""
    assert text.count(old) == 1
    text = text.replace(old, new)
    old = """#define PCM_WAIT_TIMEOUT_MS     100
"""
    new = """#define PCM_WAIT_TIMEOUT_MS     100
#define N30_RENDER_PERIOD_US    20000
#define N30_RENDER_BUFFER_US    80000
#define N30_WRITE_TRIES         10      /* x PCM_WAIT_TIMEOUT_MS waiting for a free DSP buffer */
"""
    assert text.count(old) == 1
    text = text.replace(old, new)
    #  2. whole-period writes: a partial period waits in g_n30Carry for the next call
    begin = text.index("static int32_t RenderWritei(snd_pcm_t *pcm, const struct AudioHwRenderParam *handleData,")
    finish = text.index("static int32_t RenderWriteiMmap(")
    writei = """static char *g_n30Carry = NULL;      /* N30: part of a period, kept for the next write (see build_adapter.py) */
static size_t g_n30CarryBytes = 0;
static size_t g_n30CarryCap = 0;

static int32_t N30WritePeriod(snd_pcm_t *pcm, const char *data, snd_pcm_uframes_t frames, size_t frameBytes)
{
    int32_t tryNum = N30_WRITE_TRIES;
    while (frames > 0) {
        long done = snd_pcm_writei(pcm, data, frames);
        if (done > 0) {
            frames -= (snd_pcm_uframes_t)done;
            data += (size_t)done * frameBytes;
        } else if (done == -EAGAIN) {
            snd_pcm_wait(pcm, PCM_WAIT_TIMEOUT_MS);
            if (--tryNum == 0) {
                return HDF_SUCCESS;   /* as the generic adapter: drop rather than block for ever */
            }
        } else if (done == -EBADFD) {
            AUDIO_FUNC_LOGE("render PCM is not in the right state: %{public}s", snd_strerror(done));
            snd_pcm_prepare(pcm);
            return HDF_FAILURE;
        } else {
            /* -EPIPE: underrun, -ESTRPIPE: suspended */
            int32_t ret = snd_pcm_recover(pcm, done, 0);
            if (ret < 0) {
                AUDIO_FUNC_LOGE("snd_pcm_writei failed: %{public}s", snd_strerror(ret));
                return HDF_FAILURE;
            }
        }
    }
    return HDF_SUCCESS;
}

static int32_t RenderWritei(snd_pcm_t *pcm, const struct AudioHwRenderParam *handleData,
    const struct AudioPcmHwParams *hwParams)
{
    snd_pcm_uframes_t bufferFrames = 0;
    snd_pcm_uframes_t periodFrames = 0;

    /* Check whether the PCM status is normal */
    snd_pcm_state_t state = snd_pcm_state(pcm);
    if (state == SND_PCM_STATE_SETUP) {
        int32_t ret = snd_pcm_prepare(pcm);
        if (ret < 0) {
            AUDIO_FUNC_LOGE("snd_pcm_prepare fail: %{public}s", snd_strerror(ret));
            return HDF_FAILURE;
        }
    }

    size_t frameBytes = (size_t)(hwParams->bitsPerFrame / BIT_COUNT_OF_BYTE);
    if (frameBytes == 0 || snd_pcm_get_params(pcm, &bufferFrames, &periodFrames) < 0 || periodFrames == 0) {
        AUDIO_FUNC_LOGE("no period size for playback");
        return HDF_FAILURE;
    }
    size_t periodBytes = (size_t)periodFrames * frameBytes;
    if (g_n30CarryCap != periodBytes) {
        free(g_n30Carry);
        g_n30Carry = (char *)malloc(periodBytes);
        g_n30CarryCap = (g_n30Carry == NULL) ? 0 : periodBytes;
        g_n30CarryBytes = 0;
        if (g_n30Carry == NULL) {
            return HDF_FAILURE;
        }
    }

    const char *in = handleData->frameRenderMode.buffer;
    size_t inBytes = (size_t)handleData->frameRenderMode.bufferFrameSize * frameBytes;
    while (inBytes > 0) {
        const char *period = in;
        if (g_n30CarryBytes == 0 && inBytes >= periodBytes) {
            in += periodBytes;
            inBytes -= periodBytes;
        } else {
            size_t take = periodBytes - g_n30CarryBytes;
            if (take > inBytes) {
                take = inBytes;
            }
            if (memcpy_s(g_n30Carry + g_n30CarryBytes, periodBytes - g_n30CarryBytes, in, take) != EOK) {
                return HDF_FAILURE;
            }
            g_n30CarryBytes += take;
            in += take;
            inBytes -= take;
            if (g_n30CarryBytes < periodBytes) {
                break;
            }
            period = g_n30Carry;
            g_n30CarryBytes = 0;
        }
        if (N30WritePeriod(pcm, period, periodFrames, frameBytes) != HDF_SUCCESS) {
            return HDF_FAILURE;
        }
    }

    return HDF_SUCCESS;
}

"""
    text = text[:begin] + writei + text[finish:]
    #  3. a new stream starts with an empty carry
    old = """    int32_t ret = snd_pcm_open(&cardIns->pcmHandle, cardIns->devName,
        SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
"""
    new = """    g_n30CarryBytes = 0;
    int32_t ret = snd_pcm_open(&cardIns->pcmHandle, cardIns->devName,
        SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
"""
    assert text.count(old) == 1
    return text.replace(old, new)

def ninja_vars(path):
    v = {}
    for line in path.read_text().splitlines():
        m = re.match(r'^\s*(\w+) = (.*)$', line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith('build ') and ': solink ' in line:
            v['_solink'] = line
    return v

def build(kind):          # kind: render | capture
    target = 'audio_%s_adapter' % kind
    v = ninja_vars(NINJA / (target + '.ninja'))
    src = HERE / 'src'; obj = HERE / 'obj' / kind; out = HERE / 'out'
    for d in (src, obj, out):
        d.mkdir(parents=True, exist_ok=True)
    # sources: a snapshot of the tree's generic adapter (kept in src/ for the record)
    names = ['alsa_lib_%s.c' % kind, 'alsa_snd_%s.c' % kind, 'alsa_soundcard.c']
    for n in names:
        text = (ADAPTER / n).read_text()
        if n == 'alsa_soundcard.c':
            text = patch_soundcard(text)
        if n == 'alsa_snd_render.c':
            text = patch_render(text)
        (src / n).write_text(text)
    shutil.copyfile(TREE / 'drivers/peripheral/audio/hdi_service/primary_impl/src/audio_common.c', src / 'audio_common.c')
    sources = [src / n for n in names] + [src / 'audio_common.c', HERE / 'hooks' / ('vendor_%s.c' % kind)]
    inc = v['include_dirs']
    assert FAJITA_HOOKS in inc
    inc = inc.replace(FAJITA_HOOKS, '-I' + str(HERE / 'hooks'))
    cflags = [f for f in shlex.split(v['cflags']) if f not in ('-flto=thin', '-fsplit-lto-unit', '-Werror')]
    objs = []
    for s in sources:
        o = obj / (s.stem + '.o')
        cmd = [CLANG + 'clang'] + shlex.split(v['defines']) + shlex.split(inc) + cflags + shlex.split(v['cflags_c']) + ['-c', str(s), '-o', str(o)]
        if subprocess.run(cmd, cwd=OUT).returncode:
            raise SystemExit('compile failed: ' + str(s))
        objs.append(str(o))
    # link line: the tree's own, with our objects
    line = v['_solink']
    inputs = line.split(': solink ', 1)[1].split(' | ')[0].split()
    solibs = [i for i in inputs if not i.endswith('.o')]
    ldflags = [f for f in shlex.split(v['ldflags']) if 'thinlto' not in f and f not in ('-flto=thin', '-Wl,--lto-O0')]
    rt = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
    musl = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
    full = out / ('lib%s.unstripped.so' % target)
    final = out / ('lib%s.z.so' % target)
    cmd = ([CLANG + 'clang++', '-shared'] + ldflags + ['-o', str(full), '-Wl,--whole-archive'] + objs + solibs +
           ['-Wl,--no-whole-archive', musl + 'crti.o', rt + 'clang_rt.crtbegin.o'] + shlex.split(v['libs']) +
           [musl + 'crtn.o', rt + 'clang_rt.crtend.o', '-Wl,-soname=lib%s.z.so' % target])
    subprocess.run(cmd, cwd=OUT, check=True)
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)

if __name__ == '__main__':
    for kind in sys.argv[1:] or ['render', 'capture']:
        build(kind)
