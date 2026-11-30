#!/usr/bin/env python3
"""Does the N30's liquid crystal follow the scan-out buffer?  Analysis of tp_picture.sh.

  tp_picture.py DIR [DIR ...]

The touch sensor is inside the LCD cell, so its raw capacitance map (36 rows down the
screen, 16 columns across) shifts a little with the state of the liquid crystal above each
electrode: about one count out of 800 between white and black.  tp_picture.sh paints
patterns into the scan-out buffer with the backlight off and reads the map after each.

Three contrasts, each from all readings of a run:

  fill   white minus black, mean over the electrodes       (needs a stable baseline)
  tb     per electrode: reading under white-over-black minus reading under
         black-over-white; then the mean of that over the top half of the sensor minus
         the mean over the bottom half
  lr     the same for left|right patterns and the left and right halves

In tb and lr each electrode is compared with itself and the two halves with each other, so
electrode offsets and drift cancel.  As a control the tb pattern is also evaluated over the
left/right halves and the lr pattern over the top/bottom halves, where a picture gives 0.

Each contrast comes with its standard error (from the scatter between electrodes) and
t = contrast / error.  The verdict uses tb only: with a picture on the glass it was -0.75
to -0.82 (t -21 to -24) in every run here, without one between -0.10 and +0.03.  fill
agrees (-0.8 to -1.1 against -0.1 to -0.2) but carries the drift between readings; lr is
weak and not repeatable on this panel (-0.42, -0.03 and -0.13 in three runs with a
picture).  Electrodes that jump between two levels during the run (a few dozen do, by
about 170 counts) are left out.
"""
import glob
import math
import os
import re
import statistics as st
import sys


def load(path):
    rows = []
    for line in open(path, errors='replace'):
        m = re.match(r'\[\s*(\d+)\]\s*(.*)', line)
        if m:
            rows.append([int(v) for v in re.findall(r'-?\d+', m.group(2))])
        elif rows:
            break                      # first block only
    return rows


def analyse(d):
    reads = {}
    for p in sorted(glob.glob(os.path.join(d, '*-*-*.txt'))):
        name = os.path.basename(p)[:-4].rsplit('-', 2)[0]
        m = load(p)
        if m:
            reads.setdefault(name, []).append(m)
    if not reads:
        return None
    first = next(iter(reads.values()))[0]
    nr, nc = len(first), len(first[0])
    cells = [(r, c) for r in range(nr) for c in range(nc)]
    every = [m for ms in reads.values() for m in ms]
    steady = [rc for rc in cells
              if max(m[rc[0]][rc[1]] for m in every) - min(m[rc[0]][rc[1]] for m in every) <= 20]

    def mean_at(name, rc):
        return st.mean(m[rc[0]][rc[1]] for m in reads[name])

    def contrast(a, b, group1, group2=None):
        """mean over group1 of (a - b), minus the same over group2; with its standard error"""
        d1 = [mean_at(a, rc) - mean_at(b, rc) for rc in group1]
        v, var = st.mean(d1), st.pvariance(d1) / len(d1)
        if group2 is not None:
            d2 = [mean_at(a, rc) - mean_at(b, rc) for rc in group2]
            v -= st.mean(d2)
            var += st.pvariance(d2) / len(d2)
        return v, math.sqrt(var)

    top = [rc for rc in steady if rc[0] < nr // 2]
    bottom = [rc for rc in steady if rc[0] >= nr // 2]
    left = [rc for rc in steady if rc[1] < nc // 2]
    right = [rc for rc in steady if rc[1] >= nc // 2]
    out = []
    W, K = 'fill_ffffff', 'fill_000000'
    if W in reads and K in reads:
        out.append(('fill  white - black, all electrodes',) + contrast(W, K, steady))
    A, B = 'tb_ffffff_000000', 'tb_000000_ffffff'
    if A in reads and B in reads:
        out.append(('tb    top half - bottom half',) + contrast(A, B, top, bottom))
        out.append(('      control: left half - right half',) + contrast(A, B, left, right))
    A, B = 'lr_ffffff_000000', 'lr_000000_ffffff'
    if A in reads and B in reads:
        out.append(('lr    left half - right half',) + contrast(A, B, left, right))
        out.append(('      control: top half - bottom half',) + contrast(A, B, top, bottom))
    n = min(len(v) for v in reads.values())
    return nr, nc, len(steady), n, out


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    for d in sys.argv[1:]:
        res = analyse(d)
        if res is None:
            print('%s: no readings' % d)
            continue
        nr, nc, steady, n, out = res
        print('%s: map %d x %d, %d of %d electrodes steady, %d readings per pattern'
              % (os.path.basename(os.path.normpath(d)), nr, nc, steady, nr * nc, n))
        for name, v, err in out:
            t = v / err if err else 0.0
            print('  %-40s %+6.2f +- %.2f   t %+6.1f' % (name, v, err, t))
        tb = [(v, v / e if e else 0.0) for name, v, e in out if name.startswith('tb')]
        if tb:
            v, t = tb[0]
            verdict = ('picture follows the buffer' if v <= -0.4 and t <= -8 else
                       'no picture' if abs(v) < 0.2 else 'unclear')
            print('  -> %s' % verdict)

if __name__ == '__main__':
    main()
