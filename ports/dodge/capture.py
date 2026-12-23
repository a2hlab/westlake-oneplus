"""Read-only capture of one CPH2653 firmware build. All output stays on this Mac."""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

from inventory import select

HOME = Path(__file__).resolve().parent / 'private'
IDENTITY = ('CPH2653EEA', 'SM8750', 'CPH2653_16.0.10.600(EX01)', '_b')
PROPS = ('ro.product.name', 'ro.soc.model', 'ro.build.display.id', 'ro.boot.slot_suffix')
# Explicit OS and firmware allowlist. Never walk arbitrary /dev/block entries.
BOOT = 'boot init_boot vendor_boot recovery dtbo vbmeta vbmeta_system vbmeta_vendor'
FIRMWARE = ('abl aop aop_config bluetooth cpucp cpucp_dtb devcfg dsp featenabler hyp '
            'imagefv modem multiimgoem multiimgqti pvmfw qupfw shrm soccp_dcd tz '
            'uefi uefisecapp xbl xbl_config xbl_ramdump')
IMAGES = [f'{p}_{slot}' for group in (BOOT, FIRMWARE)
          for slot in ('b', 'a') for p in group.split()]
CHUNK = 1024 * 1024
PART = 128 * CHUNK
SUPER_SIZE = 13329498112
DEST = HOME / 'CPH2653-16.0.10.600-b'
MAPPED = ('my_product_b', 'system_b', 'system_ext_b', 'product_b', 'vendor_b')


def require_target(fields):
    if tuple(fields) != IDENTITY:
        raise ValueError('Phone, build or active slot changed. Stopping.')


def digest(path):
    size, h = 0, hashlib.sha256()
    with (gzip.open if path.suffix == '.gz' else open)(path, 'rb') as src:
        for data in iter(lambda: src.read(CHUNK), b''):
            size += len(data)
            h.update(data)
    return size, h.hexdigest()


def save(path, src, expected):
    with tempfile.NamedTemporaryFile(dir=path.parent, suffix=path.suffix) as tmp:
        part = Path(tmp.name)
        remaining = expected[0]
        with (gzip.open(part, 'wb', compresslevel=1) if path.suffix == '.gz'
              else part.open('wb')) as out:
            while data := src.read(CHUNK):
                remaining -= len(data)
                if remaining < 0:
                    raise ValueError('More data than expected')
                out.write(data)
        if remaining or digest(part) != expected:
            raise ValueError(f'Size or checksum mismatch for {path.name}')
        os.link(part, path)  # fail atomically if a backup already exists


class Phone:
    def __init__(self, transport):
        devices = subprocess.check_output(['adb','devices','-l'], text=True)
        self.adb = ['adb', '-t', select(devices, transport)]
        self.check()

    def shell(self, cmd, root=True, timeout=45):
        command = 'su -c ' + shlex.quote(cmd) if root else cmd
        return subprocess.check_output([*self.adb,'shell',command], text=True,
                                       timeout=timeout).strip()

    def check(self):
        props = self.shell('; '.join('getprop ' + p for p in PROPS), root=False)
        require_target(props.splitlines())
        if self.shell('id -u') != '0':
            raise PermissionError('Magisk root is unavailable')

    def copy(self, source, path):
        sizecmd = 'stat -c %s ' if source == '/sys/firmware/fdt' else 'blockdev --getsize64 '
        size = int(self.shell(sizecmd + source))
        if size <= 0 or not path.exists() and shutil.disk_usage(path.parent).free < size + 3*1024**3:
            raise ValueError('Bad image size or insufficient local storage')
        expected = size, self.shell('sha256sum ' + source, timeout=400).split()[0]
        if not re.fullmatch('[0-9a-f]{64}', expected[1]):
            raise ValueError('Missing device checksum')
        if path.exists():
            if path.is_symlink() or digest(path) != expected:
                raise ValueError(f'Existing {path.name} differs. Kept original.')
        else:
            command = 'su -c ' + shlex.quote('cat ' + source)
            with subprocess.Popen([*self.adb, 'exec-out', command], stdout=subprocess.PIPE) as proc:
                with proc.stdout as stream:
                    save(path, stream, expected)
                if proc.wait(timeout=20):
                    raise OSError('ADB read failed')
        print(f'{path.name} verified ({size:,} bytes)', flush=True)
        return expected[1] + '  ' + path.name.removesuffix('.gz') + '\n'


def require_idle(state_size, snapshots, tables):
    if state_size != '0' or snapshots or len(tables) != len(MAPPED):
        raise ValueError('Cannot confirm that update snapshots are idle')
    for table in tables:
        if not table or not all(re.fullmatch(r'\d+-\d+: linear, \d+:\d+ \d+', row)
                                for row in table.splitlines()):
            raise ValueError('Missing or non-linear device mapping')


def check_idle(phone):
    phone.check()
    tables = []
    for name in MAPPED:
        rows = phone.shell('dmctl table ' + name).splitlines()
        if rows[0] != f'Targets in the device-mapper table for {name}:':
            raise ValueError('Unexpected table for ' + name)
        tables.append('\n'.join(rows[1:]))
    require_idle(phone.shell('stat -c %s /metadata/ota/state'),
                 phone.shell('ls -A /metadata/ota/snapshots'), tables)
    return tables


def resume_offset(folder, total, part=PART):
    names = sorted(p.name for p in folder.iterdir())
    if names != [f'{i:03d}.img.gz' for i in range(len(names))] or len(names) > (total+part-1)//part:
        raise ValueError('Unexpected or missing chunks in backup')
    return min(len(names)*part, total)


def write_parts(folder, stream, start, total, part=PART):
    for offset in range(start, total, part):
        dest = folder / f'{offset//part:03d}.img.gz'
        if shutil.disk_usage(folder).free < 3*1024**3 + part:
            raise OSError('Low free space. Previous chunks are safe.')
        with tempfile.NamedTemporaryFile(dir=folder.parent) as temp:
            remaining = min(part,total-offset)
            with gzip.GzipFile(fileobj=temp, mode='wb',compresslevel=1,mtime=0) as gz:
                while remaining:
                    data = stream.read(min(remaining,CHUNK))
                    if not data:
                        raise ValueError(f'Interrupted at {dest.name}. Reconnect and resume.')
                    gz.write(data)
                    remaining -= len(data)
            temp.flush()
            os.fsync(temp.fileno())
            os.link(temp.name,dest)
        print(f'{dest.name} stored ({min(total,offset+part)*100/total:.1f}%)',flush=True)
    if stream.read(1):
        raise ValueError('Source longer than reported')


def parts_digest(folder,total=SUPER_SIZE,part=PART):
    if resume_offset(folder,total,part) != total:
        raise ValueError('Incomplete system image')
    h = hashlib.sha256()
    size = 0
    for offset in range(0,total,part):
        path = folder / f'{offset//part:03d}.img.gz'
        with gzip.open(path,'rb') as src:
            for block in iter(lambda:src.read(CHUNK), b''):
                size += len(block)
                h.update(block)
        if size != min(offset+part,total):
            raise ValueError('Wrong raw chunk length')
    return size,h.hexdigest()


def capture_super(phone):
    manifest = DEST / 'SUPER.sha256.raw'
    if manifest.exists() or not (DEST / 'SHA256SUMS.raw').is_file():
        raise ValueError('Expected a completed firmware capture without super')
    before = check_idle(phone)
    print('Snapshot checks passed. Hashing and reading super.', flush=True)
    dev = '/dev/block/by-name/super'
    if int(phone.shell('blockdev --getsize64 '+dev)) != SUPER_SIZE:
        raise ValueError('Unexpected shared partition size')
    expected = phone.shell('sha256sum '+dev,timeout=400).split()[0]
    if not re.fullmatch('[0-9a-f]{64}',expected):
        raise ValueError('Invalid source digest')
    folder = DEST / 'super-parts'
    folder.mkdir(mode=0o700,exist_ok=True)
    checkpoint = DEST / 'super-source.sha256'
    if checkpoint.exists():
        if checkpoint.read_text().strip() != expected:
            raise ValueError('System partition changed since last attempt')
    else:
        with checkpoint.open('x') as f:
            f.write(expected+'\n')
    start = resume_offset(folder,SUPER_SIZE)
    if start < SUPER_SIZE:
        # Read directly from the block device. dd has no output file on the phone.
        cmd = f'dd if={dev} bs=1048576 skip={start//CHUNK} 2>/dev/null'
        with subprocess.Popen([*phone.adb,'exec-out','su -c '+shlex.quote(cmd)],
                              stdout=subprocess.PIPE) as proc:
            with proc.stdout as stream:
                write_parts(folder,stream,start,SUPER_SIZE)
            if proc.wait(timeout=30):
                raise OSError('ADB read failed')
    print('Rechecking the uncompressed stream against the source.', flush=True)
    if parts_digest(folder) != (SUPER_SIZE,expected):
        raise ValueError('Stored OS differs from source')
    checksum = expected+'  super.img\n'
    if before != check_idle(phone):
        raise ValueError('Device mappings changed during capture')
    with manifest.open('x') as f:
        f.write(checksum)
    print('Super verified. Mappings unchanged.', flush=True)


def capture(phone):
    dest = DEST
    dest.mkdir(parents=True, mode=0o700, exist_ok=True)
    manifest = dest / 'SHA256SUMS.raw'
    if manifest.exists():
        raise FileExistsError('Completed backup already exists')
    files = [(f'/dev/block/by-name/{name}', name + '.img') for name in IMAGES]
    files.append(('/sys/firmware/fdt', 'running.dtb'))
    sums = [phone.copy(source, dest / filename) for source, filename in files]
    phone.check()
    for slot in (0, 1):
        layout = phone.shell(f'lpdump --slot={slot} /dev/block/by-name/super')
        if 'Partition table:' not in layout:
            raise ValueError('Invalid logical partition metadata')
        (dest / f'lpdump-{slot}.txt').write_text(layout + '\n')
    with manifest.open('x') as f:
        f.writelines(sums)
    print(f'Verified {len(files)} images. Shared super is separate.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--transport-id', type=int, required=True)
    parser.add_argument('--super', action='store_true', help='Capture the shared OS image separately')
    os.umask(0o077)
    args = parser.parse_args()
    (capture_super if args.super else capture)(Phone(args.transport_id))
