#!/usr/bin/env python3
"""Work out, offline, the four sectors that mark the N30's boot slot A "successful".

  slot_flag.py HEAD.bin TAIL.bin OUT_DIR

HEAD.bin = first 16 blocks (4096 bytes each) of /dev/block/sde, TAIL.bin = its last 16.
The slot state lives in byte 6 of the attribute field of the boot_a entry of that disk's
partition table (bit 6 = successful, bit 7 = unbootable, bits 3..5 = tries left), in the
primary and in the backup table.  Marking the slot successful is: set bit 6 there,
recompute the CRC of the entry array and of each header.  Nothing is written anywhere
but OUT_DIR; the result says exactly which bytes differ.
"""
import struct, sys, zlib
from pathlib import Path

BS = 4096
DISK_BLOCKS = 505856

def header(buf, off):
    h = bytearray(buf[off:off + BS])
    sig, rev, hsize, hcrc = struct.unpack_from('<8sIII', h)
    assert sig == b'EFI PART' and hsize == 92, 'not a GPT header'
    calc = zlib.crc32(bytes(h[:16]) + b'\0\0\0\0' + bytes(h[20:hsize])) & 0xffffffff
    assert calc == hcrc, 'header CRC is already wrong'
    cur, alt = struct.unpack_from('<QQ', h, 24)
    ent_lba, nent, esize, ecrc = struct.unpack_from('<QIII', h, 72)
    assert (nent, esize) == (64, 128)
    return h, cur, alt, ent_lba, ecrc

def set_header(h, ecrc):
    struct.pack_into('<I', h, 88, ecrc)
    struct.pack_into('<I', h, 16, 0)
    struct.pack_into('<I', h, 16, zlib.crc32(bytes(h[:92])) & 0xffffffff)

def main():
    head, tail, out = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes(), Path(sys.argv[3])
    out.mkdir(parents=True, exist_ok=True)
    first_tail = DISK_BLOCKS - len(tail) // BS
    ph, cur, alt, pent, pcrc = header(head, BS)
    assert (cur, alt, pent) == (1, DISK_BLOCKS - 1, 2)
    bh, bcur, balt, bent, bcrc = header(tail, (alt - first_tail) * BS)
    assert (bcur, balt) == (DISK_BLOCKS - 1, 1) and bent >= first_tail
    pe = bytearray(head[pent * BS: pent * BS + 8192])
    be = bytearray(tail[(bent - first_tail) * BS: (bent - first_tail) * BS + 8192])
    assert pe == be and zlib.crc32(bytes(pe)) & 0xffffffff == pcrc == bcrc, 'entry arrays differ or CRC wrong'
    index = next(i for i in range(64) if pe[i * 128 + 56: i * 128 + 128].decode('utf-16le').rstrip('\0') == 'boot_a')
    pos = index * 128 + 54
    old = pe[pos]
    assert old & 0x04, 'slot a is not the active slot'
    new = (old | 0x40) & 0x7f
    print('boot_a is entry %d; flag byte at entry-array offset %d: %#04x -> %#04x' % (index + 1, pos, old, new))
    if new == old:
        print('already marked successful'); return
    assert pos < BS      # the byte sits in the first block of the array
    pe[pos] = new
    ecrc = zlib.crc32(bytes(pe)) & 0xffffffff
    set_header(ph, ecrc); set_header(bh, ecrc)
    sectors = {1: bytes(ph), pent: bytes(pe[:BS]), bent: bytes(pe[:BS]), alt: bytes(bh)}
    orig = {1: head[BS:2 * BS], pent: head[pent * BS:(pent + 1) * BS],
            bent: tail[(bent - first_tail) * BS:(bent - first_tail + 1) * BS], alt: tail[(alt - first_tail) * BS:(alt - first_tail + 1) * BS]}
    for lba in sorted(sectors):
        (out / ('lba-%d.new' % lba)).write_bytes(sectors[lba])
        (out / ('lba-%d.old' % lba)).write_bytes(orig[lba])
        diff = [i for i in range(BS) if sectors[lba][i] != orig[lba][i]]
        print('  block %6d: %d bytes differ at offsets %s' % (lba, len(diff), diff))
    # check the result the way a reader of the table would
    for name, h in (('primary', ph), ('backup', bh)):
        hc = struct.unpack_from('<I', h, 16)[0]
        assert zlib.crc32(bytes(h[:16]) + b'\0\0\0\0' + bytes(h[20:92])) & 0xffffffff == hc
        assert struct.unpack_from('<I', h, 88)[0] == zlib.crc32(bytes(pe)) & 0xffffffff
    print('new entry-array CRC %#010x; both headers verify' % ecrc)

if __name__ == '__main__':
    main()
