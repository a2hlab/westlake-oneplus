#!/usr/bin/env python3
"""Build the N30's sensor VDI library and its test harness outside the OpenHarmony tree.

  vdi       out/libhdi_sensor_impl.z.so    larry_sensor_vdi.cpp        FOR THE IMAGE
            (replaces the tree's drivers/peripheral/sensor/hdi_impl library of that name)
  harness   out/sensor-vdi-harness         sensor_vdi_harness.cpp      test tool

The OH tree ($OH_ROOT) and its fajita output directory are only READ: defines, include
directories, flags and the libraries to link come from the ninja file of the library this
one replaces.  Everything is written under this script's directory (obj/, out/).  Same
method as ../misc/build_oh.py.

usage (on the host that built the OH tree): OH_ROOT=/path/to/oh/src python3 build_oh.py [vdi] [harness]
"""
import os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
RT = '../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
VDI_NINJA = 'obj/drivers/peripheral/sensor/hdi_impl/libhdi_sensor_impl.ninja'
EXE_NINJA = 'obj/base/time/time_service/tools/ohos-query-time-cli/ohos-queryTime_exec.ninja'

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

def compile_cxx(v, source, obj):
    obj.parent.mkdir(parents=True, exist_ok=True)
    cmd = ([CLANG + 'clang++'] + shlex.split(v['defines']) + shlex.split(v['include_dirs']) +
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

# the HAL for kernel HDF sensor drivers is not used by this library
NOT_LINKED = ('libhdi_sensor.z.so', 'libhdi_sensor_impl.z.so')

def build_vdi():
    v = ninja_vars(VDI_NINJA)
    obj = HERE / 'obj/larry_sensor_vdi.o'
    compile_cxx(v, HERE / 'larry_sensor_vdi.cpp', obj)
    (HERE / 'out').mkdir(exist_ok=True)
    full = HERE / 'out/libhdi_sensor_impl.unstripped.so'
    cmd = ([CLANG + 'clang++', '-shared'] + flags(v['ldflags']) + ['-o', str(full), str(obj)] +
           link_inputs(v, drop=NOT_LINKED) + [MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o'] +
           shlex.split(v['libs']) + [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o', '-Wl,-soname=libhdi_sensor_impl.z.so'])
    subprocess.run(cmd, cwd=OUT, check=True)
    strip(full, HERE / 'out/libhdi_sensor_impl.z.so')

def build_harness():
    v = ninja_vars(VDI_NINJA)
    e = ninja_vars(EXE_NINJA)
    obj = HERE / 'obj/sensor_vdi_harness.o'
    compile_cxx(v, HERE / 'sensor_vdi_harness.cpp', obj)
    full = HERE / 'out/sensor-vdi-harness.unstripped'
    cmd = ([CLANG + 'clang++'] + flags(e['ldflags']) + ['-o', str(full), str(obj)] +
           link_inputs(v, drop=NOT_LINKED) + [MUSL + 'Scrt1.o', MUSL + 'crti.o', RT + 'clang_rt.crtbegin.o'] +
           [l for l in shlex.split(e['libs']) if 'ubsan' not in l] + [MUSL + 'crtn.o', RT + 'clang_rt.crtend.o'])
    subprocess.run(cmd, cwd=OUT, check=True)
    strip(full, HERE / 'out/sensor-vdi-harness')

if __name__ == '__main__':
    for what in sys.argv[1:] or ['vdi', 'harness']:
        {'vdi': build_vdi, 'harness': build_harness}[what]()
