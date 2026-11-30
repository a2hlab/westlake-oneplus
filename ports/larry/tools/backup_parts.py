"""Back up the N30's device-unique and firmware partitions through the hdc root shell.

The LineageOS capture (ports/larry/capture-recovery.py) covers boot/vendor_boot/dtbo/
vbmeta/super only.  Modem EFS, persist, the OPLUS NV copies and the other small
partitions are unique to this handset and cannot be re-downloaded, so they are saved
before any driver work touches the modem.

Each partition: sha256 of the raw device on the phone, gzip to /data, pull, check the
gunzipped bytes against that sha256, delete the phone copy.
usage: SERIAL=<serial> backup_parts.py OUTDIR        (HDC: path of hdc, default "hdc")
OUTDIR will hold the only copies of this handset's radio calibration and identity: keep it
private and outside any repository.

This file is the N30's part: which of its partitions are left out.  The saving and checking
are common/tools/backup_parts.py, shared with the other models.
"""
import importlib.util, os, sys
from pathlib import Path

SERIAL = os.environ.get('SERIAL') or sys.exit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
# Left out: what the capture already covers, what is large and can be made again, logs.
SKIP = {'super', 'userdata', 'boot_a', 'boot_b', 'vendor_boot_a', 'vendor_boot_b', 'dtbo_a', 'dtbo_b',
        'modemdump', 'logdump', 'rawdump', 'core_nhlos_a', 'core_nhlos_b', 'modem_b', 'dsp_b',
        'vm-system_a', 'vm-system_b', 'splash_a', 'splash_b', 'splash_odm'}
if len(sys.argv) != 2:
    raise SystemExit(__doc__)

path = Path(__file__).resolve().parents[3] / 'common' / 'tools' / 'backup_parts.py'
if not path.is_file():
    raise SystemExit(f'{path} is missing: this script needs the whole repository, not a copy of ports/larry/tools')
spec = importlib.util.spec_from_file_location('common_backup_parts', path)
common = importlib.util.module_from_spec(spec)
spec.loader.exec_module(common)
common.TARGET = SERIAL
# every other partition, whatever its size: the list above is this phone's, checked against its partition table
common.backup(sys.argv[1], skip=SKIP, max_mib=0)
