#!/usr/bin/env python3
"""Build ohcam-test (a client of OpenHarmony's camera service) outside the OH tree.

The OH tree ($OH_ROOT) and its fajita output directory are only READ: compiler flags,
headers and the libraries to link against are those of the camera framework's own JS
binding (foundation/multimedia/camera_framework/interfaces/kits/js/camera_napi), taken
from its ninja file, plus the access-token libraries that the framework's native test
programs use.  Everything is written under this script's directory (obj/, out/).

usage (on the host that built the OH tree): OH_ROOT=/path/to/oh/src python3 build_ohcam.py
"""
import os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
NINJA = OUT / 'obj/foundation/multimedia/camera_framework/interfaces/kits/js/camera_napi/camera_napi.ninja'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
TOKEN = '../../base/security/access_token/interfaces/innerkits/'
TOKEN_INCLUDES = ['-I' + TOKEN + d for d in ('accesstoken/include', 'nativetoken/include', 'token_setproc/include')]
TOKEN_LIBS = ['security/access_token/' + n for n in
              ('libaccesstoken_sdk.z.so', 'libnativetoken_shared.z.so', 'libtokensetproc_shared.z.so')]

# link-time optimisation and control-flow integrity need the tree's own build of every object;
# the version script is the JS binding's own
DROP = ('-flto', '-fsplit-lto-unit', '-fsanitize', '-fno-sanitize', '-fcfi', '-ftrap-function', '-Werror', '-Wl,--thinlto',
        '-Wl,--lto', '-Wl,--version-script', '-Wl,--gdb-index', '-g2', '-ggnu-pubnames',
        '-enable-trivial-auto-var-init-zero-knowing-it-will-be-removed-from-clang', '-ftrivial-auto-var-init')
# what the JS binding links that a plain program has no use for
NOT_LINKED = ('libcamera_napi.z.so', 'libcamera_napi_base.z.so', 'libace_napi.z.so', 'libark_jsruntime.so',
              'libclang_rt.ubsan_minimal.so', 'libskia_canvaskit.z.so')

def keep(flags):
    return [f for f in flags if not f.startswith(DROP)]

def main():
    v = {}
    link = None
    for line in NINJA.read_text().splitlines():
        m = re.match(r'^\s*(\w+) = (.*)$', line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith('build ') and ': solink ' in line:
            link = line
    obj = HERE / 'obj'; out = HERE / 'out'
    obj.mkdir(exist_ok=True); out.mkdir(exist_ok=True)
    src = HERE / 'ohcam_test.cpp'
    o = obj / 'ohcam_test.o'
    cmd = ([CLANG + 'clang++'] + shlex.split(v['defines']) + shlex.split(v['include_dirs']) + TOKEN_INCLUDES +
           keep(shlex.split(v['cflags'])) + keep(shlex.split(v['cflags_cc'])) +
           ['-Wall', '-Wextra', '-Wno-unused-parameter', '-c', str(src), '-o', str(o)])
    if subprocess.run(cmd, cwd=OUT).returncode:
        raise SystemExit('compile failed')
    inputs = link.split(': solink ', 1)[1].split(' || ')[0].split(' | ')[0].split()
    solibs = [i for i in inputs if not i.endswith('.o') and Path(i).name not in NOT_LINKED] + TOKEN_LIBS
    full = out / 'ohcam-test.unstripped'
    final = out / 'ohcam-test'
    cmd = ([CLANG + 'clang++'] + keep(shlex.split(v['ldflags'])) + ['-pie', '-o', str(full), MUSL + 'Scrt1.o', MUSL + 'crti.o',
           '-Wl,--start-group', str(o)] + solibs + shlex.split(v['libs']) + ['-Wl,--end-group', MUSL + 'crtn.o'])
    subprocess.run(cmd, cwd=OUT, check=True)
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)
    needed = subprocess.run([CLANG + 'llvm-readelf', '-d', str(final)], cwd=OUT, capture_output=True, text=True).stdout
    print('needs:', ' '.join(re.findall(r'Shared library: \[(.*?)\]', needed)))

if __name__ == '__main__':
    main()
