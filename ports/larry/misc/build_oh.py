#!/usr/bin/env python3
"""Build the N30 "misc" pieces that need OpenHarmony's headers, outside the OH tree.

  vdi       out/libhdi_vibrator_impl.z.so   vibrator/larry_vibrator_vdi.cpp        FOR THE IMAGE
            (replaces the tree's drivers/peripheral/vibrator/hdi_impl library of that name)
  harness   out/test/vdi-harness            tests/vdi_harness.cpp                   test tool
            out/test/libhdi_vibrator_impl.z.so   the same VDI source, writing to named pipes
            in /data/local/tmp/misc/fakevib/ instead of the motor's sysfs files
  settime   out/oh-settime                  tests/oh_settime.cpp                    test tool

The OH tree ($OH_ROOT) and its fajita output directory are only READ: defines, include
directories, flags and the libraries to link come from the ninja file of a target of the same
kind there.  Everything is written under this script's directory (obj/, out/).

usage (on the host that built the OH tree): OH_ROOT=/path/to/oh/src python3 build_oh.py [vdi] [harness] [settime]
"""
import os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
RT = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
VIB_NINJA = 'obj/drivers/peripheral/vibrator/hdi_impl/libhdi_vibrator_impl.ninja'
EXE_NINJA = 'obj/base/time/time_service/tools/ohos-query-time-cli/ohos-queryTime_exec.ninja'
FAKE_SYSFS = '/data/local/tmp/misc/fakevib/'

# The tree builds with ThinLTO and, for some targets, CFI; both need the whole program's
# bitcode and the build's caches.  One file is compiled here, so those flags go.
DROP = re.compile(r'^(-flto(=.*)?|-fsplit-lto-unit|-f(no-)?sanitize.*|-ftrap-function=.*|-fcfi-trap-function=.*'
                  r'|-Werror|-Wl,--lto-O0|-Wl,--thinlto.*|-Wl,--version-script=.*cfi.*)$')

def flags(text):
    return [f for f in shlex.split(text) if not DROP.match(f)]

def ninja_vars(name):
    v = {}
    for line in (OUT / name).read_text().splitlines():
        m = re.match(r'^\s*(\w+) = (.*)$', line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith('build ') and (': solink ' in line or ': link ' in line):
            v['_link'] = line
    return v

def compile_cxx(v, source, obj, extra=()):
    obj.parent.mkdir(parents=True, exist_ok=True)
    cmd = ([CLANG + 'clang++'] + shlex.split(v['defines']) + shlex.split(v['include_dirs']) + list(extra) +
           flags(v['cflags']) + flags(v['cflags_cc']) + ['-c', str(source), '-o', str(obj)])
    if subprocess.run(cmd, cwd=OUT).returncode:
        raise SystemExit('compile failed: ' + str(source))

def link_inputs(v, drop=()):
    kind = ': solink ' if ': solink ' in v['_link'] else ': link '
    inputs = v['_link'].split(kind, 1)[1].split(' | ')[0].split(' || ')[0].split()
    return [i for i in inputs if not i.endswith('.o') and Path(i).name not in drop]

def strip(full, final):
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)

def link_shared(v, obj, libs, full, soname):
    cmd = ([CLANG + 'clang++', '-shared'] + flags(v['ldflags']) + ['-o', str(full), str(obj)] + libs +
           [MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o'] + shlex.split(v['libs']) +
           [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o', '-Wl,-soname=' + soname])
    subprocess.run(cmd, cwd=OUT, check=True)

def link_exe(v, obj, libs, full):
    cmd = ([CLANG + 'clang++'] + flags(v['ldflags']) + ['-o', str(full), str(obj)] + libs +
           [MUSL + 'Scrt1.o', MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o'] +
           [l for l in shlex.split(v['libs']) if 'ubsan' not in l] +
           [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o'])
    subprocess.run(cmd, cwd=OUT, check=True)

def build_vdi(test=False):
    # flags and link line of the library this one replaces, with our object and without the
    # HAL that talks to the kernel HDF driver (libhdi_vibrator.z.so)
    v = ninja_vars(VIB_NINJA)
    sub = 'test' if test else ''
    obj = HERE / 'obj' / ('vdi' + sub) / 'larry_vibrator_vdi.o'
    extra = ['-DLARRY_VIBRATOR_SYSFS_DIR="%s"' % FAKE_SYSFS] if test else []
    compile_cxx(v, HERE / 'vibrator/larry_vibrator_vdi.cpp', obj, extra)
    out = HERE / 'out' / sub
    out.mkdir(parents=True, exist_ok=True)
    full = out / 'libhdi_vibrator_impl.unstripped.so'
    link_shared(v, obj, link_inputs(v, drop=('libhdi_vibrator.z.so',)), full, 'libhdi_vibrator_impl.z.so')
    strip(full, out / 'libhdi_vibrator_impl.z.so')

def build_harness():
    build_vdi(test=True)
    v = ninja_vars(VIB_NINJA)
    obj = HERE / 'obj/harness/vdi_harness.o'
    compile_cxx(v, HERE / 'tests/vdi_harness.cpp', obj)
    full = HERE / 'out/test/vdi-harness.unstripped'
    link_exe(ninja_vars(EXE_NINJA), obj, [], full)
    strip(full, HERE / 'out/test/vdi-harness')

def build_settime():
    # an executable of OH's own that uses the time client: its flags and libraries fit
    v = ninja_vars(EXE_NINJA)
    obj = HERE / 'obj/settime/oh_settime.o'
    compile_cxx(v, HERE / 'tests/oh_settime.cpp', obj)
    full = HERE / 'out/oh-settime.unstripped'
    link_exe(v, obj, link_inputs(v), full)
    strip(full, HERE / 'out/oh-settime')

if __name__ == '__main__':
    for what in sys.argv[1:] or ['vdi']:
        {'vdi': build_vdi, 'harness': build_harness, 'settime': build_settime}[what]()
