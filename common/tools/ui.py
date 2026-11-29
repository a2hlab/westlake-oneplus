#!/usr/bin/env python3
"""Drive a phone's OpenHarmony UI by visible text (uitest dumpLayout + uinput).

  ui.py texts              list the texts on the screen with their centres
  ui.py tap TEXT           tap the first element whose text contains TEXT
  ui.py find TEXT          print matching elements (text, type, checked, bounds)

Environment: HDC (path of hdc, default "hdc"); HDC_TARGET or SERIAL (the hdc target; with
neither set, hdc talks to the only connected device).
"""
import json, os, re, subprocess, sys

HDC = os.environ.get('HDC', 'hdc')
TARGET = os.environ.get('HDC_TARGET') or os.environ.get('SERIAL')

def sh(cmd, timeout=60):
    return subprocess.run([HDC] + (['-t', TARGET] if TARGET else []) + ['shell', cmd],
                          capture_output=True, text=True, timeout=timeout).stdout

def layout():
    sh('rm -f /data/local/tmp/layout.json; uitest dumpLayout -p /data/local/tmp/layout.json > /dev/null 2>&1')
    raw = sh('cat /data/local/tmp/layout.json')
    return json.loads(raw[raw.index('{'):])

def walk(node, out):
    a = node.get('attributes', {})
    m = re.match(r'\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]', a.get('bounds', ''))
    if m:
        x1, y1, x2, y2 = map(int, m.groups())
        out.append({'text': a.get('text', ''), 'type': a.get('type', ''), 'checked': a.get('checked', ''),
                    'key': a.get('key', '') or a.get('id', ''), 'cx': (x1 + x2) // 2, 'cy': (y1 + y2) // 2,
                    'bounds': (x1, y1, x2, y2), 'clickable': a.get('clickable', '')})
    for c in node.get('children', []):
        walk(c, out)

def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    nodes = []
    walk(layout(), nodes)
    cmd = sys.argv[1]
    if cmd == 'texts':
        for n in nodes:
            if n['text']:
                print('%-40s %-14s (%d,%d) %s' % (n['text'][:40], n['type'], n['cx'], n['cy'], 'checked=' + n['checked'] if n['checked'] == 'true' else ''))
        return
    hits = [n for n in nodes if sys.argv[2] in n['text']]
    if cmd == 'find':
        for n in hits:
            print(n)
        toggles = [n for n in nodes if n['type'] in ('Toggle', 'Switch', 'Checkbox')]
        for n in toggles:
            print('toggle', n)
        return
    if cmd == 'tap':
        if not hits:
            raise SystemExit('no element with text ' + sys.argv[2])
        n = hits[0]
        sh('uinput -T -c %d %d' % (n['cx'], n['cy']))
        print('tapped', n['text'], (n['cx'], n['cy']))

if __name__ == '__main__':
    main()
