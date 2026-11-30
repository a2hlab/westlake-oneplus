"""Update one of the N30's OpenHarmony partitions from the running phone, without fastboot.

The OH partitions are byte ranges of `super`, which the hdc root shell can write as
/dev/block/oh-super.  Given the image that is on the phone now (OLD) and the image wanted
(NEW), this sends only the 4 KiB blocks that differ and writes them in place:

  1. the partition on the phone must hash to OLD (otherwise nothing is written)
  2. changed blocks go to /data/local/tmp/sync and are written with dd
  3. caches are dropped and the whole partition is read back: it must hash to NEW

The partition stays mounted read-only while this runs, and the kernel keeps serving cached
old blocks through its loop device: REBOOT RIGHT AFTER (tools/reboot_oh.py).

This file is the N30's part: which partitions there are and where each lies.  The compare,
the write and the check are common/tools/sync_image.py, shared with the other models.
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
import importlib.util, os, sys
from pathlib import Path

SERIAL = os.environ.get('SERIAL', '')
# the loop device the first-stage init maps each partition on (platform/larry-init.c)
LOOPS = {'ohroot_a': 4, 'ohvendor_a': 5}
SUPER = '/dev/block/oh-super'

def shared():
    """common/tools/sync_image.py as a module, talking to the phone SERIAL names."""
    path = Path(__file__).resolve().parents[3] / 'common' / 'tools' / 'sync_image.py'
    if not path.is_file():
        raise SystemExit(f'{path} is missing: this script needs the whole repository, not a copy of ports/larry/tools')
    spec = importlib.util.spec_from_file_location('common_sync_image', path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    mod.TARGET = SERIAL
    return mod

def extent(sh, name):
    """Byte offset and size of the partition inside super, as the running system has it mapped.

    On the phone the port was made on: ohroot_a 5292163072 + 2684354560, ohvendor_a
    7976517632 + 209715200 (common/tools/lp_extents.py prints the same from a copy of super)."""
    loop = '/sys/block/loop%d/loop/' % LOOPS[name]
    got = sh(f'cat {loop}backing_file {loop}offset {loop}sizelimit').split()
    if len(got) != 3 or got[0] != SUPER or not got[1].isdigit() or not got[2].isdigit():
        raise SystemExit(f'cannot read where {name} is mapped (loop{LOOPS[name]}): {got}')
    return int(got[1]), int(got[2])

def main():
    freeze = None
    if len(sys.argv) == 6 and sys.argv[4] == '--freeze':
        freeze = sys.argv[5]
        del sys.argv[4:]
    if len(sys.argv) != 4 or sys.argv[1] not in LOOPS:
        raise SystemExit(__doc__)
    if not SERIAL:
        raise SystemExit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
    name, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
    common = shared()
    offset, size = extent(common.sh, name)
    common.sync(SUPER, offset, size, old, new, freeze=freeze, name=name)

if __name__ == '__main__':
    main()
