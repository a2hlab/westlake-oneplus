"""Update a partition of a phone that runs OpenHarmony from the running phone, without fastboot.

The hdc root shell can write the phone's block devices.  Given the image that is on the
phone now (OLD) and the image wanted (NEW), this sends only the 4 KiB blocks that differ
and writes them in place:

  1. the partition on the phone must hash to OLD (otherwise nothing is written)
  2. changed blocks go to /data/local/tmp/sync and are written with dd
  3. caches are dropped and the whole partition is read back: it must hash to NEW

The partition stays mounted read-only while this runs, and the kernel keeps serving cached
old blocks: REBOOT RIGHT AFTER.  Images made with patch_image.py (beside this file) suit
this: a replaced file goes into free blocks, so what the running system has mapped stays
intact until that reboot.

The partition is a block device of the phone, or a byte range of one (--range): where the
OpenHarmony partitions lie inside another partition, the model's own script works out the
range and calls sync() here (ports/larry/tools/sync_image.py does that for the N30, whose
partitions are ranges of `super`).

usage: HDC_TARGET=<target> sync_image.py DEVICE OLD.img NEW.img [--range OFFSET SIZE] [--freeze PROCESS]
       environment: HDC_TARGET, or SERIAL if that is not set (the hdc target, required: this
       writes to the phone, so the phone is always named); HDC (path of hdc, default "hdc")
       DEVICE: the block device on the phone, for example /dev/block/by-name/vendor_b
       --range OFFSET SIZE: the partition is SIZE bytes at byte OFFSET of DEVICE (whole
       4096-byte blocks); without it, the whole device
       --freeze PROCESS: stop (SIGSTOP) that process just before the write.  For a write
       that replaces libraries a critical service has mapped: after the write it would
       fault in changed pages, crash, restart with a half-updated system, and five
       crashes of a critical service make init reboot the phone.  Frozen, it does nothing
       until the reboot that has to follow anyway.

Where it has run: on the N30 for every image change of that port, always as a range of
`super` that the phone has mapped through a loop device.  On the OnePlus 6 against a
scratch loop device over a file, as a whole device and as a range of it: not against one
of that phone's partitions.  A partition that is mounted directly has not been written
this way: there the mounted file system shares the block device's cache, so try it on a
phone that can be re-flashed before relying on it.
"""
import hashlib, os, subprocess, sys, tempfile
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
TARGET = os.environ.get('HDC_TARGET') or os.environ.get('SERIAL') or ''
BS = 4096
WORK = '/data/local/tmp/sync'

def sh(cmd, timeout=600):
    p = subprocess.run([HDC, '-t', TARGET, 'shell', cmd], capture_output=True, text=True, timeout=timeout)
    return p.stdout.strip()

def device_size(device):
    """Size in bytes of a block device of the phone."""
    got = sh(f'blockdev --getsize64 {device}')
    if not got.isdigit():
        raise SystemExit(f'cannot read the size of {device}: {got}')
    return int(got)

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for data in iter(lambda: f.read(4 << 20), b''):
            h.update(data)
    return h.hexdigest()

def phone_digest(device, first, blocks):
    out = sh(f'dd if={device} bs={BS} skip={first} count={blocks} 2>/dev/null | sha256sum')
    return out.split()[0] if out else ''

def sync(device, offset, size, old, new, freeze=None, name=None):
    """Bring the SIZE bytes at byte OFFSET of DEVICE from OLD to NEW (see the top of this file).

    NAME is what the messages call the partition (default: DEVICE)."""
    name = name or device
    old, new = Path(old), Path(new)
    if offset < 0 or size <= 0 or offset % BS or size % BS:
        raise SystemExit(f'{name}: offset {offset}, size {size} are not whole {BS}-byte blocks')
    if old.stat().st_size != size or new.stat().st_size != size:
        raise SystemExit(f'image size is not the partition size ({size} bytes on the phone)')
    first, blocks = offset // BS, size // BS
    want_old, want_new = digest(old), digest(new)
    have = phone_digest(device, first, blocks)
    if have == want_new:
        print('phone already has NEW', want_new[:16]); return
    if have != want_old:
        raise SystemExit(f'phone has {have[:16]}, expected OLD {want_old[:16]}: nothing written')
    runs = []          # (first block, count)
    with open(old, 'rb') as a, open(new, 'rb') as b, tempfile.NamedTemporaryFile(suffix='.delta') as delta:
        for i in range(blocks):
            x, y = a.read(BS), b.read(BS)
            if x != y:
                if runs and runs[-1][0] + runs[-1][1] == i:
                    runs[-1][1] += 1
                else:
                    runs.append([i, 1])
                delta.write(y)
        delta.flush()
        changed = sum(n for _, n in runs)
        print(f'{name}: {changed} of {blocks} blocks differ in {len(runs)} runs ({changed * BS / 2**20:.1f} MiB)')
        script = ['set -e', f'cd {WORK}']
        pos = 0
        for start, count in runs:
            script.append(f'dd if=delta.bin of={device} bs={BS} skip={pos} seek={first + start} count={count} conv=notrunc 2>/dev/null')
            pos += count
        script += ['set +e', 'sync', f'blockdev --flushbufs {device}', 'echo 3 > /proc/sys/vm/drop_caches', 'echo written']
        with tempfile.NamedTemporaryFile('w', suffix='.sh') as s:
            s.write('\n'.join(script) + '\n'); s.flush()
            sh(f'rm -rf {WORK}; mkdir -p {WORK}')
            for local, remote in ((delta.name, 'delta.bin'), (s.name, 'apply.sh')):
                r = subprocess.run([HDC, '-t', TARGET, 'file', 'send', local, f'{WORK}/{remote}'], capture_output=True, text=True, timeout=600)
                if 'finish' not in r.stdout:
                    raise SystemExit('send failed: ' + r.stdout + r.stderr)
        if sh(f'sha256sum {WORK}/delta.bin').split()[:1] != [digest_bytes(new, runs)]:
            raise SystemExit('delta arrived damaged: nothing written')
        if freeze:
            print(f'freezing {freeze}:', sh(f'p=$(pidof {freeze}); kill -STOP $p && grep State /proc/$p/status').replace('\t', ' '))
        out = sh(f'sh {WORK}/apply.sh')
        if 'written' not in out:
            raise SystemExit('apply failed: ' + out)
    have = phone_digest(device, first, blocks)
    sh(f'rm -rf {WORK}')
    if have != want_new:
        raise SystemExit(f'VERIFY FAILED: phone has {have[:16]}, wanted {want_new[:16]}')
    print(f'{name} on the phone now hashes to NEW {want_new[:16]}; reboot now')

def digest_bytes(new, runs):
    h = hashlib.sha256()
    with open(new, 'rb') as f:
        for start, count in runs:
            f.seek(start * BS); h.update(f.read(count * BS))
    return h.hexdigest()

def main():
    args = sys.argv[1:]
    freeze = span = None
    try:
        if '--freeze' in args:
            i = args.index('--freeze'); freeze = args[i + 1]; del args[i:i + 2]
        if '--range' in args:
            i = args.index('--range'); span = (int(args[i + 1]), int(args[i + 2])); del args[i:i + 3]
    except (IndexError, ValueError):
        raise SystemExit(__doc__)
    if len(args) != 3 or args[0].startswith('-'):
        raise SystemExit(__doc__)
    if not TARGET:
        raise SystemExit('HDC_TARGET is not set: the phone, as `hdc list targets` shows it')
    device, old, new = args
    offset, size = span if span else (0, device_size(device))
    sync(device, offset, size, old, new, freeze=freeze)

if __name__ == '__main__':
    main()
