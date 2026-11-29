#!/usr/bin/env python3
"""Make the input_event records used to inject hardware key presses on the N30.

    cat keys/volup-press.bin > /dev/input/event0; sleep 0.1; cat keys/volup-release.bin > /dev/input/event0

struct input_event on arm64 is 24 bytes: 16 bytes of time (left zero, the kernel stamps the
event), u16 type, u16 code, s32 value.  Each file is one key event followed by EV_SYN.

On this phone (from /proc/bus/input/devices):
    /dev/input/event0  "qpnp_pon"   KEY_POWER (116), KEY_VOLUMEUP (115)
    /dev/input/event1  "gpio-keys"  KEY_VOLUMEDOWN (114)
"""
import struct
from pathlib import Path

EV_SYN, EV_KEY = 0, 1
KEYS = {'voldn': 114, 'volup': 115, 'power': 116}
out = Path(__file__).resolve().parent / 'keys'
out.mkdir(exist_ok=True)
for name, code in KEYS.items():
    for action, value in (('press', 1), ('release', 0)):
        record = struct.pack('<16xHHi', EV_KEY, code, value) + struct.pack('<16xHHi', EV_SYN, 0, 0)
        (out / f'{name}-{action}.bin').write_bytes(record)
print(sorted(p.name for p in out.iterdir()))
