#!/usr/bin/env python3
"""Build CMF Phone 1 (tetris / MT6878) OH 7.0 ALSA audio adapter libraries outside the OH tree.

  libaudio_render_adapter.z.so / libaudio_capture_adapter.z.so
    = OH 7.0's generic ALSA adapter (drivers/peripheral/audio/supportlibs/alsa_adapter)
    + the tetris hooks in ./hooks (I2SOUT4 -> aw882xx speaker, VUL9 <- mt6369 AMIC)
    + MT6878 adapter fixes (patch_soundcard, patch_render below).

The OH tree ($OH_ROOT) and its fajita output directory are only READ.
Everything is written under this script's directory (src/, obj/, out/).

usage: OH_ROOT=/path/to/oh/src python3 build_adapter.py
"""
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(
    os.environ.get('OH_ROOT')
    or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build')
)
OUT = TREE / 'out/fajita'
NINJA = OUT / 'obj/drivers/peripheral/audio/hdi_service/supportlibs'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
ADAPTER = TREE / 'drivers/peripheral/audio/supportlibs/alsa_adapter/src'
FAJITA_HOOKS = '-I../../device/board/oneplus/fajita/audio_alsa'


def patch_soundcard(text):
    # 1. mt6878-mt6369 exposes >32 PCM devices; guard MAX_CARD_NUM overflow.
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

    # 2. Bypass snd_mixer_open: PMIC_REG_CLEAR returns EPERM on mixer load, while
    #    every element write goes through snd_ctl_* directly.
    old = '''    int32_t ret = snd_mixer_open(&cardIns->mixerHandle, 0);
    if (ret < 0) {
        AUDIO_FUNC_LOGE("Failed to open mixer: %{public}s.", snd_strerror(ret));
        return HDF_FAILURE;
    }
'''
    new = '''    /* tetris: bypass simple-mixer load (PMIC_REG_CLEAR EPERM); use snd_ctl_* */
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

    # 3. Wait up to 15 s for /proc/asound/card0 to register after vendor modules load.
    old = '''    int32_t dev = -1;
    int32_t ret = SndSaveCardListInfo(SND_PCM_STREAM_PLAYBACK, dev);
'''
    new = '''    int32_t dev = -1;
    for (int32_t i = 0; i < 150 && access("/proc/asound/card0", F_OK) != 0; i++) {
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
    # MT6878 AFE SRAM is 49,152 B mapped via of_iomap() (MT_DEVICE_nGnRE), where
    # copy_from_user triggers a hardware bus fault. Keep render buffer >= 65,536 B
    # so mtk_audio_sram_allocate declines SRAM and uses normal coherent DRAM, while
    # setting start_threshold to 2 periods (40 ms) for crisp playback latency.
    old = """#define PCM_WAIT_TIMEOUT_MS     100
"""
    new = """#define PCM_WAIT_TIMEOUT_MS     100
#define TETRIS_MIN_DRAM_BYTES   65536U
#define TETRIS_RENDER_PERIOD_US 20000U
#define TETRIS_RENDER_BUFFER_US 360000U
"""
    assert text.count(old) == 1
    text = text.replace(old, new)

    old = """    snd_pcm_hw_params_get_buffer_time_max(hwParams, &renderIns->bufferTime, &dir);
    if (renderIns->bufferTime > AUDIO_BUFFER_TIME_DEF) {
        renderIns->bufferTime = AUDIO_BUFFER_TIME_DEF;
    }
    renderIns->periodTime = renderIns->bufferTime / AUDIO_PERIOD_TIME_RATIO;
"""
    new = """    snd_pcm_format_t tetrisFmt = SND_PCM_FORMAT_S16_LE;
    (void)SndConverAlsaPcmFormat(&cardIns->hwParams, &tetrisFmt);
    int tetrisWidth = snd_pcm_format_physical_width(tetrisFmt);
    uint32_t tetrisFrameBytes = (uint32_t)((tetrisWidth > 0 ? tetrisWidth : 16) / 8) *
        (cardIns->hwParams.channels ? cardIns->hwParams.channels : 2U);
    uint32_t tetrisRate = cardIns->hwParams.rate ? cardIns->hwParams.rate : 48000U;
    uint32_t minBufUs = (uint32_t)(((uint64_t)TETRIS_MIN_DRAM_BYTES * 1000000ULL) /
        ((uint64_t)tetrisFrameBytes * (uint64_t)tetrisRate)) + 40000U;
    renderIns->bufferTime = (minBufUs > TETRIS_RENDER_BUFFER_US) ? minBufUs : TETRIS_RENDER_BUFFER_US;
    renderIns->periodTime = TETRIS_RENDER_PERIOD_US;
"""
    assert text.count(old) == 1
    text = text.replace(old, new)

    old = """    ret = snd_pcm_sw_params_set_start_threshold(handle, swParams,
        (renderIns->bufferSize / renderIns->periodSize) * renderIns->periodSize);
"""
    new = """    snd_pcm_uframes_t startThresh = renderIns->periodSize * 2;
    if (renderIns->bufferSize > 0 && startThresh > (snd_pcm_uframes_t)renderIns->bufferSize) {
        startThresh = (snd_pcm_uframes_t)renderIns->bufferSize;
    }
    ret = snd_pcm_sw_params_set_start_threshold(handle, swParams, startThresh);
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


def build(kind):
    target = 'audio_%s_adapter' % kind
    v = ninja_vars(NINJA / (target + '.ninja'))
    src = HERE / 'src'
    obj = HERE / 'obj' / kind
    out = HERE / 'out'
    for d in (src, obj, out):
        d.mkdir(parents=True, exist_ok=True)
    names = ['alsa_lib_%s.c' % kind, 'alsa_snd_%s.c' % kind, 'alsa_soundcard.c']
    for n in names:
        text = (ADAPTER / n).read_text()
        if n == 'alsa_soundcard.c':
            text = patch_soundcard(text)
        if n == 'alsa_snd_render.c':
            text = patch_render(text)
        (src / n).write_text(text)
    shutil.copyfile(
        TREE / 'drivers/peripheral/audio/hdi_service/primary_impl/src/audio_common.c',
        src / 'audio_common.c',
    )
    sources = [src / n for n in names] + [src / 'audio_common.c', HERE / 'hooks' / ('vendor_%s.c' % kind)]
    inc = v['include_dirs']
    assert FAJITA_HOOKS in inc
    inc = inc.replace(FAJITA_HOOKS, '-I' + str(HERE / 'hooks'))
    cflags = [f for f in shlex.split(v['cflags']) if f not in ('-flto=thin', '-fsplit-lto-unit', '-Werror')]
    objs = []
    for s in sources:
        o = obj / (s.stem + '.o')
        cmd = (
            [CLANG + 'clang']
            + shlex.split(v['defines'])
            + shlex.split(inc)
            + cflags
            + shlex.split(v['cflags_c'])
            + ['-c', str(s), '-o', str(o)]
        )
        if subprocess.run(cmd, cwd=OUT).returncode:
            raise SystemExit('compile failed: ' + str(s))
        objs.append(str(o))
    line = v['_solink']
    inputs = line.split(': solink ', 1)[1].split(' | ')[0].split()
    solibs = [i for i in inputs if not i.endswith('.o')]
    ldflags = [
        f for f in shlex.split(v['ldflags'])
        if 'thinlto' not in f and f not in ('-flto=thin', '-Wl,--lto-O0')
    ]
    rt = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
    musl = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
    full = out / ('lib%s.unstripped.so' % target)
    final = out / ('lib%s.z.so' % target)
    cmd = (
        [CLANG + 'clang++', '-shared']
        + ldflags
        + ['-o', str(full), '-Wl,--whole-archive']
        + objs
        + solibs
        + ['-Wl,--no-whole-archive', musl + 'crti.o', rt + 'clang_rt.crtbegin.o']
        + shlex.split(v['libs'])
        + [musl + 'crtn.o', rt + 'clang_rt.crtend.o', '-Wl,-soname=lib%s.z.so' % target]
    )
    subprocess.run(cmd, cwd=OUT, check=True)
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)


if __name__ == '__main__':
    for kind in sys.argv[1:] or ['render', 'capture']:
        build(kind)
