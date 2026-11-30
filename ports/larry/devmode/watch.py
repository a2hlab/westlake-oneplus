"""After a reboot into OH: wait for an hdc target, and save the one-way USB boot
report if that port shows up instead (only the diagnostic first-stage init of the
first boot images sends one; platform/larry-init.c as committed does not).

  SERIAL=<serial> watch.py OUT_DIR [seconds]
  environment: HDC and FASTBOOT (paths of the tools, default "hdc" and "fastboot")
macOS only: the report's serial port is looked up with ioreg."""
import glob, os, select, subprocess, sys, time, tty
from datetime import datetime
from pathlib import Path

HDC = os.environ.get('HDC', 'hdc')
FB = os.environ.get('FASTBOOT', 'fastboot')
SERIAL = os.environ.get('SERIAL', '')
if len(sys.argv) not in (2, 3) or not SERIAL:
    raise SystemExit(__doc__)
OUT = Path(sys.argv[1]); OUT.mkdir(parents=True, exist_ok=True)
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 260
tag = datetime.now().strftime('%Y%m%d-%H%M%S')
capture = OUT / ('phone-usb-' + tag + '.txt')

def say(msg):
    print(datetime.now().strftime('%H:%M:%S'), msg, flush=True)

def hdc_targets():
    try:
        out = subprocess.run([HDC, 'list', 'targets', '-v'], capture_output=True, text=True, timeout=6).stdout
    except subprocess.TimeoutExpired:
        return []
    # the long-running hdc server keeps stale "Offline" rows for other boards
    return [' '.join(l.split()) for l in out.splitlines() if 'Connected' in l.split()]

def fastboot_seen():
    try:
        return SERIAL in subprocess.check_output([FB, 'devices'], text=True, timeout=4)
    except Exception:
        return False

start = time.monotonic(); fd = None; last = 0; got = 0
with capture.open('wb') as dst:
    while time.monotonic() - start < limit:
        if fd is None:
            ports = glob.glob('/dev/cu.usbmodem*')
            if len(ports) == 1:
                usb = subprocess.run(['ioreg', '-p', 'IOUSB', '-w0', '-l'], capture_output=True, text=True).stdout
                if 'N30 OpenHarmony startup' in usb:
                    try:
                        fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
                        tty.setraw(fd); say('boot-report serial port ' + ports[0])
                    except OSError:
                        fd = None
        if fd is not None:
            try:
                readable, _, _ = select.select([fd], [], [], .5)
                if readable:
                    chunk = os.read(fd, 16384)
                    if not chunk:
                        raise OSError('port closed')
                    dst.write(chunk); dst.flush(); got += len(chunk)
            except (OSError, ValueError):
                os.close(fd); fd = None; say('boot-report port closed after %d bytes' % got)
        else:
            time.sleep(.5)
        now = time.monotonic()
        if now - last >= 3:
            last = now
            targets = hdc_targets()
            if targets:
                say('HDC TARGET: ' + ' | '.join(targets))
                break
            if now - start > 25 and fastboot_seen():
                say('phone is back in fastboot'); break
if fd is not None:
    os.close(fd)
say('waited %.0f s; boot-report bytes %d -> %s' % (time.monotonic() - start, got, capture))
