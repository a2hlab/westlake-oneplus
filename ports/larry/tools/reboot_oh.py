"""Reboot the N30 back into OpenHarmony without anyone touching the phone.

  OH (hdc root shell) --reboot bootloader--> fastboot --set_active a, reboot--> OH

Going through the bootloader matters: slot A is never marked "successful", so
every plain boot costs one of its 7 retries and at 0 the bootloader falls back
to slot B (LineageOS).  `set_active a` puts the counter back to 7.

usage: SERIAL=<serial> reboot_oh.py [--from-fastboot] [--stay] [--guard [--hold]]
       environment: SERIAL (required; hdc target and fastboot serial are the same string on
       this phone), HDC and FASTBOOT (paths of the tools, default "hdc" and "fastboot")
  --from-fastboot  the phone is already in the bootloader
  --stay           stop in the bootloader after set_active (do not boot OH)
  --guard          arm the phone's larry-guard first (vendor/bin/larry-guard.sh): if this
                   boot does not give a shell, the phone returns to the bootloader by itself
                   after 3 minutes, and at once on a second boot (a reboot loop).  Disarmed
                   here as soon as the shell answers.
  --hold           with --guard: do not disarm.  For images that may come up and then die
                   (a crash-looping critical service reboots the phone): check the phone,
                   then disarm within 3 minutes of its boot with
                   hdc shell 'rm -f /data/larry-guard-armed /data/larry-guard-booted; sync'
"""
import os, re, subprocess, sys, time
from datetime import datetime

HDC = os.environ.get('HDC', 'hdc')
FB = os.environ.get('FASTBOOT', 'fastboot')
SERIAL = os.environ.get('SERIAL', '')

def say(msg):
    print(datetime.now().strftime('%H:%M:%S'), msg, flush=True)

def fb(*args, timeout=20):
    p = subprocess.run([FB, '-s', SERIAL, *args], capture_output=True, text=True, timeout=timeout)
    out = p.stdout + p.stderr
    if p.returncode or 'FAILED' in out:
        raise RuntimeError(out.strip())
    return out

def var(key):
    m = re.search(r'^' + re.escape(key) + r':\s*(\S+)\s*$', fb('getvar', key), re.M)
    if not m:
        raise RuntimeError('no fastboot variable ' + key)
    return m[1]

def in_fastboot():
    try:
        out = subprocess.check_output([FB, 'devices'], text=True, timeout=5)
    except Exception:
        return False
    return any(l.split()[:1] == [SERIAL] for l in out.splitlines())

def hdc_connected():
    try:
        out = subprocess.run([HDC, 'list', 'targets', '-v'], capture_output=True, text=True, timeout=8).stdout
    except subprocess.TimeoutExpired:
        return False
    return any(l.split()[:1] == [SERIAL] and 'Connected' in l.split() for l in out.splitlines())

def shell_uptime():
    """Seconds since boot, read through a real hdc shell; None while the shell is not usable.

    `hdc list targets` keeps a stale "Connected" row for a few seconds after the phone
    has gone away, so only a command that actually ran on the phone counts."""
    try:
        out = subprocess.run([HDC, '-t', SERIAL, 'shell', 'cat /proc/uptime'],
                             capture_output=True, text=True, timeout=8).stdout
    except subprocess.TimeoutExpired:
        return None
    m = re.match(r'\s*(\d+\.\d+)\s+\d+\.\d+\s*$', out)
    return float(m[1]) if m else None

def booted_fresh():
    # hdcd answers twice during a boot: early (uptime under 15 s), then USB is set up again
    # and the connection drops for some seconds.  Only the second one is usable.
    up = shell_uptime()
    return up is not None and 22 < up < 400

GUARD = '/data/larry-guard-armed'
SEEN = '/data/larry-guard-booted'

def shell(cmd):
    return subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=20).stdout

def wait(test, seconds, what):
    start = time.monotonic()
    while time.monotonic() - start < seconds:
        if test():
            return time.monotonic() - start
        time.sleep(.5)
    raise TimeoutError('timed out waiting for ' + what)

def main():
    args = set(sys.argv[1:])
    if args - {'--from-fastboot', '--stay', '--guard', '--hold'}:
        raise SystemExit(__doc__)
    if not SERIAL:
        raise SystemExit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
    if '--from-fastboot' not in args:
        if not hdc_connected():
            raise SystemExit('no connected hdc target ' + SERIAL)
        if '--guard' in args:
            if 'armed' not in shell(f'rm -f {SEEN}; touch {GUARD} && sync && ls {GUARD} && echo armed'):
                raise SystemExit('could not arm the guard')
            say('guard armed')
        # a deliberate reboot is not a crash: drop the bridge's crash-loop note first
        # (vendor/bin/larry-mounts.sh), or the next boot would skip the driver bridge
        subprocess.run([HDC, '-t', SERIAL, 'shell', 'rm -f /data/larry-bridge-trying; sync; reboot bootloader'],
                       capture_output=True, text=True, timeout=20)
        say('asked OH to reboot to the bootloader')
    say('fastboot after %.0f s' % wait(in_fastboot, 90, 'fastboot'))
    if var('is-userspace') != 'no' or var('product') != 'holi':
        raise RuntimeError('not the N30 bootloader')
    before = var('slot-retry-count:a')
    fb('set_active', 'a')
    say('slot a: retries %s -> %s, unbootable %s, successful %s, current-slot %s' % (
        before, var('slot-retry-count:a'), var('slot-unbootable:a'), var('slot-successful:a'), var('current-slot')))
    if var('current-slot') != 'a' or var('slot-unbootable:a') != 'no':
        raise RuntimeError('slot a is not bootable')
    if '--stay' in args:
        say('left in the bootloader'); return
    fb('reboot')
    start = time.monotonic()
    say('rebooting into OH')
    try:
        wait(lambda: booted_fresh() or (time.monotonic() - start > 60 and in_fastboot()), 300,
             'an hdc shell on the freshly booted phone')
    except TimeoutError:
        say('no hdc shell after 300 s; fastboot visible: %s' % in_fastboot()); raise
    if in_fastboot():
        raise RuntimeError('the phone came back in the bootloader (guard, or the slot ran out of tries)')
    if '--guard' in args and '--hold' in args:
        say('guard LEFT ARMED (--hold): disarm it before the phone has been up for 3 minutes')
    elif '--guard' in args:
        left = shell(f'rm -f {GUARD} {SEEN}; sync; ls {GUARD} 2>&1')
        say('guard disarmed' if 'No such' in left else 'GUARD NOT DISARMED: ' + left.strip())
    say('hdc shell answering %.0f s after the reboot command (phone uptime %.0f s)' % (
        time.monotonic() - start, shell_uptime() or -1))

if __name__ == '__main__':
    main()
