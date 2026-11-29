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
"""
import gzip, hashlib, os, re, subprocess, sys
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
SERIAL = os.environ.get('SERIAL') or sys.exit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
SKIP = {'super', 'userdata', 'boot_a', 'boot_b', 'vendor_boot_a', 'vendor_boot_b', 'dtbo_a', 'dtbo_b',
        'modemdump', 'logdump', 'rawdump', 'core_nhlos_a', 'core_nhlos_b', 'modem_b', 'dsp_b',
        'vm-system_a', 'vm-system_b', 'splash_a', 'splash_b', 'splash_odm'}
if len(sys.argv) != 2:
    raise SystemExit(__doc__)
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)

def sh(cmd, timeout=600):
    p = subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout)
    return p.stdout

names = []
for line in sh('ls -la /dev/block/by-name/').splitlines():
    m = re.search(r'(\S+) -> /dev/block/(\S+)$', line.strip())
    if m and m[1] not in SKIP:
        names.append((m[1], m[2]))
names.sort()
sums = out / 'SHA256SUMS.raw'
done = {l.split()[1] for l in sums.read_text().splitlines()} if sums.exists() else set()
sh('mkdir -p /data/local/tmp/bk')
bad = 0
for name, dev in names:
    img = name + '.img'
    if img in done:
        continue
    want = sh(f'sha256sum /dev/block/{dev}').split()[:1]
    if not want or len(want[0]) != 64:
        print('FAILED to hash', name); bad += 1; continue
    sh(f'dd if=/dev/block/{dev} bs=1048576 2>/dev/null | gzip -1 > /data/local/tmp/bk/{img}.gz')
    subprocess.run([HDC, '-t', SERIAL, 'file', 'recv', f'/data/local/tmp/bk/{img}.gz', str(out / (img + '.gz'))],
                   capture_output=True, text=True, timeout=600)
    h = hashlib.sha256(); n = 0
    try:
        with gzip.open(out / (img + '.gz'), 'rb') as f:
            for data in iter(lambda: f.read(4 << 20), b''):
                h.update(data); n += len(data)
    except Exception as e:
        print('FAILED to read back', name, e); bad += 1; continue
    sh(f'rm -f /data/local/tmp/bk/{img}.gz')
    if h.hexdigest() != want[0]:
        print('MISMATCH', name, h.hexdigest(), want[0]); bad += 1
        (out / (img + '.gz')).unlink()
        continue
    with sums.open('a') as f:
        f.write(f'{want[0]}  {img}  {n}  {dev}\n')
    print(f'ok {name:20s} {dev:6s} {n/2**20:8.1f} MiB', flush=True)
print('partitions saved:', len(sums.read_text().splitlines()), 'failures:', bad)
