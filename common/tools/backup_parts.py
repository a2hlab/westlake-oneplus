"""Back up a phone's device-unique and firmware partitions through the hdc root shell.

Modem EFS, persist, the vendor's NV copies and the other small partitions are unique to a
handset and cannot be downloaded again, so they are saved before any driver or firmware
work touches the modem.

Each partition: sha256 of the raw device on the phone, gzip to /data, pull, check the
gunzipped bytes against that sha256, delete the phone copy.

usage: HDC_TARGET=<target> backup_parts.py OUTDIR [--skip NAME,NAME...] [--only NAME,NAME...]
                                          [--max-mib N] [--list]
       environment: HDC_TARGET, or SERIAL if that is not set (the hdc target, required);
       HDC (path of hdc, default "hdc")
       --skip     partitions to leave out: what is large and can be made again (the system
                  images, boot images, logs) and, always, the user's data
       --only     save just these
       --max-mib  leave out partitions larger than N MiB (default 512; 0: no limit).  This is
                  what keeps a data partition under a name this tool has never heard of from
                  being copied: lower it or use --skip rather than raise it blindly
       --list     write nothing: print each partition with its size and whether it would be
                  saved (OUTDIR is not created)
OUTDIR will hold the only copies of this handset's radio calibration and identity: keep it
private and outside any repository.

A model's own script passes the list for that phone (ports/larry/tools/backup_parts.py).
Where it has run: a full backup on the N30; on the OnePlus 6 the listing and one partition.
"""
import gzip, hashlib, os, re, subprocess, sys
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
TARGET = os.environ.get('HDC_TARGET') or os.environ.get('SERIAL') or ''

def sh(cmd, timeout=600):
    p = subprocess.run([HDC, '-t', TARGET, 'shell', cmd], capture_output=True, text=True, timeout=timeout)
    return p.stdout

def partitions():
    """(name, device) of every partition the phone lists by name, sorted."""
    names = []
    for line in sh('ls -la /dev/block/by-name/').splitlines():
        m = re.search(r'(\S+) -> /dev/block/(\S+)$', line.strip())
        if m:
            names.append((m[1], m[2]))
    return sorted(names)

def sizes():
    """Bytes of every block device, by device name (the kernel's table, 1 KiB units)."""
    out = {}
    for line in sh('cat /proc/partitions').splitlines():
        f = line.split()
        if len(f) == 4 and f[2].isdigit():
            out[f[3]] = int(f[2]) * 1024
    return out

def plan(skip=(), only=None, max_mib=512):
    """[(name, device, bytes or None, reason it is left out or '')] for every partition."""
    size = sizes() if max_mib else {}
    if max_mib and not size:
        raise SystemExit('cannot read /proc/partitions on the phone: no sizes, so nothing is saved')
    rows = []
    for name, dev in partitions():
        why = ''
        if only is not None and name not in only:
            why = 'not in --only'
        elif name in skip:
            why = 'in the skip list'
        elif max_mib and dev not in size:
            why = 'size unknown'
        elif max_mib and size[dev] > max_mib * 2**20:
            why = 'larger than %d MiB' % max_mib
        rows.append((name, dev, size.get(dev), why))
    return rows

def backup(out, skip=(), only=None, max_mib=512):
    """Save every partition plan() does not leave out into OUT; returns the number of failures."""
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    names = [(name, dev) for name, dev, _, why in plan(skip, only, max_mib) if not why]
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
        subprocess.run([HDC, '-t', TARGET, 'file', 'recv', f'/data/local/tmp/bk/{img}.gz', str(out / (img + '.gz'))],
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
    print('partitions saved:', len(sums.read_text().splitlines()) if sums.exists() else 0, 'failures:', bad)
    return bad

def main():
    args = sys.argv[1:]
    opt = {'--skip': '', '--only': None, '--max-mib': '512'}
    listing = '--list' in args
    if listing:
        args.remove('--list')
    try:
        for key in opt:
            if key in args:
                i = args.index(key); opt[key] = args[i + 1]; del args[i:i + 2]
        max_mib = int(opt['--max-mib'])
    except (IndexError, ValueError):
        raise SystemExit(__doc__)
    if len(args) != 1 or args[0].startswith('-'):
        raise SystemExit(__doc__)
    if not TARGET:
        raise SystemExit('HDC_TARGET is not set: the phone, as `hdc list targets` shows it')
    skip = {'userdata'} | set(filter(None, opt['--skip'].split(',')))
    only = None if opt['--only'] is None else set(filter(None, opt['--only'].split(',')))
    if listing:
        rows = plan(skip, only, max_mib)
        for name, dev, size, why in rows:
            mib = '%10.1f MiB' % (size / 2**20) if size is not None else '%14s' % '?'
            print(f'{name:24s} {dev:8s} {mib}  {"left out: " + why if why else "saved"}')
        print('partitions:', len(rows), 'would be saved:', sum(1 for r in rows if not r[3]))
        return
    sys.exit(1 if backup(args[0], skip, only, max_mib) else 0)

if __name__ == '__main__':
    main()
