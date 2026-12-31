#!/usr/bin/env python3
"""Build CMF Phone 1 (tetris / MT6878) OpenHarmony camera VDI outside the OH tree.

Produces:
  out/libcamera_host_vdi_impl_1.0.z.so     -> /vendor/lib64/
  ../config/camera_host_config.hcb         -> /vendor/etc/hdfconfig/ (if hc-gen is found)

Reads compiler flags, include directories, and link inputs from the finished
fajita build under $OH_ROOT/out/fajita. Unlike larry, tetris_venc.c uses only
standard Linux V4L2 headers (no external kernel source tree required).

Usage:
    OH_ROOT=/path/to/oh/src python3 build_vdi.py
"""
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit(
    'OH_ROOT is not set: OpenHarmony source tree containing out/fajita'))
OUT = TREE / 'out/fajita'
VENC = HERE
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
RT = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
NINJA = 'obj/drivers/peripheral/camera/hdi_service/v1_0/camera_host_service_1.0.ninja'
NAME = 'libcamera_host_vdi_impl_1.0.z.so'

DROP = re.compile(
    r'^(-flto(=.*)?|-fsplit-lto-unit|-f(no-)?sanitize.*|-ftrap-function=.*|-fcfi-trap-function=.*'
    r'|-Werror|-Wl,--lto-O0|-Wl,--thinlto.*|-Wl,--version-script=.*|-Wl,-rpath.*|-Wl,--rpath.*)$'
)
NOT_LINKED = ('libcamera_stub_1.0.z.so', 'libhicollie.z.so', 'libhisysevent.z.so', 'libhitrace_meter.so')


def flags(text):
    return [f for f in shlex.split(text) if not DROP.match(f)]


def ninja_vars(name):
    v = {}
    for line in (OUT / name).read_text().splitlines():
        m = re.match(r'^\s*(\w+) = (.*)$', line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith('build ') and ': solink ' in line:
            v['_link'] = line
    return v


def compile_one(v, source, obj):
    obj.parent.mkdir(parents=True, exist_ok=True)
    cxx = source.suffix == '.cpp'
    cmd = (
        [CLANG + ('clang++' if cxx else 'clang')]
        + shlex.split(v['defines'])
        + shlex.split(v['include_dirs'])
        + ['-I' + str(HERE.parent / 'proto'), '-I' + str(HERE.parent / 'client'),
           '-I' + str(HERE), '-I' + str(VENC)]
        + flags(v['cflags'])
        + flags(v['cflags_cc'] if cxx else v.get('cflags_c', ''))
        + ['-Wall', '-Wextra', '-Wno-unused-parameter', '-c', str(source), '-o', str(obj)]
    )
    if subprocess.run(cmd, cwd=OUT).returncode:
        raise SystemExit('compile failed: ' + str(source))


def link_inputs(v):
    inputs = v['_link'].split(': solink ', 1)[1].split(' | ')[0].split(' || ')[0].split()
    return [i for i in inputs if not i.endswith('.o') and Path(i).name not in NOT_LINKED]


def main():
    v = ninja_vars(NINJA)
    sources = sorted(HERE.glob('*.cpp')) + [HERE.parent / 'client/camd_client.c', VENC / 'tetris_venc_stub.c']
    objs = []
    for s in sources:
        obj = HERE / 'obj' / (s.stem + '.o')
        compile_one(v, s, obj)
        objs.append(str(obj))
    (HERE / 'out').mkdir(exist_ok=True)
    full = HERE / 'out' / (NAME + '.unstripped')
    cmd = (
        [CLANG + 'clang++', '-shared']
        + flags(v['ldflags'])
        + ['-o', str(full)]
        + objs
        + link_inputs(v)
        + [MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o']
        + shlex.split(v['libs'])
        + [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o', '-Wl,-soname=' + NAME]
    )
    subprocess.run(cmd, cwd=OUT, check=True)
    final = HERE / 'out' / NAME
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)
    needed = subprocess.run([CLANG + 'llvm-readelf', '-d', str(final)], cwd=OUT, capture_output=True, text=True).stdout
    print('needs:', ' '.join(re.findall(r'Shared library: \[(.*?)\]', needed)))
    symbols = subprocess.run([CLANG + 'llvm-nm', '-D', '--defined-only', str(final)], cwd=OUT, capture_output=True, text=True).stdout
    if ' hdfVdiDesc' not in symbols:
        raise SystemExit('the library does not export hdfVdiDesc')

    hcs = HERE.parent / 'config/camera_host_config.hcs'
    hcb = HERE / 'out/camera_host_config.hcb'
    hcgen = None
    for cand in (
        OUT / 'obj/drivers/interface/tools/hc-gen/hc-gen',
        OUT / 'clang_x64/hdf/hdf_core/hc-gen',
    ):
        if cand.is_file():
            hcgen = cand
            break
    if hcs.is_file() and hcgen is not None:
        subprocess.run([str(hcgen), '-b', '-o', str(hcb.with_suffix('')), str(hcs)], check=True)
        print('built', hcb, hcb.stat().st_size)


if __name__ == '__main__':
    main()
