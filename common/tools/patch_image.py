#!/usr/bin/env python3
"""Replace or add files in a copy of an ext4 image (an OpenHarmony system or vendor image).

  patch_image.py BASE.img OUT.img STAGE_DIR [LABEL_FOR_NEW_FILES]

STAGE_DIR is laid out as the image's root.  A file that exists in the image is replaced
and keeps its mode, owner, group and SELinux label; a new file gets 0644 root:root and the
given label (default u:object_r:system_lib_file:s0), and its directory must exist.  The
result is checked with e2fsck and every file is read back and compared.

Needs debugfs and e2fsck (e2fsprogs) on PATH; on macOS run it in a Linux container.
"""
import re, shutil, subprocess, sys, tempfile
from pathlib import Path

def debugfs(img, request):
    p = subprocess.run(['debugfs', '-R', request, str(img)], capture_output=True, text=True)
    return p.stdout + p.stderr

def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit(__doc__)
    base, out, stage = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    new_label = sys.argv[4] if len(sys.argv) == 5 else 'u:object_r:system_lib_file:s0'
    files = sorted(p for p in stage.rglob('*') if p.is_file() and not p.is_symlink())
    if not files:
        raise SystemExit('nothing staged in %s' % stage)
    shutil.copyfile(base, out)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        cmds, plan = [], []
        for i, f in enumerate(files):
            rel = f.relative_to(stage).as_posix()
            st = debugfs(out, 'stat /' + rel)
            label_file = tmp / ('label-%d' % i)
            if 'Inode:' in st:
                if 'Type: regular' not in st:
                    raise SystemExit('not a regular file in the image: /' + rel)
                mode = int(re.search(r'Mode:\s+(\d+)', st)[1], 8)
                uid = int(re.search(r'User:\s+(\d+)', st)[1])
                gid = int(re.search(r'Group:\s+(\d+)', st)[1])
                got = subprocess.run(['debugfs', '-R', 'ea_get -f %s /%s security.selinux' % (label_file, rel), str(out)],
                                     capture_output=True, text=True)
                if not label_file.exists() or not label_file.read_bytes():
                    raise SystemExit('no SELinux label on /%s: %s' % (rel, got.stdout + got.stderr))
                cmds.append('rm /' + rel)
                what = 'replaced'
            else:
                parent = '/' + rel.rsplit('/', 1)[0] if '/' in rel else '/'
                if 'Type: directory' not in debugfs(out, 'stat ' + parent):
                    raise SystemExit('directory missing in the image: ' + parent)
                mode, uid, gid = 0o644, 0, 0
                label_file.write_bytes(new_label.encode() + b'\0')
                what = 'new'
            cmds += ['write %s /%s' % (f, rel), 'sif /%s mode 0%o' % (rel, 0o100000 | mode), 'sif /%s uid %d' % (rel, uid),
                     'sif /%s gid %d' % (rel, gid), 'ea_set -f %s /%s security.selinux' % (label_file, rel)]
            plan.append((rel, f, what, mode, uid, gid, label_file.read_bytes().rstrip(b'\0').decode()))
        batch = tmp / 'batch'
        batch.write_text('\n'.join(cmds) + '\n')
        run = subprocess.run(['debugfs', '-w', '-f', str(batch), str(out)], capture_output=True, text=True)
        errors = [l for l in (run.stdout + run.stderr).splitlines()
                  if l and not l.startswith('debugfs ') and not l.startswith('debugfs:') and 'Allocated inode' not in l]
        if errors:
            out.unlink()
            raise SystemExit('debugfs: ' + '; '.join(errors[:10]))
        fsck = subprocess.run(['e2fsck', '-fn', str(out)], capture_output=True, text=True)
        if fsck.returncode != 0:
            out.unlink()
            raise SystemExit('e2fsck failed:\n' + fsck.stdout + fsck.stderr)
        for rel, f, what, mode, uid, gid, label in plan:
            back = tmp / 'back'
            debugfs(out, 'dump /%s %s' % (rel, back))
            if back.read_bytes() != f.read_bytes():
                out.unlink()
                raise SystemExit('read-back mismatch: ' + rel)
            st = debugfs(out, 'stat /' + rel)
            print('%-8s %-52s %9d  0%o %d:%d %s' % (what, rel, f.stat().st_size, int(re.search(r'Mode:\s+(\d+)', st)[1], 8),
                                                    uid, gid, label))
    print('wrote', out, out.stat().st_size)

if __name__ == '__main__':
    main()
