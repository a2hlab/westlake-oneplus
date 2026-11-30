#!/usr/bin/env python3
"""Put the staged files (./stage, laid out as /vendor) into a copy of an N30 OH vendor image.

  build_vendor.py BASE.img OUT.img

BASE.img is the vendor image that platform/build-vendor.py made (see docs/FLASHING.md for
what else it has to contain).  The binaries are not in the repository: build them and
run ./stage-binaries.sh first (docs/BINARIES.md).  Needs debugfs and e2fsck (e2fsprogs)
on PATH; on macOS run it in a Linux container.
Files that already exist in the image are replaced; modes, owners and SELinux labels follow
the image's own conventions for each directory.  The result is checked with e2fsck.
"""
import subprocess, sys, tempfile, shutil
from pathlib import Path

HERE = Path(__file__).resolve().parent
STAGE = HERE / 'stage'
# directory prefix -> (mode, gid, SELinux type)
RULES = [
    ('bin/', (0o100755, 2000, 'vendor_bin_file')),
    ('lib64/', (0o100644, 0, 'vendor_lib_file')),
    ('etc/', (0o100644, 0, 'vendor_etc_file')),
]

# empty directories to add (mount points for bin/larry-mounts.sh): path -> SELinux type
DIRS = ['android', 'android/system', 'android/vendor', 'android/odm', 'android/vendor_dlkm', 'android/firmware']
DIR_TYPE = 'vendor_file'

def debugfs(img, request, write=False):
    p = subprocess.run(['debugfs'] + (['-w'] if write else []) + ['-R', request, str(img)], capture_output=True, text=True)
    return p.stdout + p.stderr

def main():
    base, out = Path(sys.argv[1]), Path(sys.argv[2])
    files = sorted(p for p in STAGE.rglob('*') if p.is_file())
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        img = tmp / 'vendor.img'
        shutil.copyfile(base, img)
        cmds = []
        dirlabel = tmp / 'label-dir'
        dirlabel.write_bytes(('u:object_r:%s:s0' % DIR_TYPE).encode() + b'\0')
        for d in DIRS:
            if 'Inode:' not in debugfs(img, 'stat /' + d):
                cmds.append('mkdir /' + d)
            cmds += ['sif /%s mode 040755' % d, 'sif /%s uid 0' % d, 'sif /%s gid 0' % d,
                     'ea_set -f %s /%s security.selinux' % (dirlabel, d)]
        for i, f in enumerate(files):
            rel = f.relative_to(STAGE).as_posix()
            rule = next((r for prefix, r in RULES if rel.startswith(prefix)), None)
            if rule is None:
                raise SystemExit('no rule for ' + rel)
            mode, gid, setype = rule
            parent = '/' + rel.rsplit('/', 1)[0]
            if 'Inode:' not in debugfs(img, 'stat ' + parent):
                raise SystemExit('directory missing in image: ' + parent)
            if 'Inode:' in debugfs(img, 'stat /' + rel):
                cmds.append('rm /' + rel)
            label = tmp / ('label-%d' % i)
            label.write_bytes(('u:object_r:%s:s0' % setype).encode() + b'\0')
            cmds += ['write %s /%s' % (f, rel), 'sif /%s mode 0%o' % (rel, mode), 'sif /%s uid 0' % rel,
                     'sif /%s gid %d' % (rel, gid), 'ea_set -f %s /%s security.selinux' % (label, rel)]
        batch = tmp / 'batch'
        batch.write_text('\n'.join(cmds) + '\n')
        run = subprocess.run(['debugfs', '-w', '-f', str(batch), str(img)], capture_output=True, text=True)
        errors = [l for l in (run.stdout + run.stderr).splitlines()
                  if l and not l.startswith('debugfs ') and not l.startswith('debugfs:') and 'Allocated inode' not in l]
        if errors:
            raise SystemExit('debugfs: ' + '; '.join(errors[:10]))
        fsck = subprocess.run(['e2fsck', '-fn', str(img)], capture_output=True, text=True)
        if fsck.returncode != 0:
            raise SystemExit('e2fsck failed:\n' + fsck.stdout + fsck.stderr)
        for d in DIRS:
            st = debugfs(img, 'stat /' + d)
            if 'Type: directory' not in st:
                raise SystemExit('directory not created: ' + d)
            print('%-46s %s %s' % (d + '/', st.split('Mode:')[1].split()[0], DIR_TYPE))
        for f in files:      # read every file back and compare
            rel = f.relative_to(STAGE).as_posix()
            back = tmp / 'back'
            debugfs(img, 'dump /%s %s' % (rel, back))
            if back.read_bytes() != f.read_bytes():
                raise SystemExit('read-back mismatch: ' + rel)
            st = debugfs(img, 'stat /' + rel)
            ea = debugfs(img, 'ea_list /' + rel)
            print('%-46s %s %s' % (rel, st.split('Mode:')[1].split()[0], ea.split('= ')[1].split('\\000')[0].strip('"') if '= ' in ea else '?'))
        shutil.copyfile(img, out)
    print('wrote', out, out.stat().st_size)

if __name__ == '__main__':
    main()
