#!/usr/bin/env python3
"""Replace or add files in a copy of an ext4 image (an OpenHarmony system or vendor image).

  patch_image.py BASE.img OUT.img STAGE_DIR [LABEL_FOR_NEW_FILES]

STAGE_DIR is laid out as the image's root.  A file that exists in the image is replaced
and keeps its mode, owner, group and SELinux label.  A new file gets root:root, mode 0755
if the staged file is executable and 0644 otherwise, and the given label (default
u:object_r:system_lib_file:s0).  The label can also be given per directory, as
"bin/=u:object_r:vendor_bin_file:s0,lib64/=u:object_r:vendor_lib_file:s0": the longest
prefix that matches the file's path wins, and a path that matches none is an error.  A
directory that is missing is created (0755 root:root) with the label of its parent.  The
result is checked with e2fsck and every file is read back and compared.

A replaced file's new content goes into blocks that were free; the blocks of the old file
are released but keep what they held.  That is for a tool that writes the changed blocks
under a phone that is running from the old image (ports/larry/tools/sync_image.py): a
library that a hundred processes have mapped must not change under them.  They go on
reading the old blocks until the reboot.

Needs debugfs and e2fsck (e2fsprogs) on PATH; on macOS run it in a Linux container.
"""
import os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

def debugfs(img, request):
    p = subprocess.run(['debugfs', '-R', request, str(img)], capture_output=True, text=True)
    return p.stdout + p.stderr

def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit(__doc__)
    base, out, stage = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    new_label = sys.argv[4] if len(sys.argv) == 5 else 'u:object_r:system_lib_file:s0'
    by_prefix = dict(pair.split('=', 1) for pair in new_label.split(',')) if '=' in new_label else None

    def label_for(rel):
        if by_prefix is None:
            return new_label
        hits = [prefix for prefix in by_prefix if rel.startswith(prefix)]
        if not hits:
            raise SystemExit('no label given for a new file at /' + rel)
        return by_prefix[max(hits, key=len)]
    files = sorted(p for p in stage.rglob('*') if p.is_file() and not p.is_symlink())
    if not files:
        raise SystemExit('nothing staged in %s' % stage)
    shutil.copyfile(base, out)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        cmds, swaps, plan, made, old_blocks = [], [], [], set(), {}

        def need_dir(path):     # path like /lib64/android-camera; returns nothing, queues a mkdir
            if path in ('', '/') or path in made or 'Type: directory' in debugfs(out, 'stat ' + path):
                return
            parent = path.rsplit('/', 1)[0] or '/'
            need_dir(parent)
            parent_label = tmp / ('dirlabel-%d' % len(made))
            if parent in made:      # a directory made just now: same label as it will get
                parent_label.write_bytes(made_labels[parent])
            else:
                subprocess.run(['debugfs', '-R', 'ea_get -f %s %s security.selinux' % (parent_label, parent), str(out)],
                               capture_output=True, text=True)
                if not parent_label.exists() or not parent_label.read_bytes():
                    raise SystemExit('no SELinux label on ' + parent)
            made_labels[path] = parent_label.read_bytes()
            made.add(path)
            cmds.extend(['mkdir ' + path, 'sif %s mode 040755' % path, 'sif %s uid 0' % path, 'sif %s gid 0' % path,
                         'ea_set -f %s %s security.selinux' % (parent_label, path)])
            dirs.append(path)

        made_labels, dirs = {}, []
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
                # written under another name first, so that it cannot land in the old file's blocks
                name = rel + '.new~'
                if 'Inode:' in debugfs(out, 'stat /' + name):
                    raise SystemExit('in the way in the image: /' + name)
                old_blocks[rel] = [int(b) for b in debugfs(out, 'blocks /' + rel).split() if b.isdigit()]
                swaps += ['rm /' + rel, 'ln /%s /%s' % (name, rel), 'unlink /' + name]
                what = 'replaced'
            else:
                need_dir('/' + rel.rsplit('/', 1)[0] if '/' in rel else '/')
                mode, uid, gid = (0o755 if f.stat().st_mode & 0o111 else 0o644), 0, 0     # the bits: root may run anything
                label_file.write_bytes(label_for(rel).encode() + b'\0')
                name = rel
                what = 'new'
            cmds += ['write %s /%s' % (f, name), 'sif /%s mode 0%o' % (name, 0o100000 | mode), 'sif /%s uid %d' % (name, uid),
                     'sif /%s gid %d' % (name, gid), 'ea_set -f %s /%s security.selinux' % (label_file, name)]
            plan.append((rel, f, what, mode, uid, gid, label_file.read_bytes().rstrip(b'\0').decode()))
        batch = tmp / 'batch'
        batch.write_text('\n'.join(cmds + swaps) + '\n')      # every new file first, then the old ones go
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
        for path in dirs:
            if 'Type: directory' not in debugfs(out, 'stat ' + path):
                out.unlink()
                raise SystemExit('directory not created: ' + path)
            print('%-8s %-52s %9s  040755 0:0 %s' % ('new dir', path.lstrip('/') + '/', '', made_labels[path].rstrip(b'\0').decode()))
        size = int(re.search(r'Block size:\s+(\d+)', subprocess.run(['dumpe2fs', '-h', str(out)], capture_output=True, text=True).stdout)[1])
        for rel, f, what, mode, uid, gid, label in plan:
            back = tmp / 'back'
            debugfs(out, 'dump /%s %s' % (rel, back))
            if back.read_bytes() != f.read_bytes():
                out.unlink()
                raise SystemExit('read-back mismatch: ' + rel)
            st = debugfs(out, 'stat /' + rel)
            if what == 'replaced':
                if 'Inode:' in debugfs(out, 'stat /%s.new~' % rel) or not old_blocks[rel]:
                    out.unlink()
                    raise SystemExit('replacing went wrong: /' + rel)
                with open(base, 'rb') as a, open(out, 'rb') as b:
                    for block in old_blocks[rel]:
                        a.seek(block * size)
                        b.seek(block * size)
                        if a.read(size) != b.read(size):
                            out.unlink()
                            raise SystemExit('a block of the old /%s was written over (%d)' % (rel, block))
            print('%-8s %-52s %9d  0%o %d:%d %s' % (what, rel, f.stat().st_size, int(re.search(r'Mode:\s+(\d+)', st)[1], 8),
                                                    uid, gid, label))
    print('wrote', out, out.stat().st_size)

if __name__ == '__main__':
    main()
