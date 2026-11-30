#!/usr/bin/env python3
"""Build the N30's camera driver library (VDI) outside the OpenHarmony tree.

  out/libcamera_host_vdi_impl_1.0.z.so     FOR THE IMAGE (/vendor/lib64)
      loaded by the stock camera host service, libcamera_host_service_1.0.z.so, which finds
      its name in /vendor/etc/hdfconfig/camera_host_config.hcb

The OH tree ($OH_ROOT) and its fajita output directory are only READ: defines, include
directories, flags and the libraries to link come from the ninja file of the camera host
service, which uses the same headers.  Everything is written under this script's directory
(obj/, out/).  Same method as ../../sensors/build_oh.py.

Sources: every .cpp next to this script, ../client/camd_client.c (the daemon's protocol,
shared with the test program) and ../../venc/larry_venc.c (the phone's hardware H.264
encoder, for video streams that a recorder wants encoded); headers from ../proto, ../client
and ../../venc.  larry_venc.c needs two headers of the phone's kernel, which are not copied
here: $KERNEL_SRC/techpack/video/include/uapi/vidc/media/msm_vidc_utils.h and
msm_media_info.h.

usage (on the host that built the OH tree):
    OH_ROOT=/path/to/oh/src KERNEL_SRC=/path/to/the/phone's/kernel/source python3 build_vdi.py
"""
import os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
KERNEL = Path(os.environ.get('KERNEL_SRC') or sys.exit("KERNEL_SRC is not set: the source tree of the phone's kernel"))
VIDC = KERNEL / 'techpack/video/include/uapi/vidc'
VENC = HERE.parent.parent / 'venc'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
RT = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
NINJA = 'obj/drivers/peripheral/camera/hdi_service/v1_0/camera_host_service_1.0.ninja'
NAME = 'libcamera_host_vdi_impl_1.0.z.so'

# The tree builds with ThinLTO and, for some targets, CFI; both need the whole program's
# bitcode and the build's caches.  A few files are compiled here, so those flags go, and so
# does the version script that leaves only the host service's own symbol visible.
DROP = re.compile(r'^(-flto(=.*)?|-fsplit-lto-unit|-f(no-)?sanitize.*|-ftrap-function=.*|-fcfi-trap-function=.*'
                  r'|-Werror|-Wl,--lto-O0|-Wl,--thinlto.*|-Wl,--version-script=.*)$')
# Libraries of the host service that this library has no use for.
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
    cmd = ([CLANG + ('clang++' if cxx else 'clang')] + shlex.split(v['defines']) + shlex.split(v['include_dirs']) +
           ['-I' + str(HERE.parent / 'proto'), '-I' + str(HERE.parent / 'client'), '-I' + str(HERE), '-I' + str(VENC),
            '-I' + str(VIDC)] +
           flags(v['cflags']) + flags(v['cflags_cc'] if cxx else v.get('cflags_c', '')) +
           ['-Wall', '-Wextra', '-Wno-unused-parameter', '-c', str(source), '-o', str(obj)])
    if subprocess.run(cmd, cwd=OUT).returncode:
        raise SystemExit('compile failed: ' + str(source))

def link_inputs(v):
    inputs = v['_link'].split(': solink ', 1)[1].split(' | ')[0].split(' || ')[0].split()
    return [i for i in inputs if not i.endswith('.o') and Path(i).name not in NOT_LINKED]

def main():
    v = ninja_vars(NINJA)
    if not (VIDC / 'media/msm_vidc_utils.h').is_file():
        raise SystemExit('no media/msm_vidc_utils.h under ' + str(VIDC))
    sources = sorted(HERE.glob('*.cpp')) + [HERE.parent / 'client/camd_client.c', VENC / 'larry_venc.c']
    objs = []
    for s in sources:
        obj = HERE / 'obj' / (s.stem + '.o')
        compile_one(v, s, obj)
        objs.append(str(obj))
    (HERE / 'out').mkdir(exist_ok=True)
    full = HERE / 'out' / (NAME + '.unstripped')
    cmd = ([CLANG + 'clang++', '-shared'] + flags(v['ldflags']) + ['-o', str(full)] + objs + link_inputs(v) +
           [MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o'] + shlex.split(v['libs']) +
           [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o', '-Wl,-soname=' + NAME])
    subprocess.run(cmd, cwd=OUT, check=True)
    final = HERE / 'out' / NAME
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)
    needed = subprocess.run([CLANG + 'llvm-readelf', '-d', str(final)], cwd=OUT, capture_output=True, text=True).stdout
    print('needs:', ' '.join(re.findall(r'Shared library: \[(.*?)\]', needed)))
    symbols = subprocess.run([CLANG + 'llvm-nm', '-D', '--defined-only', str(final)], cwd=OUT, capture_output=True, text=True).stdout
    if ' hdfVdiDesc' not in symbols:
        raise SystemExit('the library does not export hdfVdiDesc: the host service could not load it')

if __name__ == '__main__':
    main()
