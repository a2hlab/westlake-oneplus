#!/usr/bin/env python3
"""libutils.z.so of a finished OpenHarmony build, made again with one source file patched
(remove-without-faccessat2.patch) -- without touching that build.

The straight way is to apply the patch in the tree and build the image again.  This is for
when that is not on offer (the tree is somebody else's, or an image built days ago is on
the phone and only this library is to change).

What it does

  1. compiles the tree's own directory_ex.cpp with the command the build recorded and
     checks that the object is, byte for byte, the one the build made;
  2. links the build's objects the way the build did, strips the result the way the build
     did, and checks that both libraries are, byte for byte, the build's (the stripped one
     apart from how xz packed its symbol table, which depends on the version of xz);
  3. does the same again with the patched source in the place of the stock one;
  4. builds rmtest, which removes a directory tree with whichever libutils it is run with.

1 and 2 are what makes 3 worth trusting: the new library is the stock one plus the patch,
with the same compiler, flags, objects and order.  If a check fails the script stops.

The tree is only read: the commands run in a directory of links to it, the objects and
libraries are written under WORK, the ThinLTO cache is a new one there, ccache is left out.

usage: OH_ROOT=/path/to/openharmony [OH_OUT=out/PRODUCT] [WORK=dir] python3 build_utils.py

  WORK/fixed/libutils.z.so     goes to system/lib64/chipset-sdk-sp/ of the system image
  WORK/rmtest                  test tool (see rmtest.cpp)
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
SOURCE = 'commonlibrary/c_utils/base/src/directory_ex.cpp'
NINJA = 'obj/commonlibrary/c_utils/base/utils.ninja'
OBJECT = 'obj/commonlibrary/c_utils/base/src/utils/directory_ex.o'
LIBRARY = 'commonlibrary/c_utils/libutils.z.so'
# an executable of the tree's own, for the flags and start files of the test tool
EXE_NINJA = 'obj/base/time/time_service/tools/ohos-query-time-cli/ohos-queryTime_exec.ninja'


def fail(text):
    raise SystemExit('build_utils: ' + text)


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
        return same(mine, theirs, 'libutils.z.so')
    parts = []
    for tag, path in (('mine', mine), ('theirs', theirs)):
        packed, rest = WORK / ('compare.%s.xz' % tag), WORK / ('compare.%s.so' % tag)
        run([tools / 'llvm-objcopy', '--dump-section', '.gnu_debugdata=%s' % packed, path, WORK / 'compare.unused'], WORK)
        run([tools / 'llvm-objcopy', '--remove-section', '.gnu_debugdata', path, rest], WORK)
        table = run(['xz', '-dc', packed], WORK, capture_output=True).stdout
        parts.append((sha(rest), hashlib.sha256(table).hexdigest()))
    if parts[0] != parts[1]:
        fail('libutils.z.so differs from the build\'s, also apart from how its symbol table is packed')
    print('  same as the build\'s: libutils.z.so, apart from how xz packed its symbol table '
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
    for line in (OUT / 'toolchain.ninja').read_text().splitlines():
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


def mirror(name, source):
    """A directory that reads like the tree -- links into it -- except for the one source
    file.  The compiler then gets the very command line of the build, relative paths and
    all, and reads the patched file where the stock one is."""
    top = WORK / name / 'tree'
    parts = Path(SOURCE).parts
    real, mine = ROOT, top
    mine.mkdir(parents=True, exist_ok=True)
    for depth, part in enumerate(parts):
        for entry in sorted(os.listdir(real)):
            if entry != part and not (depth == 0 and entry == REL.parts[0]):
                link_to(mine / entry, real / entry)
        real, mine = real / part, mine / part
        if depth < len(parts) - 1:
            mine.mkdir(exist_ok=True)
    shutil.copyfile(source, mine)
    cwd = top / REL
    cwd.mkdir(parents=True, exist_ok=True)
    for entry in ('obj', 'gen', 'override'):        # what the include paths of the build go through
        if (OUT / entry).exists():
            link_to(cwd / entry, OUT / entry)
    return cwd


def compile_source(name, source, top):
    cwd = mirror(name, source)
    obj = WORK / name / 'directory_ex.o'
    command = rule('cxx')['command']
    command = re.sub(r'^\S*ccache\s+', '', command)             # the build's cache is not ours to fill
    scope = dict(top, out=str(obj))
    scope['in'] = '../../' + SOURCE
    cmd = shlex.split(expand(command, scope))
    # the directory the build ran in goes into the debug information; say it, since we run elsewhere
    cmd.insert(1, '-fdebug-compilation-dir=' + str(OUT))
    run(cmd, cwd)
    return obj


# ---- step 2 and 3: the library, linked and stripped as the build did it

def link_library(name, top, link, replaced=None):
    solink = rule('solink')
    out = WORK / name
    full = out / 'lib.unstripped' / 'libutils.z.so'
    final = out / 'libutils.z.so'
    rsp = out / 'libutils.z.so.rsp'
    full.parent.mkdir(parents=True, exist_ok=True)
    inputs = [str(replaced) if replaced and i == OBJECT else i for i in link['inputs']]
    if replaced and str(replaced) not in inputs:
        fail('the link statement does not name ' + OBJECT)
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


# ---- step 4: the test tool, with the flags of an executable of the tree

DROP = re.compile(r'^(-flto(=.*)?|-fsplit-lto-unit|-f(no-)?sanitize.*|-ftrap-function=.*|-fcfi-trap-function=.*'
                  r'|-Werror|-Wl,--lto-O0|-Wl,--thinlto.*|-Wl,--version-script=.*cfi.*)$')


def build_test(top, library):
    exe, exe_link = ninja_file(EXE_NINJA)
    if not exe_link:
        fail('no link statement in ' + EXE_NINJA)
    exe.update({k: v for k, v in exe_link.items() if k != 'inputs'})
    clang = shlex.split(rule('cxx')['command'].replace('/usr/bin/ccache ', ''))[0]
    keep = lambda text: [f for f in shlex.split(text) if not DROP.match(f)]
    obj, full, final = WORK / 'rmtest.o', WORK / 'rmtest.unstripped', WORK / 'rmtest'
    run([clang] + shlex.split(top['defines']) + shlex.split(top['include_dirs']) + keep(top['cflags']) +
        keep(top['cflags_cc']) + ['-c', HERE / 'rmtest.cpp', '-o', obj], OUT)
    musl = 'obj/third_party/musl/usr/lib/aarch64-linux-ohos/'
    rt = str(Path(clang).parent.parent / 'lib/clang/15.0.4/lib/aarch64-linux-ohos') + '/'
    run([clang] + keep(exe['ldflags']) + ['-o', full, obj, library, musl + 'Scrt1.o', musl + 'crti.o',
        rt + 'clang_rt.crtbegin.o'] + [l for l in shlex.split(exe['libs']) if 'ubsan' not in l] +
        [musl + 'crtn.o', rt + 'clang_rt.crtend.o'], OUT)
    run([str(Path(clang).parent / 'llvm-strip'), '--strip-unneeded', '-o', final, full], OUT)
    return final


def dynamic(path, clang_bin):
    """The names a library offers and asks for, and the libraries it needs."""
    nm = run([clang_bin / 'llvm-nm', '-D', '--format=posix', path], OUT, capture_output=True, text=True).stdout
    names = sorted((l.split()[0], l.split()[1]) for l in nm.splitlines() if l.strip())
    elf = run([clang_bin / 'llvm-readelf', '-d', path], OUT, capture_output=True, text=True).stdout
    return names, [l.split('[')[1].rstrip(']') for l in elf.splitlines() if 'NEEDED' in l or 'SONAME' in l]


def main():
    top, link = ninja_file(NINJA)
    if not link or OBJECT not in link['inputs']:
        fail('%s does not link %s' % (NINJA, OBJECT))
    WORK.mkdir(parents=True, exist_ok=True)
    print('tree %s, build %s, work %s' % (ROOT, REL, WORK))

    print('1. the stock source, compiled here')
    obj = compile_source('stock', ROOT / SOURCE, top)
    same(obj, OUT / OBJECT, 'directory_ex.o')

    print('2. the build\'s objects, linked and stripped here')
    full, final = link_library('stock', top, link)
    same(full, OUT / 'lib.unstripped' / LIBRARY, 'libutils.z.so before stripping')
    clang_bin = (OUT / shlex.split(rule('cxx')['command'].replace('/usr/bin/ccache ', ''))[0]).parent
    same_stripped(final, OUT / LIBRARY, clang_bin)

    print('3. the same with the patch')
    patched = WORK / 'fixed' / 'directory_ex.cpp'
    patched.parent.mkdir(parents=True, exist_ok=True)
    run(['patch', '-s', '-o', patched, ROOT / SOURCE, HERE / 'remove-without-faccessat2.patch'], WORK)
    obj = compile_source('fixed', patched, top)
    full, fixed = link_library('fixed', top, link, replaced=obj)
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

    print('4. the test tool')
    test = build_test(top, fixed)
    print('  %s  %d bytes' % (test, test.stat().st_size))


if __name__ == '__main__':
    main()
