"""raw scanout dump -> PNG (no third-party modules).
usage: raw2png.py in.raw out.png [width height pitch] [--bgra|--rgba] [--scale N]"""
import struct, sys, zlib
args = [a for a in sys.argv[1:] if not a.startswith('--')]
src, dst = args[0], args[1]
w, h, pitch = (int(args[2]), int(args[3]), int(args[4])) if len(args) >= 5 else (1080, 2400, 4352)
order = 'rgba' if '--rgba' in sys.argv else 'bgra'
scale = int(sys.argv[sys.argv.index('--scale') + 1]) if '--scale' in sys.argv else 2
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
