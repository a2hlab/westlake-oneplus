#!/usr/bin/env python3
"""Frame pacing of a phone's OpenHarmony render service during scripted gestures.

  HDC_TARGET=<target> fps_probe.py GESTURES [LABEL]
       environment: HDC_TARGET, or SERIAL if that is not set (the hdc target, required);
       HDC (path of hdc, default "hdc")

Wakes the screen, goes to the desktop, then for each gesture clears the render service's
record of presented frames, injects the gesture and reads the record back
(hidumper -s RenderService -a "composer fps": one time stamp in ns per presented frame).
Prints, per gesture, the frame count and the intervals between frames of the animation.

GESTURES is a text file with one gesture per line, three fields separated by tabs: the
seconds to let the animation finish, the input command to run on the phone, a name.
    5	uinput -T -c 154 336	open Settings (tap its icon)
Coordinates depend on the screen and on the desktop's layout, so every model keeps its own
list (the N30's is in ports/larry/tools/fps_probe.py, which calls probe() here).

It taps and swipes on the phone: not for a phone somebody is using.  Where it has run: the N30.
"""
import os, subprocess, sys, time

HDC = os.environ.get('HDC', 'hdc')
TARGET = os.environ.get('HDC_TARGET') or os.environ.get('SERIAL') or ''

def sh(cmd, timeout=60):
    return subprocess.run([HDC, '-t', TARGET, 'shell', cmd], capture_output=True, text=True, timeout=timeout).stdout

def probe(gestures, label=''):
    """GESTURES: (name, input command, seconds to let the animation finish) each."""
    gl = [l for l in sh('hidumper -s RenderService -a "gles"').splitlines() if l.startswith('GL_RENDERER')]
    print(label, gl[0] if gl else 'GL_RENDERER: ?')
    sh('power-shell wakeup; power-shell timeout -o 600000; sleep 1; uinput -K -d 1 -u 1; sleep 3')
    for name, cmd, wait in gestures:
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

def main():
    if len(sys.argv) not in (2, 3) or sys.argv[1].startswith('-'):
        raise SystemExit(__doc__)
    if not TARGET:
        raise SystemExit('HDC_TARGET is not set: the phone, as `hdc list targets` shows it')
    gestures = []
    with open(sys.argv[1]) as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line.strip() or line.lstrip().startswith('#'):
                continue
            fields = line.split('\t')
            try:
                gestures.append((fields[2], fields[1], float(fields[0])))
            except (IndexError, ValueError):
                raise SystemExit('%s line %d: expected SECONDS<tab>COMMAND<tab>NAME' % (sys.argv[1], n))
    probe(gestures, sys.argv[2] if len(sys.argv) > 2 else '')

if __name__ == '__main__':
    main()
