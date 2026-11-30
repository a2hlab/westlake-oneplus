#!/usr/bin/env python3
"""Where the Camera application's controls are right now.

Prints "NAME x1 y1 x2 y2 cx cy" (the bounds and the centre, in panel pixels) for the
preview, the shutter, the camera switch, the photo and video mode labels and the
thumbnail, as far as they are on the screen.  It reads the layout (uitest dumpLayout) and
takes no picture.  Tap with:  hdc shell uinput -T -c CX CY

usage: SERIAL=<serial> camui.py          (HDC: path of hdc, default "hdc")
"""
import json, os, re, subprocess, sys

HDC = os.environ.get('HDC', 'hdc')
SERIAL = os.environ.get('SERIAL') or sys.exit("SERIAL is not set: the phone's serial number, as `hdc list targets` shows it")
# component ids of the stock com.ohos.camera of OpenHarmony 7.0
WANT = {'xComponentId': 'preview', 'SHUTTER_BUTTON_STACK': 'shutter', 'COMPONENT_ID_SWITCH_CAMERA_1': 'switch',
        'COMPONENT_ID_CONTROL_PHOTO_2': 'photo', 'COMPONENT_ID_CONTROL_VIDEO_2': 'video', 'COMPONENT_ID_THUMBNAIL_1': 'thumbnail'}

def sh(cmd):
    return subprocess.run([HDC, '-t', SERIAL, 'shell', cmd], capture_output=True, text=True, timeout=60).stdout

def controls():
    sh('rm -f /data/local/tmp/layout.json; uitest dumpLayout -p /data/local/tmp/layout.json > /dev/null 2>&1')
    raw = sh('cat /data/local/tmp/layout.json')
    found = {}

    def walk(node):
        a = node.get('attributes', {})
        key = a.get('key') or a.get('id') or ''
        if key in WANT and WANT[key] not in found:
            m = re.match(r'\[(\d+),(\d+)\]\[(\d+),(\d+)\]', a.get('bounds', ''))
            if m:
                x1, y1, x2, y2 = map(int, m.groups())
                found[WANT[key]] = (x1, y1, x2, y2, (x1 + x2) // 2, (y1 + y2) // 2)
        for child in node.get('children', []):
            walk(child)

    if '{' in raw:
        walk(json.loads(raw[raw.index('{'):]))
    return found

if __name__ == '__main__':
    found = controls()
    for name in ('preview', 'shutter', 'switch', 'photo', 'video', 'thumbnail'):
        if name in found:
            print(name, *found[name])
    if 'shutter' not in found:
        sys.exit('the Camera application is not on the screen')
