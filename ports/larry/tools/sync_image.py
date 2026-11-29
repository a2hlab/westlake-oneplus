"""Update one of the N30's OpenHarmony partitions from the running phone, without fastboot.

The OH partitions are byte ranges of `super`, which the hdc root shell can write as
/dev/block/oh-super.  Given the image that is on the phone now (OLD) and the image wanted
(NEW), this sends only the 4 KiB blocks that differ and writes them in place:

  1. the partition on the phone must hash to OLD (otherwise nothing is written)
  2. changed blocks go to /data/local/tmp/sync and are written with dd
  3. caches are dropped and the whole partition is read back: it must hash to NEW

The partition stays mounted read-only while this runs, and the kernel keeps serving cached
old blocks through its loop device: REBOOT RIGHT AFTER (tools/reboot_oh.py).

Where the partition lies inside super is read from the phone: the first-stage init
(platform/larry-init.c) maps ohroot_a on loop4 and ohvendor_a on loop5 from the partition
table in super, and the kernel reports each mapping's offset and size.

usage: SERIAL=<serial> sync_image.py PARTITION OLD.img NEW.img [--freeze PROCESS]
       environment: SERIAL (required), HDC (path of hdc, default "hdc")
       PARTITION: ohroot_a | ohvendor_a
       --freeze PROCESS: stop (SIGSTOP) that process just before the write.  For a write
       that replaces libraries a critical service has mapped: after the write it would
       fault in changed pages, crash, restart with a half-updated system, and five
       crashes of a critical service make init reboot the phone.  Frozen, it does nothing
       until the reboot that has to follow anyway.
"""
import hashlib, os, subprocess, sys, tempfile
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
SERIAL = os.environ.get('SERIAL', '')
BS = 4096
# the loop device the first-stage init maps each partition on (platform/larry-init.c)
LOOPS = {'ohroot_a': 4, 'ohvendor_a': 5}
SUPER = '/dev/block/oh-super'
WORK = '/data/local/tmp/sync'

def sh(cmd, timeout=600):
    p = subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout)
    return p.stdout.strip()

def extent(name):
    """Byte offset and size of the partition inside super, as the running system has it mapped.

    On the phone the port was made on: ohroot_a 5292163072 + 2684354560, ohvendor_a
    7976517632 + 209715200 (tools/lp_extents.py prints the same from a copy of super)."""
    loop = '/sys/block/loop%d/loop/' % LOOPS[name]
    got = sh(f'cat {loop}backing_file {loop}offset {loop}sizelimit').split()
    if len(got) != 3 or got[0] != SUPER or not got[1].isdigit() or not got[2].isdigit():
        raise SystemExit(f'cannot read where {name} is mapped (loop{LOOPS[name]}): {got}')
    offset, size = int(got[1]), int(got[2])
    if offset % BS or size % BS or size == 0:
        raise SystemExit(f'{name}: offset {offset}, size {size} are not whole {BS}-byte blocks')
    return offset, size

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for data in iter(lambda: f.read(4 << 20), b''):
            h.update(data)
    return h.hexdigest()

def phone_digest(first, blocks):
    out = sh(f'dd if={SUPER} bs={BS} skip={first} count={blocks} 2>/dev/null | sha256sum')
    return out.split()[0] if out else ''

def main():
    freeze = None
    if len(sys.argv) == 6 and sys.argv[4] == '--freeze':
        freeze = sys.argv[5]
        del sys.argv[4:]
    if len(sys.argv) != 4 or sys.argv[1] not in LOOPS:
        raise SystemExit(__doc__)
    if not SERIAL:
        raise SystemExit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
    name, old, new = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    offset, size = extent(name)
    if old.stat().st_size != size or new.stat().st_size != size:
        raise SystemExit(f'image size is not the partition size ({size} bytes on the phone)')
    first, blocks = offset // BS, size // BS
    want_old, want_new = digest(old), digest(new)
    have = phone_digest(first, blocks)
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
            script.append(f'dd if=delta.bin of={SUPER} bs={BS} skip={pos} seek={first + start} count={count} conv=notrunc 2>/dev/null')
            pos += count
        script += ['set +e', 'sync', f'blockdev --flushbufs {SUPER}', 'echo 3 > /proc/sys/vm/drop_caches', 'echo written']
        with tempfile.NamedTemporaryFile('w', suffix='.sh') as s:
            s.write('\n'.join(script) + '\n'); s.flush()
            sh(f'rm -rf {WORK}; mkdir -p {WORK}')
            for local, remote in ((delta.name, 'delta.bin'), (s.name, 'apply.sh')):
                r = subprocess.run([HDC, '-t', SERIAL, 'file', 'send', local, f'{WORK}/{remote}'], capture_output=True, text=True, timeout=600)
                if 'finish' not in r.stdout:
                    raise SystemExit('send failed: ' + r.stdout + r.stderr)
        if sh(f'sha256sum {WORK}/delta.bin').split()[:1] != [digest_bytes(new, runs)]:
            raise SystemExit('delta arrived damaged: nothing written')
        if freeze:
            print(f'freezing {freeze}:', sh(f'p=$(pidof {freeze}); kill -STOP $p && grep State /proc/$p/status').replace('\t', ' '))
        out = sh(f'sh {WORK}/apply.sh')
        if 'written' not in out:
            raise SystemExit('apply failed: ' + out)
    have = phone_digest(first, blocks)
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

if __name__ == '__main__':
    main()
