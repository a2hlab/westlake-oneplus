#!/usr/bin/env python3
"""Build larry-btohtest (a test client of OpenHarmony's Bluetooth framework) outside the OH tree.

The OH tree ($OH_ROOT) and its fajita output directory are only READ: compiler flags,
headers and the libraries to link against are those of the tree's own Bluetooth command line
tool (foundation/communication/bluetooth/tools/ohos-bluetoothTool), taken from its ninja file.
Everything is written under this script's directory (obj/, out/).

usage (on the host that built the OH tree): OH_ROOT=/path/to/oh/src python3 build_ohtest.py
"""
import os, re, shlex, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = TREE / 'out/fajita'
NINJA = OUT / 'obj/foundation/communication/bluetooth/tools/ohos-bluetoothTool/ohos-bluetoothTool_exec.ninja'
CLANG = '../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/'
MUSL = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'

# link-time optimisation and control-flow integrity need the tree's own build of every object
DROP = ('-flto', '-fsplit-lto-unit', '-fsanitize', '-fcfi', '-ftrap-function', '-Werror', '-Wl,--thinlto',
        '-Wl,--lto', '-Wl,--version-script', '-Wl,--gdb-index', '-g2', '-ggnu-pubnames',
        '-enable-trivial-auto-var-init-zero-knowing-it-will-be-removed-from-clang', '-ftrivial-auto-var-init')

def keep(flags):
    return [f for f in flags if not f.startswith(DROP)]

def main():
    v = {}
    link = None
    for line in NINJA.read_text().splitlines():
        m = re.match(r'^\s*(\w+) = (.*)$', line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith('build ') and ': link ' in line:
            link = line
    obj = HERE / 'obj'; out = HERE / 'out'
    obj.mkdir(exist_ok=True); out.mkdir(exist_ok=True)
    src = HERE / 'larry-btohtest.cpp'
    o = obj / 'larry-btohtest.o'
    cmd = ([CLANG + 'clang++'] + shlex.split(v['defines']) + shlex.split(v['include_dirs']) +
           keep(shlex.split(v['cflags'])) + keep(shlex.split(v['cflags_cc'])) + ['-c', str(src), '-o', str(o)])
    subprocess.run(cmd, cwd=OUT, check=True)
    inputs = link.split(': link ', 1)[1].split(' | ')[0].split()
    solibs = [i for i in inputs if not i.endswith('.o')]
    full = out / 'larry-btohtest.unstripped'
    final = out / 'larry-btohtest'
    cmd = ([CLANG + 'clang++'] + keep(shlex.split(v['ldflags'])) + ['-o', str(full), MUSL + 'Scrt1.o', MUSL + 'crti.o',
           '-Wl,--start-group', str(o)] + solibs + shlex.split(v['libs']) + ['-Wl,--end-group', MUSL + 'crtn.o'])
    subprocess.run(cmd, cwd=OUT, check=True)
    subprocess.run([CLANG + 'llvm-strip', '--strip-unneeded', '-o', str(final), str(full)], cwd=OUT, check=True)
    print('built', final, final.stat().st_size)

if __name__ == '__main__':
    main()
