#!/usr/bin/env python3
"""The C library of a finished OpenHarmony build (ld-musl-aarch64.so.1), made again with two
source files patched -- without touching that build.

Why: musl names memory regions with prctl(PR_SET_VMA_ANON_NAME), and in two places passes a
name it formatted into a buffer on its own stack: each thread's stack, guard page and signal
stack (pthread_create.c) and each library's .bss (the loader, dynlink.c). Linux copies the name
since 5.17; this phone's 5.4 kernel (Android's version of the call) keeps the pointer and reads
the name from the process at every read of /proc/PID/maps. The names became whatever that stack
later held, newlines included, and parsers of the maps file failed. The patches pass names
that stay: string constants for the threads (stack-names-constant.patch), one kept copy of each
library's .bss name for the loader (bss-names-kept.patch).

Same method as ../c_utils/build_utils.py, whose code this reuses:

  1. compiles the build's own pthread_create.c and dynlink.c (the copies the build made under
     obj/, which are the files it compiled) with the commands the build recorded; the objects
     (LLVM bitcode: musl is built with -flto) must be the build's, byte for byte;
  2. links the build's 1396 objects and archives the way the build did, strips the result the
     way the build did; both libraries must be the build's, byte for byte (the stripped one
     apart from how xz packed its symbol table);
  3. does the same again with the patched sources in the place of the stock ones, and checks
     that the result offers the same names and needs the same libraries.

The tree is only read: the commands run in the build directory or in a directory of links to
it, everything is written under WORK, ccache is left out.

usage: OH_ROOT=/path/to/openharmony [OH_OUT=out/PRODUCT] [WORK=dir] [TOOLCHAIN_NINJA=file]
       python3 build_musl.py
       TOOLCHAIN_NINJA: a readable copy of OH_OUT/toolchain.ninja, when that one is not readable

  WORK/fixed/libc.so   goes to /system/lib/ld-musl-aarch64.so.1 of the system image (the image
                       has the same file at /lib/ld-musl-aarch64.so.1: one file, two names)
"""
import hashlib
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
# relative to the build directory: the build copies musl's sources there and compiles the copies
PORTED = 'obj/third_party/musl/intermidiates/linux/musl_src_ported/'
# source, the target that compiles it (its ninja file and object directory), the patch
SOURCES = [
    ('src/thread/pthread_create.c', 'soft_musl_src_shared_sp', 'stack-names-constant.patch'),
    ('ldso/dynlink.c', 'soft_musl_ldso_shared_sp', 'bss-names-kept.patch'),
]
NINJA = 'obj/third_party/musl/soft_libc_musl_shared_sp.ninja'
LIBRARY = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/sp/libc.so'


def fail(text):
    raise SystemExit('build_musl: ' + text)


if not os.environ.get('OH_ROOT'):
    fail('OH_ROOT is not set\n' + __doc__)
ROOT = Path(os.environ['OH_ROOT']).resolve()
if os.environ.get('OH_OUT'):
    OUT = ROOT / os.environ['OH_OUT']
else:
    found = sorted(ROOT.glob('out/*/' + NINJA))
    if len(found) != 1:
        fail('%d build directories with %s under %s/out: set OH_OUT' % (len(found), NINJA, ROOT))
    OUT = Path(str(found[0])[:-len(NINJA) - 1])
REL = OUT.relative_to(ROOT)
if len(REL.parts) != 2:
    fail('the build directory has to be two levels below the tree (out/PRODUCT)')


def object_of(source, target):
    """The build names objects of sources under its own directory by that directory's path."""
    folder, name = os.path.split(source)
    return 'obj/%s/%s%s/%s/%s.o' % (REL, PORTED, folder, target, os.path.splitext(name)[0])


TOOLCHAIN = Path(os.environ.get('TOOLCHAIN_NINJA') or OUT / 'toolchain.ninja')
WORK = Path(os.environ.get('WORK') or HERE / 'work').resolve()
if ROOT in WORK.parents or WORK == ROOT:
    fail('WORK is inside the tree')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def same(mine, theirs, what):
    a, b = sha(mine), sha(theirs)
    if a != b:
        fail('%s differs from the build\'s:\n  %s  %s\n  %s  %s' % (what, a[:16], mine, b[:16], theirs))
    print('  same as the build\'s: %s (%s...)' % (what, a[:16]))


def same_stripped(mine, theirs, tools):
    """The stripped library carries a small symbol table packed with xz, and xz packs the same
    bytes differently from one version to the next.  So if the files differ, compare the
    library without that section, and the section unpacked."""
    if sha(mine) == sha(theirs):
        return same(mine, theirs, 'libc.so')
    parts = []
    for tag, path in (('mine', mine), ('theirs', theirs)):
        packed, rest = WORK / ('compare.%s.xz' % tag), WORK / ('compare.%s.so' % tag)
        run([tools / 'llvm-objcopy', '--dump-section', '.gnu_debugdata=%s' % packed, path, WORK / 'compare.unused'], WORK)
        run([tools / 'llvm-objcopy', '--remove-section', '.gnu_debugdata', path, rest], WORK)
        table = run(['xz', '-dc', packed], WORK, capture_output=True).stdout
        parts.append((sha(rest), hashlib.sha256(table).hexdigest()))
    if parts[0] != parts[1]:
        fail('libc.so differs from the build\'s, also apart from how its symbol table is packed')
    print('  same as the build\'s: libc.so, apart from how xz packed its symbol table '
          '(the rest %s..., the table unpacked %s...)' % (parts[0][0][:16], parts[0][1][:16]))


def run(cmd, cwd, **kw):
    done = subprocess.run([str(c) for c in cmd], cwd=str(cwd), **kw)
    if done.returncode:
        fail('failed (%d): %s' % (done.returncode, ' '.join(str(c) for c in cmd)[:400]))
    return done


# ---- what the build recorded

def ninja_file(name):
    """(the file's own variables, the solink or link statement: inputs and variables)"""
    top, link, at = {}, None, None
    for line in (OUT / name).read_text().splitlines():
        m = re.match(r'^(\s*)(\w+) = (.*)$', line)
        if m:
            (at if m[1] and at is not None else top)[m[2]] = m[3]
            continue
        at = None
        m = re.match(r'^build (.+?): (solink|link) (.*)$', line)
        if m:
            link = {'inputs': m[3].split(' | ')[0].split(' || ')[0].split()}
            at = link
    return top, link


def rule(name):
    """The command and response file of a toolchain rule."""
    found, at = {}, False
    for line in TOOLCHAIN.read_text().splitlines():
        if line.startswith('rule '):
            at = line == 'rule ' + name
        elif at:
            m = re.match(r'^\s+(\w+) = (.*)$', line)
            if m:
                found[m[1]] = m[2]
    if 'command' not in found:
        fail('no rule %s in toolchain.ninja' % name)
    return found


def expand(text, scope):
    def value(m):
        if m[1] not in scope:
            fail('the build uses ${%s}, which this script does not know' % m[1])
        return scope[m[1]]
    return re.sub(r'\$\{(\w+)\}', value, text)


# ---- step 1 and 3: one source file, compiled as the build compiled it

def link_to(link, target):
    if link.is_symlink():
        if os.readlink(link) != str(target):
            fail('%s points somewhere else: use a new WORK' % link)
    elif link.exists():
        fail('%s is in the way: use a new WORK' % link)
    else:
        link.symlink_to(target)


def mirror(name, rel, source):
    """A directory that reads like the tree -- links into it -- except for the one source file,
    which lies in the build directory. The compiler then gets the very command line of the
    build, relative paths and all, and reads the patched file where the stock one is."""
    top = WORK / name / 'tree'
    parts = list(REL.parts) + list(Path(rel).parts)
    real, mine = ROOT, top
    mine.mkdir(parents=True, exist_ok=True)
    for depth, part in enumerate(parts):
        for entry in sorted(os.listdir(real)):
            if entry != part:
                link_to(mine / entry, real / entry)
        real, mine = real / part, mine / part
        if depth < len(parts) - 1:
            mine.mkdir(exist_ok=True)
    shutil.copyfile(source, mine)
    return top / REL


def compile_source(name, rel, source, top):
    """The stock source is compiled in the build directory itself, a patched one in a mirror."""
    cwd = OUT if source is None else mirror(name + '-' + Path(rel).stem, rel, source)
    obj = WORK / name / (Path(rel).stem + '.o')
    obj.parent.mkdir(parents=True, exist_ok=True)
    command = rule('cc')['command']
    command = re.sub(r'^\S*ccache\s+', '', command)             # the build's cache is not ours to fill
    scope = dict(top, out=str(obj))
    scope['in'] = rel
    cmd = shlex.split(expand(command, scope))
    # the directory the build ran in goes into the debug information; say it, since we may run elsewhere
    cmd.insert(1, '-fdebug-compilation-dir=' + str(OUT))
    run(cmd, cwd)
    return obj


# ---- step 2 and 3: the library, linked and stripped as the build did it

def link_library(name, top, link, replaced=None):
    solink = rule('solink')
    out = WORK / name
    full = out / 'lib.unstripped' / 'libc.so'
    final = out / 'libc.so'
    rsp = out / 'libc.so.rsp'
    full.parent.mkdir(parents=True, exist_ok=True)
    replaced = replaced or {}
    inputs = [str(replaced.get(i, i)) for i in link['inputs']]
    for i, new in replaced.items():
        if str(new) not in inputs:
            fail('the link statement does not name ' + i)
    scope = dict(top)
    scope.update({k: v for k, v in link.items() if k != 'inputs'})
    scope.setdefault('solibs', '')
    scope['in'] = ' '.join(inputs)
    rsp.write_text(expand(solink['rspfile_content'], scope))

    wrapper, command = solink['command'].split(' -- ', 1)
    for old, new in (('@"${output_dir}/${target_output_name}${output_extension}.rsp"', '@"%s"' % rsp),
                     ('"${root_out_dir}/lib.unstripped/${output_dir}/${target_output_name}${output_extension}"', '"%s"' % full)):
        if command.count(old) != 1:
            fail('the solink rule is not the one this script was written for: ' + old)
        command = command.replace(old, new)
    cache = re.compile(r'-Wl,--thinlto-cache-dir=\S+')
    if len(cache.findall(scope['ldflags'])) > 1:
        fail('more than one ThinLTO cache in the link flags')
    scope['ldflags'] = cache.sub('-Wl,--thinlto-cache-dir=%s' % (WORK / 'thinlto-cache'), scope['ldflags'])
    env = dict(os.environ, LC_ALL='C')                          # as the build's wrapper sets it
    run(shlex.split(expand(command, scope)), OUT, env=env)

    # the wrapper's two steps after the link: strip, then the small symbol table for backtraces
    args = dict(a.split('=', 1) for a in shlex.split(wrapper) if a.startswith('--') and '=' in a)
    if '--mini-debug' not in shlex.split(wrapper) or '--strip' not in args or '--clang-base-dir' not in args:
        fail('the solink rule is not the one this script was written for (strip, mini debug)')
    run([args['--strip'], '-o', final, full], OUT)
    script = ROOT / 'build/toolchain/mini_debug_info.py'
    run([sys.executable, '-B', script, '--unstripped-path', full, '--stripped-path', final,
         '--root-path', ROOT, '--clang-base-dir', args['--clang-base-dir']], out)
    return full, final


def dynamic(path, clang_bin):
    """The names a library offers and asks for, and the libraries it needs."""
    nm = run([clang_bin / 'llvm-nm', '-D', '--format=posix', path], OUT, capture_output=True, text=True).stdout
    names = sorted((l.split()[0], l.split()[1]) for l in nm.splitlines() if l.strip())
    elf = run([clang_bin / 'llvm-readelf', '-d', path], OUT, capture_output=True, text=True).stdout
    return names, [l.split('[')[1].rstrip(']') for l in elf.splitlines() if 'NEEDED' in l or 'SONAME' in l]


def main():
    libtop, link = ninja_file(NINJA)
    sources = []
    for source, target, patch in SOURCES:
        top, _ = ninja_file('obj/third_party/musl/%s.ninja' % target)
        obj = object_of(source, target)
        if not link or obj not in link['inputs']:
            fail('%s does not link %s' % (NINJA, obj))
        sources.append((PORTED + source, top, obj, patch))
    WORK.mkdir(parents=True, exist_ok=True)
    print('tree %s, build %s, work %s' % (ROOT, REL, WORK))

    print('1. the build\'s sources, compiled here')
    for rel, top, obj, _ in sources:
        same(compile_source('stock', rel, None, top), OUT / obj, os.path.basename(obj))

    print('2. the build\'s objects, linked and stripped here')
    full, final = link_library('stock', libtop, link)
    same(full, OUT / 'lib.unstripped' / LIBRARY, 'libc.so before stripping')
    clang_bin = (OUT / shlex.split(rule('cc')['command'].replace('/usr/bin/ccache ', ''))[0]).parent
    same_stripped(final, OUT / LIBRARY, clang_bin)

    print('3. the same with the patches')
    replaced = {}
    for rel, top, obj, patch in sources:
        patched = WORK / 'fixed' / 'patched' / os.path.basename(rel)
        patched.parent.mkdir(parents=True, exist_ok=True)
        run(['patch', '-s', '-o', patched, OUT / rel, HERE / patch], WORK)
        replaced[obj] = compile_source('fixed', rel, patched, top)
    full, fixed = link_library('fixed', libtop, link, replaced=replaced)
    old, new = dynamic(final, clang_bin), dynamic(fixed, clang_bin)
    gone = [n for n in old[0] if n not in new[0]]
    come = [n for n in new[0] if n not in old[0]]
    offered = lambda names: [n for n, kind in names if kind != 'U']
    wanted = lambda names: [n for n, kind in names if kind == 'U']
    print('  offers %d names as before: %s' % (len(offered(old[0])), 'yes' if not offered(gone) and not offered(come) else
          'NO, gone %s, new %s' % (offered(gone), offered(come))))
    print('  no longer asks for: %s; newly asks for: %s' % (', '.join(wanted(gone)) or 'nothing', ', '.join(wanted(come)) or 'nothing'))
    print('  needs: %s' % ', '.join(new[1]) + ('' if old[1] == new[1] else '   (WAS: %s)' % ', '.join(old[1])))
    if offered(gone) or offered(come) or old[1] != new[1]:
        fail('the patched library does not offer what the stock one offers')
    print('  %s  %d bytes  sha256 %s' % (fixed, fixed.stat().st_size, sha(fixed)))
    print('  (stock: %d bytes  sha256 %s)' % (final.stat().st_size, sha(final)))


if __name__ == '__main__':
    main()
