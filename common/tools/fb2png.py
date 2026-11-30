"""Raw scan-out dump (made by fbdump, beside this file) -> PNG, with no third-party modules.
usage: fb2png.py in.raw out.png WIDTH HEIGHT PITCH [--bgra|--rgba] [--scale N]
       WIDTH HEIGHT PITCH: the first three numbers of the "DUMP" line fbdump prints on stderr
       (the N30's panel: 1080 2400 4352).  --scale N keeps every Nth pixel (default 2)."""
import struct, sys, zlib
argv, scale = sys.argv[1:], 2
if '--scale' in argv[:-1]:
    i = argv.index('--scale'); scale = int(argv[i + 1]); del argv[i:i + 2]
args = [a for a in argv if not a.startswith('--')]
if len(args) != 5:
    raise SystemExit(__doc__)
src, dst = args[0], args[1]
w, h, pitch = int(args[2]), int(args[3]), int(args[4])
order = 'rgba' if '--rgba' in sys.argv else 'bgra'
raw = open(src, 'rb').read()
ow, oh = w // scale, h // scale
rows = bytearray()
nonblack = 0
for y in range(oh):
    line = raw[(y * scale) * pitch:(y * scale) * pitch + w * 4]
    px = line[::4 * scale], line[1::4 * scale], line[2::4 * scale]
    r, g, b = (px[2], px[1], px[0]) if order == 'bgra' else px
    row = bytearray(ow * 3)
    row[0::3] = r[:ow]; row[1::3] = g[:ow]; row[2::3] = b[:ow]
    nonblack += sum(1 for v in row if v > 16)
    rows += b'\x00' + row
def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', ow, oh, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(bytes(rows), 6)) + chunk(b'IEND', b'')
open(dst, 'wb').write(png)
print(f'{dst}: {ow}x{oh}, non-black samples {100.0 * nonblack / (ow * oh * 3):.1f}%')
