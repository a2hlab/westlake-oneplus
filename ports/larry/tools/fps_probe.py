#!/usr/bin/env python3
"""Frame pacing of the N30's render service during scripted gestures.

  SERIAL=<serial> fps_probe.py [LABEL]        (HDC: path of hdc, default "hdc")

Wakes the screen, goes to the desktop, then for each gesture clears the render service's
record of presented frames, injects the gesture and reads the record back
(hidumper -s RenderService -a "composer fps": one time stamp in ns per presented frame).
Prints, per gesture, the frame count and the intervals between frames of the animation.
The gesture coordinates are for this phone's 1080 x 2400 screen and the stock desktop layout
(Settings icon at 154,336).
"""
import os, subprocess, sys, time

HDC = os.environ.get('HDC', 'hdc')
SERIAL = os.environ.get('SERIAL') or sys.exit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")

def sh(cmd, timeout=60):
    return subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout).stdout

GESTURES = [   # name, input command, seconds to let the animation finish
    ('open Settings (tap its icon)', 'uinput -T -c 154 336', 5),
    ('scroll the Settings list', 'uinput -T -m 540 1800 540 700 300', 4),
    ('back to the desktop (Home)', 'uinput -K -d 1 -u 1', 5),
    ('pull down the notification panel', 'uinput -T -m 300 5 300 1400 300', 4),
    ('close it (Back)', 'uinput -K -d 2 -u 2', 4),
]

def main():
    label = sys.argv[1] if len(sys.argv) > 1 else ''
    gl = [l for l in sh('hidumper -s RenderService -a "gles"').splitlines() if l.startswith('GL_RENDERER')]
    print(label, gl[0] if gl else 'GL_RENDERER: ?')
    sh('power-shell wakeup; power-shell timeout -o 600000; sleep 1; uinput -K -d 1 -u 1; sleep 3')
    for name, cmd, wait in GESTURES:
        sh('hidumper -s RenderService -a "composer fpsClear"')
        sh(cmd + ' > /dev/null 2>&1')
        time.sleep(wait)
        out = sh('hidumper -s RenderService -a "composer fps"')
        ts = sorted(int(l) for l in out.split() if l.isdigit() and len(l) > 8)
        iv = [(b - a) / 1e6 for a, b in zip(ts, ts[1:])]
        # the animation is the longest stretch of frames with no gap above 400 ms
        best, cur = [], []
        for x in iv:
            if x < 400:
                cur.append(x)
            else:
                best, cur = (cur if len(cur) > len(best) else best), []
        best = cur if len(cur) > len(best) else best
        if best:
            s = sorted(best)
            print('%-34s %3d frames presented; longest run %3d frames: mean %5.1f ms (%.1f fps), median %5.1f, worst %5.1f'
                  % (name, len(ts), len(best) + 1, sum(best) / len(best), 1000 * len(best) / sum(best), s[len(s) // 2], s[-1]))
        else:
            print('%-34s %3d frames presented, no run' % (name, len(ts)))

if __name__ == '__main__':
    main()
