#!/usr/bin/env python3
"""The two fastboot sessions that take a Nord N30 from "OpenHarmony beside Android" to
OpenHarmony only (docs/FLASHING.md, section 10).

  oh_only.py session1 --erase-android-data
        boot_b <- the OpenHarmony boot image; ohcompat_a created and flashed; userdata
        erased; boot_a <- the OpenHarmony boot image; back into OpenHarmony
  oh_only.py session2
        system_a, system_ext_a and product_a deleted; back into OpenHarmony
  oh_only.py status
        (phone in the bootloader) print the slot variables

SESSION 1 ERASES ANDROID'S DATA PARTITION.  Nothing here saves it first.

Both sessions start from a running OpenHarmony (hdc), arm the phone's boot guard, and go
OpenHarmony -> bootloader -> boot_a := the saved LineageOS boot image (its recovery
carries fastbootd, the only tool here that edits the table of `super`) -> fastbootd ->
bootloader -> boot_a := OpenHarmony -> OpenHarmony.  Android itself is never started, and
nobody has to touch the phone.  The guard stays armed when a session ends: look at the
phone and remove /data/larry-guard-armed within three minutes (section 7).

Between the sessions: the vendor image that mounts ohcompat_a and userdata, and
tools/move_data.sh.  Session 2 refuses to run while ohcompat_a does not exist.

environment:
  SERIAL    the phone's serial number (required; hdc and fastboot show the same string)
  BACKUP    the directory with boot_a.img, the saved LineageOS boot image
  OH_BOOT   the OpenHarmony boot image, boot-oh7-larry.img
  COMPAT    the compat image (session 1 only), made by compat/build_compat.sh
  HDC, FASTBOOT   the two tools (default: from PATH)
  LOG_DIR   where the log of the session is written (default: the current directory)
"""
import hashlib, os, re, subprocess, sys, time
from datetime import datetime
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
FB = os.environ.get('FASTBOOT', 'fastboot')
SERIAL = os.environ.get('SERIAL', '')
SUPER = 12884901888
OH_PARTS = {'ohroot_a': 2684354560, 'ohvendor_a': 209715200, 'ohdata_a': 1610612736}
ANDROID_ONLY = ('system_a', 'system_ext_a', 'product_a')
GUARD, SEEN = '/data/larry-guard-armed', '/data/larry-guard-booted'
LOG = None

def say(msg):
    line = datetime.now().strftime('%H:%M:%S ') + msg
    print(line, flush=True)
    if LOG:
        with LOG.open('a') as f:
            f.write(line + '\n')

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while True:
            b = f.read(1 << 22)
            if not b:
                break
            h.update(b)
    return h.hexdigest()

def image(key):
    """A file named by the environment; its hash goes into the log."""
    value = os.environ.get(key, '')
    path = Path(value) / 'boot_a.img' if key == 'BACKUP' else Path(value)
    if not value or not path.is_file():
        raise SystemExit('%s is not set, or there is no file %s' % (key, path))
    say('%s: %s, %d bytes, sha256 %s' % (key, path.name, path.stat().st_size, digest(path)))
    return path

def fb(*args, timeout=30, must=True):
    p = subprocess.run([FB, '-s', SERIAL, *[str(a) for a in args]], capture_output=True, text=True, timeout=timeout)
    out = (p.stdout + p.stderr).strip()
    if LOG:
        with LOG.open('a') as f:
            f.write('    $ fastboot ' + ' '.join(str(a) for a in args) + '\n' +
                    ''.join('    | ' + l + '\n' for l in out.splitlines()))
    if must and (p.returncode or 'FAILED' in out):
        raise RuntimeError('fastboot %s: %s' % (' '.join(str(a) for a in args), out))
    return out

def var(key, missing_ok=False, timeout=30):
    out = fb('getvar', key, must=False, timeout=timeout)
    m = re.search(r'^' + re.escape(key) + r':\s*(.*?)\s*$', out, re.M)
    if 'FAILED' in out or not m:
        if missing_ok:
            return None
        raise RuntimeError('no fastboot variable %s: %s' % (key, out))
    return m[1]

def in_fastboot():
    try:
        out = subprocess.check_output([FB, 'devices'], text=True, timeout=5)
    except Exception:
        return False
    return any(l.split()[:1] == [SERIAL] for l in out.splitlines())

def wait_mode(userspace, seconds):
    """Wait for the phone in fastboot with is-userspace == userspace ('yes' or 'no')."""
    start = time.monotonic()
    while time.monotonic() - start < seconds:
        if in_fastboot():
            try:
                if var('is-userspace', timeout=10) == userspace:
                    return time.monotonic() - start
            except Exception:
                pass
        time.sleep(1)
    raise TimeoutError('no fastboot connection with is-userspace=' + userspace)

def shell(cmd, timeout=30):
    try:
        return subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return ''

def uptime():
    m = re.match(r'\s*(\d+\.\d+)\s+\d+\.\d+\s*$', shell('cat /proc/uptime', timeout=8))
    return float(m[1]) if m else None

def slots(tag):
    keys = ['current-slot', 'slot-successful:a', 'slot-unbootable:a', 'slot-retry-count:a',
            'slot-successful:b', 'slot-unbootable:b', 'slot-retry-count:b']
    values = {k: var(k) for k in keys}
    say(tag + ': ' + ', '.join('%s=%s' % kv for kv in values.items()))
    return values

def leave_oh():
    up = uptime()
    if up is None:
        raise SystemExit('no hdc shell on ' + SERIAL)
    if 'armed' not in shell(f'rm -f {SEEN}; touch {GUARD} && sync && ls {GUARD} && echo armed'):
        raise SystemExit('could not arm the guard')
    say('OpenHarmony up for %.0f s; guard armed; rebooting to the bootloader' % up)
    shell('rm -f /data/larry-bridge-trying; sync; reboot bootloader')
    say('bootloader after %.0f s' % wait_mode('no', 120))
    if var('product') != 'holi' or var('unlocked') != 'yes':
        raise RuntimeError('not the unlocked N30 bootloader')

def to_fastbootd(stock):
    fb('flash', 'boot_a', stock, timeout=240)
    say('boot_a <- the saved LineageOS boot image (for its fastbootd)')
    fb('reboot', 'fastboot', timeout=90, must=False)
    say('fastbootd after %.0f s' % wait_mode('yes', 150))
    if var('current-slot') != 'a' or var('snapshot-update-status') != 'none':
        raise RuntimeError('unexpected slot or snapshot state in fastbootd')
    if int(var('partition-size:super'), 0) != SUPER:
        raise RuntimeError('unexpected size of super')
    for name, size in OH_PARTS.items():
        if var('is-logical:' + name) != 'yes' or int(var('partition-size:' + name), 0) != size:
            raise RuntimeError('unexpected ' + name)

def back_to_oh(boot):
    fb('reboot', 'bootloader', timeout=90, must=False)
    say('bootloader after %.0f s' % wait_mode('no', 120))
    fb('flash', 'boot_a', boot, timeout=240)
    say('boot_a <- the OpenHarmony boot image')
    fb('set_active', 'a')
    slots('slots')
    fb('reboot', must=False)
    start = time.monotonic()
    say('rebooting into OpenHarmony')
    while time.monotonic() - start < 300:
        up = uptime()
        if up is not None and 22 < up < 400:
            say('hdc shell answers %.0f s after the reboot command (phone up for %.0f s)' % (time.monotonic() - start, up))
            say('THE GUARD IS ARMED: watch the system for a minute or two, then remove ' + GUARD +
                ' before the phone has been up for three minutes')
            return True
        if time.monotonic() - start > 45 and in_fastboot():
            say('THE PHONE CAME BACK IN FASTBOOT (first stage or guard); nothing more is done here')
            return False
        time.sleep(1)
    say('no hdc shell and no fastboot after 300 s')
    return False

def session1():
    stock, boot, compat = image('BACKUP'), image('OH_BOOT'), image('COMPAT')
    leave_oh()
    before = slots('slots')
    fb('flash', 'boot_b', boot, timeout=240)
    say('boot_b <- the OpenHarmony boot image')
    to_fastbootd(stock)
    size = compat.stat().st_size
    if var('is-logical:ohcompat_a', missing_ok=True) is None:
        fb('create-logical-partition', 'ohcompat_a', size)
        say('created ohcompat_a, %d bytes' % size)
    if var('is-logical:ohcompat_a') != 'yes' or int(var('partition-size:ohcompat_a'), 0) != size:
        raise RuntimeError('ohcompat_a is not what was asked for')
    fb('-S', '32M', 'flash', 'ohcompat_a', compat, timeout=1200)
    say('ohcompat_a flashed')
    fb('erase', 'userdata', timeout=1800)
    say('userdata erased')
    ok = back_to_oh(boot)
    say('session 1 %s (slot B before: successful=%s unbootable=%s)' % (
        'done' if ok else 'NOT FINISHED', before['slot-successful:b'], before['slot-unbootable:b']))
    return ok

def session2():
    stock, boot = image('BACKUP'), image('OH_BOOT')
    leave_oh()
    slots('slots')
    to_fastbootd(stock)
    if var('is-logical:ohcompat_a') != 'yes':
        raise RuntimeError('no ohcompat_a: the Android system partition is still needed')
    for name in ANDROID_ONLY:
        if var('is-logical:' + name, missing_ok=True) is None:
            say(name + ' is not there any more')
            continue
        fb('delete-logical-partition', name)
        say('deleted ' + name)
    ok = back_to_oh(boot)
    say('session 2 ' + ('done' if ok else 'NOT FINISHED'))
    return ok

if __name__ == '__main__':
    args = sys.argv[1:]
    what = args[0] if args else ''
    if what not in ('session1', 'session2', 'status') or args[1:] not in ([], ['--erase-android-data']):
        raise SystemExit(__doc__)
    if what == 'session1' and args[1:] != ['--erase-android-data']:
        raise SystemExit("session1 erases Android's data partition: say so with --erase-android-data")
    if not SERIAL:
        raise SystemExit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
    logdir = Path(os.environ.get('LOG_DIR', '.'))
    logdir.mkdir(parents=True, exist_ok=True)
    LOG = logdir / (what + datetime.now().strftime('-%Y%m%d-%H%M%S.log'))
    if what == 'status':
        slots('slots')
    else:
        sys.exit(0 if {'session1': session1, 'session2': session2}[what]() else 1)
