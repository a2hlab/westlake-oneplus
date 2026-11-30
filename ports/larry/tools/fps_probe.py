#!/usr/bin/env python3
"""Frame pacing of the N30's render service during scripted gestures.

  SERIAL=<serial> fps_probe.py [LABEL]        (HDC: path of hdc, default "hdc")

Wakes the screen, goes to the desktop, then for each gesture clears the render service's
record of presented frames, injects the gesture and reads the record back
(hidumper -s RenderService -a "composer fps": one time stamp in ns per presented frame).
Prints, per gesture, the frame count and the intervals between frames of the animation.
The gesture coordinates are for this phone's 1080 x 2400 screen and the stock desktop layout
(Settings icon at 154,336).

This file is the N30's part: the gestures.  The measuring is common/tools/fps_probe.py,
shared with the other models.
"""
import importlib.util, os, sys
from pathlib import Path

SERIAL = os.environ.get('SERIAL') or sys.exit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")

GESTURES = [   # name, input command, seconds to let the animation finish
    ('open Settings (tap its icon)', 'uinput -T -c 154 336', 5),
    ('scroll the Settings list', 'uinput -T -m 540 1800 540 700 300', 4),
    ('back to the desktop (Home)', 'uinput -K -d 1 -u 1', 5),
    ('pull down the notification panel', 'uinput -T -m 300 5 300 1400 300', 4),
    ('close it (Back)', 'uinput -K -d 2 -u 2', 4),
]

def main():
    path = Path(__file__).resolve().parents[3] / 'common' / 'tools' / 'fps_probe.py'
    if not path.is_file():
        raise SystemExit(f'{path} is missing: this script needs the whole repository, not a copy of ports/larry/tools')
    spec = importlib.util.spec_from_file_location('common_fps_probe', path)
    common = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(common)
    common.TARGET = SERIAL
    common.probe(GESTURES, sys.argv[1] if len(sys.argv) > 1 else '')

if __name__ == '__main__':
    main()
