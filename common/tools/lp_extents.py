#!/usr/bin/env python3
"""List the logical partitions of an Android `super` partition with their byte ranges.

  lp_extents.py SUPER_HEAD [SLOT]

SUPER_HEAD is `super` itself or a copy of its beginning (the first MiB is enough), for
example from a gzipped copy of the partition:
    gzip -dc super.img.gz | head -c 1048576 > super-head.bin
SLOT is the metadata slot (0 = boot slot A, the default; 1 = boot slot B).

Why this exists: a port that maps partitions by byte offset and size inside super has to
know those numbers, and they depend on the Android build that is installed on the phone.
The N30 port does that (ports/larry/vendor/stage/bin/larry-mounts.sh carries the numbers of
the first phone it was made on): compare them with this listing before building a vendor
image for another phone.

Both checksums of the metadata are verified; nothing is written.
"""
import hashlib, struct, sys

RESERVED = 4096          # LP_PARTITION_RESERVED_BYTES
GEOMETRY_SIZE = 4096     # LP_METADATA_GEOMETRY_SIZE; two copies follow the reserved bytes
SECTOR = 512

def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    slot = int(sys.argv[2]) if len(sys.argv) == 3 else 0
    with open(sys.argv[1], 'rb') as f:
        head = f.read(1 << 20)
    geo = head[RESERVED:RESERVED + 52]
    magic, struct_size, checksum, max_size, slots, block_size = struct.unpack('<II32sIII', geo)
    if magic != 0x616c4467 or struct_size != 52:
        raise SystemExit('no LP geometry at byte %d: not a super partition' % RESERVED)
    if hashlib.sha256(geo[:8] + bytes(32) + geo[40:]).digest() != checksum:
        raise SystemExit('geometry checksum is wrong')
    if not 0 <= slot < slots:
        raise SystemExit('slot %d: this super has %d metadata slots' % (slot, slots))
    base = RESERVED + 2 * GEOMETRY_SIZE + slot * max_size
    magic, major, minor, header_size = struct.unpack_from('<IHHI', head, base)
    if magic != 0x414c5030:
        raise SystemExit('no LP metadata header for slot %d' % slot)
    header = bytearray(head[base:base + header_size])
    header_sum = bytes(header[12:44])
    header[12:44] = bytes(32)
    if hashlib.sha256(header).digest() != header_sum:
        raise SystemExit('metadata header checksum is wrong')
    tables_size, tables_sum = struct.unpack_from('<I32s', header, 44)
    tables = head[base + header_size:base + header_size + tables_size]
    if len(tables) != tables_size or hashlib.sha256(tables).digest() != tables_sum:
        raise SystemExit('metadata tables checksum is wrong (or the copy is too short)')
    (p_off, p_num, p_size, e_off, e_num, e_size) = struct.unpack_from('<IIIIII', header, 80)
    extents = []
    for i in range(e_num):
        sectors, kind, data, source = struct.unpack_from('<QIQI', tables, e_off + i * e_size)
        extents.append((sectors, kind, data, source))
    print('metadata %d.%d, slot %d, %d partitions' % (major, minor, slot, p_num))
    print('%-22s %14s %14s  %s' % ('partition', 'byte offset', 'bytes', 'note'))
    for i in range(p_num):
        name, attributes, first, count, group = struct.unpack_from('<36sIIII', tables, p_off + i * p_size)
        name = name.rstrip(b'\0').decode()
        if count == 0:
            print('%-22s %14s %14s  no space allocated' % (name, '-', 0))
            continue
        mine = extents[first:first + count]
        note = '' if count == 1 else '%d extents: cannot be mapped as one range' % count
        if any(kind != 0 for _, kind, _, _ in mine):
            note = (note + '; ' if note else '') + 'not a linear extent'
        for sectors, kind, data, source in mine:
            print('%-22s %14d %14d  %s' % (name, data * SECTOR, sectors * SECTOR, note))

if __name__ == '__main__':
    main()
