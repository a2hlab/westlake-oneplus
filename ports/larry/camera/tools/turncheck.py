#!/usr/bin/env python3
"""How is the photo that the Camera application saves turned against its preview?

With the Camera application on the screen in photo mode: takes a 4 x 4 brightness grid of
the centre square of the preview as the panel shows it, taps the shutter, takes the same
grid of the newest photo file, and says which of the eight ways of turning and mirroring
the photo's grid fits the screen's grid best.  It also prints what the application, the
camera service and the driver logged about the rotation.  Only the two grids (16 numbers
each) and the log lines leave the phone; no picture does.

A photo that is right for the way the phone is held fits "turned 0" when the phone is
upright, and "turned 180" when it stands on its head (the screen's content does not turn
with the phone); the front camera's preview is mirrored.

On the phone, in /data/local/tmp/tools: fbstat and jpgstat (common/tools at the top of the
repository; tools/push_test_tools.sh sends them).  The phone must
be still and look at something with structure.

usage: SERIAL=<serial> turncheck.py      (HDC: path of hdc, default "hdc")
"""
import os, re, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camui

N = 4
PHOTOS = '/storage/media/100/local/files/Photo/*/IMG_*.jpg'
LOG = ('larry_camera.*photo|captureSetting rotatio|getPhoneRotation|onGSensor angleZ:|set rotation camera real rotation'
       '|set rotation app rotationValue')

def sh(cmd, timeout=60):
    return subprocess.run([camui.HDC, '-t', camui.SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=timeout).stdout

def turned(g):      # a quarter turn clockwise
    return [[g[N - 1 - c][r] for c in range(N)] for r in range(N)]

def mirrored(g):    # left and right exchanged
    return [list(reversed(row)) for row in g]

def correlation(a, b):
    fa = [v for row in a for v in row]
    fb = [v for row in b for v in row]
    ma, mb = sum(fa) / len(fa), sum(fb) / len(fb)
    num = sum((p - ma) * (q - mb) for p, q in zip(fa, fb))
    den = (sum((p - ma) ** 2 for p in fa) * sum((q - mb) ** 2 for q in fb)) ** 0.5
    return num / den if den else 0.0

def main():
    ui = camui.controls()
    if 'preview' not in ui or 'shutter' not in ui:
        sys.exit('the Camera application is not on the screen')
    x1, y1, x2, y2 = ui['preview'][:4]
    w, h = x2 - x1, y2 - y1
    side = min(w, h)
    sx, sy = x1 + (w - side) // 2, y1 + (h - side) // 2
    print('preview %d,%d %dx%d; centre square at %d,%d, side %d' % (x1, y1, w, h, sx, sy, side))
    before = sh('ls %s 2>/dev/null' % PHOTOS).split()
    screen = []
    for i in range(N):      # fbstat's grid has four columns: one strip of the square per row
        out = sh('/data/local/tmp/tools/fbstat %d %d %d %d' % (sx, sy + i * side // N, side, side // N))
        rows = [list(map(float, m.group(1).split())) for m in re.finditer(r'grid row \d:\s+(.*)', out)]
        if not rows:
            sys.exit('fbstat printed no grid: ' + out.strip()[:200])
        screen.append([sum(r[c] for r in rows) / len(rows) for c in range(4)])
    sh('hilog -r')
    sh('uinput -T -c %d %d' % ui['shutter'][4:6])
    time.sleep(5)
    for line in sh('hilog -x').splitlines():
        if re.search(LOG, line) and 'HDC_LOG' not in line:
            print('  ' + line[6:18] + ' ' + line[31:190])
    new = [f for f in sh('ls %s 2>/dev/null' % PHOTOS).split() if f not in before]
    if not new:
        sys.exit('no new photo file')
    out = sh('/data/local/tmp/tools/jpgstat %s %d' % (new[-1], N))
    print('photo ' + new[-1].rsplit('/', 1)[-1] + ': ' + (out.splitlines() or ['?'])[0])
    photo = [list(map(float, m.group(1).split())) for m in re.finditer(r'grid row \d+:\s+(.*)', out)]
    if len(photo) != N:
        sys.exit('jpgstat printed no grid: ' + out.strip()[:200])
    fits = []
    g = photo
    for quarter in range(4):
        fits.append((correlation(g, screen), 'turned %3d clockwise' % (quarter * 90)))
        fits.append((correlation(mirrored(g), screen), 'turned %3d clockwise, then mirrored' % (quarter * 90)))
        g = turned(g)
    fits.sort(reverse=True)
    print('screen grid:')
    for row in screen:
        print('   ' + ' '.join('%6.1f' % v for v in row))
    print('photo grid:')
    for row in photo:
        print('   ' + ' '.join('%6.1f' % v for v in row))
    print('to look like the preview on the screen, the photo has to be:')
    for c, name in fits[:4]:
        print('   %-40s correlation %.3f' % (name, c))

if __name__ == '__main__':
    main()
