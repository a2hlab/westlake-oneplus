"""Flash the developer-mode block to the N30's OH root volume, then boot OH.

Sequence (the one already proven on this phone):
  bootloader: stock LineageOS boot_a (it carries fastbootd)  -> reboot fastboot
  fastbootd : flash the one-block sparse image to ohroot_a   -> reboot bootloader
  bootloader: OH boot image back to boot_a, set_active a     -> reboot

  SERIAL=<serial> apply.py [--check] STOCK_BOOT.img OH_BOOT.img DELTA.sparse [LOG_DIR]

STOCK_BOOT.img  the phone's own Android boot_a image (capture-recovery.py saved it)
OH_BOOT.img     the OpenHarmony boot image that is on boot_a now (it goes back there)
DELTA.sparse    devmode-on.sparse from make_delta.py: only for a phone whose ohroot_a
                holds exactly the base image make_delta.py was given
--check verifies the device only; nothing is written.  The phone must be in the
bootloader's fastboot mode.  FASTBOOT: path of fastboot (default "fastboot").
The same three steps flash any image to ohroot_a/ohvendor_a when OpenHarmony does not
boot: this boot image has no fastbootd of its own, the Android one has.
"""
import hashlib, os, re, subprocess, sys, time
from datetime import datetime
from pathlib import Path

FB = os.environ.get('FASTBOOT', 'fastboot')
SERIAL = os.environ.get('SERIAL', '')
ARGS = [a for a in sys.argv[1:] if a != '--check']
CHECK_ONLY = '--check' in sys.argv[1:]
if len(ARGS) not in (3, 4) or not SERIAL:
    raise SystemExit(__doc__)
STOCK, OHBOOT, DELTA = (Path(a) for a in ARGS[:3])
OUT = Path(ARGS[3]) if len(ARGS) == 4 else Path('.')
ROOT_SIZE = 2684354560
LOG = OUT / ('flash-' + datetime.now().strftime('%Y%m%d-%H%M%S') + '.log')

def note(msg):
    print(msg, flush=True)
    with LOG.open('a') as f:
        print(datetime.now().strftime('%H:%M:%S'), msg, file=f)

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for data in iter(lambda: f.read(4 << 20), b''):
            h.update(data)
    return h.hexdigest()

def call(*args, timeout=15):
    p = subprocess.run([FB, '-s', SERIAL, *map(str, args)], capture_output=True, text=True, timeout=timeout)
    msg = p.stdout + p.stderr
    if p.returncode or 'FAILED' in msg:
        raise RuntimeError(msg.strip())
    return msg

def get(key):
    m = re.search(r'^' + re.escape(key) + r':\s*(\S+)\s*$', call('getvar', key), re.M)
    if not m:
        raise RuntimeError('Missing fastboot variable ' + key)
    return m[1]

def require(key, value):
    actual = get(key)
    if actual != value:
        raise RuntimeError(f'{key} was {actual}, expected {value}')

def wait_mode(want=None, seconds=95):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        devices = subprocess.check_output([FB, 'devices'], text=True, timeout=4)
        if any(l.split()[:1] == [SERIAL] for l in devices.splitlines()):
            try:
                mode = get('is-userspace')
            except (RuntimeError, subprocess.TimeoutExpired):
                mode = ''
            if mode in ('yes', 'no') and (want is None or want == mode):
                return mode
        time.sleep(.5)
    raise TimeoutError('No matching N30 fastboot connection')

def bootloader_checks():
    require('product', 'holi'); require('unlocked', 'yes'); require('battery-soc-ok', 'yes')
    require('slot-successful:b', 'yes'); require('slot-unbootable:b', 'no')

def userspace_checks():
    require('product', 'OP5958L1'); require('current-slot', 'a')
    require('snapshot-update-status', 'none'); require('is-logical:ohroot_a', 'yes')
    if int(get('partition-size:ohroot_a'), 0) != ROOT_SIZE:
        raise ValueError('ohroot_a size')
    if int(get('partition-size:super'), 0) != 12884901888:
        raise ValueError('super size')

def main():
    OUT.mkdir(parents=True, exist_ok=True)
    for path in (STOCK, OHBOOT, DELTA):         # the log says exactly what was flashed
        note('%s  %s' % (digest(path), path.name))
    mode = wait_mode(seconds=10)
    if mode != 'no':
        raise RuntimeError('expected the phone in bootloader fastboot')
    bootloader_checks(); require('current-slot', 'a')
    if int(get('partition-size:boot_a'), 0) != STOCK.stat().st_size:
        raise ValueError('boot_a size')
    if CHECK_ONLY:
        print('device verified; nothing written'); return
    stock_installed = False
    try:
        note(call('set_active', 'a').strip()); require('current-slot', 'a')
        note(call('flash', 'boot_a', STOCK, timeout=90).strip()); stock_installed = True
        note(call('reboot', 'fastboot', timeout=90).strip())
        wait_mode('yes'); userspace_checks()
        note(call('-S', '0', 'flash', 'ohroot_a', DELTA, timeout=50).strip())
        note(call('reboot', 'bootloader', timeout=60).strip())
        wait_mode('no'); bootloader_checks(); require('current-slot', 'a')
        note(call('flash', 'boot_a', OHBOOT, timeout=90).strip()); stock_installed = False
        note(call('set_active', 'a').strip())
        require('current-slot', 'a'); require('slot-unbootable:a', 'no')
        note('slot a retries ' + get('slot-retry-count:a'))
        note(call('reboot').strip())
    except Exception as err:
        note('FAILED: ' + str(err))
        if stock_installed:   # never leave the stock Android boot image on an OH slot
            try:
                if wait_mode(seconds=20) == 'yes':
                    note(call('reboot', 'bootloader', timeout=60).strip()); wait_mode('no')
                bootloader_checks(); require('current-slot', 'a')
                note(call('flash', 'boot_a', OHBOOT, timeout=90).strip())
                note('OH boot image restored; phone left in bootloader.')
            except Exception as e:
                note('OH boot restoration still pending: ' + str(e))
        raise

if __name__ == '__main__':
    main()
