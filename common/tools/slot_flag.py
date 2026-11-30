#!/usr/bin/env python3
"""Work out, offline, the four sectors that mark a phone's active boot slot "successful".

  slot_flag.py HEAD.bin TAIL.bin OUT_DIR [SLOT]

For Qualcomm A/B phones with 4096-byte sectors, where the bootloader keeps the slot state in
the partition table of the disk that holds boot_a and boot_b (/dev/block/sde on both phones
of this repository).  HEAD.bin = the first blocks of that disk, TAIL.bin = its last blocks;
16 blocks of 4096 bytes each are enough for both:
    dd if=/dev/block/sde bs=4096 count=16 of=HEAD.bin
    dd if=/dev/block/sde bs=4096 skip=$((BLOCKS - 16)) of=TAIL.bin    (BLOCKS: blockdev --getsz, divided by 8)
SLOT is a or b; without it, the slot whose boot partition carries the "active" bit.

The slot state lives in byte 6 of the attribute field of the boot_<slot> entry (bit 2 =
active, bits 3..5 = tries left, bit 6 = successful, bit 7 = unbootable), in the primary and
in the backup table.  Marking the slot successful is: set bit 6 there (and clear bit 7),
recompute the CRC of the entry array and of each header.  Nothing is written anywhere but
OUT_DIR; the result says exactly which bytes differ.  OpenHarmony never marks its slot, so
without this the bootloader counts the tries down and then leaves the slot.

Where it has run: on copies of the N30's table (its sectors have not been written to that
phone), and on copies of the OnePlus 6's table from before and after `sgdisk -A 39:set:54`
on that phone: the four sectors it works out are the ones sgdisk wrote.
"""
import struct, sys, zlib
from pathlib import Path

BS = 4096

def header(buf, off):
    h = bytearray(buf[off:off + BS])
    sig, rev, hsize, hcrc = struct.unpack_from('<8sIII', h)
    assert sig == b'EFI PART' and hsize == 92, 'not a GPT header (this tool knows 4096-byte sectors only)'
    calc = zlib.crc32(bytes(h[:16]) + b'\0\0\0\0' + bytes(h[20:hsize])) & 0xffffffff
    assert calc == hcrc, 'header CRC is already wrong'
    cur, alt = struct.unpack_from('<QQ', h, 24)
    ent_lba, nent, esize, ecrc = struct.unpack_from('<QIII', h, 72)
    assert esize == 128 and 0 < nent <= 1024, 'unexpected partition entry size or count'
    return h, cur, alt, ent_lba, ecrc, nent

def set_header(h, ecrc):
    struct.pack_into('<I', h, 88, ecrc)
    struct.pack_into('<I', h, 16, 0)
    struct.pack_into('<I', h, 16, zlib.crc32(bytes(h[:92])) & 0xffffffff)

def name_of(entries, i):
    return entries[i * 128 + 56: i * 128 + 128].decode('utf-16le').rstrip('\0')

def main():
    if len(sys.argv) not in (4, 5) or (len(sys.argv) == 5 and sys.argv[4] not in ('a', 'b')):
        raise SystemExit(__doc__)
    head, tail, out = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes(), Path(sys.argv[3])
    out.mkdir(parents=True, exist_ok=True)
    ph, cur, alt, pent, pcrc, nent = header(head, BS)
    disk_blocks = alt + 1               # the backup header is the disk's last block
    first_tail = disk_blocks - len(tail) // BS
    assert cur == 1 and pent >= 2 and alt >= first_tail > pent, 'HEAD is not the start of the disk, or TAIL too short'
    bh, bcur, balt, bent, bcrc, bnent = header(tail, (alt - first_tail) * BS)
    assert (bcur, balt, bnent) == (disk_blocks - 1, 1, nent) and bent >= first_tail, 'TAIL is not the end of the same disk'
    size = nent * 128
    assert pent * BS + size <= len(head) and (bent - first_tail) * BS + size <= len(tail), 'HEAD or TAIL too short for the entry array'
    pe = bytearray(head[pent * BS: pent * BS + size])
    be = bytearray(tail[(bent - first_tail) * BS: (bent - first_tail) * BS + size])
    assert pe == be and zlib.crc32(bytes(pe)) & 0xffffffff == pcrc == bcrc, 'entry arrays differ or CRC wrong'
    names = [name_of(pe, i) for i in range(nent)]
    if len(sys.argv) == 5:
        slot = sys.argv[4]
    else:
        active = [s for s in 'ab' if 'boot_' + s in names and pe[names.index('boot_' + s) * 128 + 54] & 0x04]
        assert len(active) == 1, 'no single active slot (active: %s): name the slot' % (active or 'none')
        slot = active[0]
    assert 'boot_' + slot in names, 'no boot_%s on this disk' % slot
    index = names.index('boot_' + slot)
    pos = index * 128 + 54
    old = pe[pos]
    assert old & 0x04, 'slot %s is not the active slot' % slot
    new = (old | 0x40) & 0x7f
    print('boot_%s is entry %d; flag byte at entry-array offset %d: %#04x -> %#04x' % (slot, index + 1, pos, old, new))
    if new == old:
        print('already marked successful'); return
    blk = pos // BS          # the block of the array the byte sits in
    p_lba, b_lba = pent + blk, bent + blk
    orig = {1: head[BS:2 * BS], p_lba: head[p_lba * BS:(p_lba + 1) * BS],
            b_lba: tail[(b_lba - first_tail) * BS:(b_lba - first_tail + 1) * BS],
            alt: tail[(alt - first_tail) * BS:(alt - first_tail + 1) * BS]}
    assert all(len(v) == BS for v in orig.values()), 'HEAD or TAIL does not hold all four sectors'
    pe[pos] = new
    ecrc = zlib.crc32(bytes(pe)) & 0xffffffff
    set_header(ph, ecrc); set_header(bh, ecrc)
    entry_block = bytearray(orig[p_lba]); entry_block[pos - blk * BS] = new      # that one byte, the rest as on the disk
    sectors = {1: bytes(ph), p_lba: bytes(entry_block), b_lba: bytes(entry_block), alt: bytes(bh)}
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
