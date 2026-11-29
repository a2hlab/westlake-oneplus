#!/usr/bin/env python3
"""Build libdisplay_composer_vendor.z.so for the N30 from a patched copy of display_device/.

  OH_ROOT=/path/to/oh/src build_composer.py SRC_DIR WORK_DIR RECIPE_DIR

SRC_DIR     a copy of device/soc/qualcomm/sdm845/hardware/display/src/display_device with
            this directory's composer patches applied (0001, 0003, 0004, 0005, 0007 and 0008)
WORK_DIR    gets every output: objects, dependency files, ThinLTO cache and the library
RECIPE_DIR  how the finished OpenHarmony 7.0 build compiled and linked this library:
              commands.json  the compilation database entries of its sources ("directory" is
                             $OH_ROOT/out/fajita, "command" ends in the clang++ command line)
              link.txt       its link command line (everything after the first "--" is run;
                             the object list is the argument that starts with "@")
              deps.rsp       that object list
            The three files were taken from the build's ninja files during the port; they
            are not in the repository and recording them is not scripted.

The recorded commands are run from the build's output directory ($OH_ROOT/out/fajita), which
is only read.  A build of unmodified sources is the check that the recipe is right: it has to
give the library that the image already holds, bit for bit.
"""
import concurrent.futures, json, os, shlex, subprocess, sys
from pathlib import Path

if len(sys.argv) != 4:
    raise SystemExit(__doc__)
RECIPE = Path(sys.argv[3])
ROOT = Path(os.environ.get('OH_ROOT') or sys.exit('OH_ROOT is not set: the OpenHarmony source tree whose out/fajita holds the finished build'))
OUT = ROOT / 'out/fajita'          # cwd of the recorded commands (relative include paths)

def main():
    src, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    work.mkdir(parents=True, exist_ok=True)
    entries = [e for e in json.loads((RECIPE / 'commands.json').read_text()) if e['file'].endswith('.cpp')]

    def compile_one(entry):
        assert entry['directory'] == str(OUT), entry['directory']
        cc = shlex.split(entry['command'])
        cc = cc[cc.index(next(a for a in cc if a.endswith('/clang++'))):]
        cc.insert(1, '-I' + str(src))
        old = cc[cc.index('-o') + 1]
        name = Path(entry['file']).name
        obj = work / (Path(name).stem + '.o')
        cc[cc.index('-o') + 1] = str(obj)
        cc[cc.index('-c') + 1] = str(src / name)
        cc[cc.index('-MF') + 1] = str(work / (Path(name).stem + '.d'))
        p = subprocess.run(cc, cwd=OUT, capture_output=True, text=True)
        if p.returncode != 0:
            raise SystemExit('compile failed: %s\n%s' % (name, p.stderr[-6000:]))
        return old, str(obj)

    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        replaced = dict(pool.map(compile_one, entries))
    ld = shlex.split((RECIPE / 'link.txt').read_text())
    ld = ld[ld.index('--') + 1:]
    ld = [a.replace('thinlto-cache-dir=thinlto-cache', 'thinlto-cache-dir=' + str(work / 'thin-cache')) for a in ld]
    full = work / 'composer.full'
    ld[ld.index('-o') + 1] = str(full)
    objs = shlex.split((RECIPE / 'deps.rsp').read_text())
    assert replaced.keys() <= set(objs), sorted(replaced.keys() - set(objs))
    i = next(i for i, a in enumerate(ld) if a.startswith('@'))
    ld[i:i + 1] = [replaced.get(o, o) for o in objs]
    p = subprocess.run(ld, cwd=OUT, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit('link failed:\n' + p.stderr[-6000:])
    lib = work / 'libdisplay_composer_vendor.z.so'
    subprocess.run([str(ROOT / 'prebuilts/clang/ohos/linux-x86_64/llvm/bin/llvm-strip'), '--strip-unneeded',
                    '-o', str(lib), str(full)], check=True)
    print('built', lib, lib.stat().st_size, 'bytes from', len(replaced), 'sources')

if __name__ == '__main__':
    main()
