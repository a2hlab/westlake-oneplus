#!/usr/bin/env python3
"""Which files of an image call faccessat(), and with which flag.

    faccessat_users.py IMAGE.img...          ext4 images; needs debugfs (e2fsprogs)

A kernel older than Linux 5.8 has no faccessat2 system call, so the C library cannot serve
faccessat() with AT_SYMLINK_NOFOLLOW: it returns EINVAL.  Without a flag the call works, and
AT_EACCESS the C library serves in another way.  This lists who is affected in an image:
every file that takes faccessat from the C library, how often it calls it and what it passes
as the flag.  remove-without-faccessat2.patch is the fix for the one known source of such
calls, OpenHarmony's c_utils; this shows which files were built from it, as a library of
their own or with a copy linked in.

The image is only read.  The name is looked up in the image's bytes, the blocks are traced
back to files with debugfs, and the calls are read from the files' AArch64 code: a call of
the function's entry in the procedure linkage table, and before it the last value put into
the register of the fourth argument.
"""
import re
import struct
import subprocess
import sys

NAME = b'faccessat'
FLAGS = {0: 'no flag', 0x100: 'AT_SYMLINK_NOFOLLOW', 0x200: 'AT_EACCESS', None: 'not read'}
CHUNK = 64 << 20


def debugfs(image, request, binary=False):
    r = subprocess.run(['debugfs', '-R', request, image], capture_output=True)
    return r.stdout if binary else r.stdout.decode(errors='replace')


def files_naming(image):
    """Paths of the files that have NAME as a whole string in one of their blocks."""
    needle = b'\0' + NAME + b'\0'
    blocks = set()
    with open(image, 'rb') as f:
        pos, tail = 0, b''
        while True:
            buf = f.read(CHUNK)
            if not buf:
                break
            data = tail + buf
            base = pos - len(tail)
            i = data.find(needle)
            while i >= 0:
                blocks.add((base + i + 1) // 4096)
                i = data.find(needle, i + 1)
            tail = data[-(len(needle) - 1):]
            pos += len(buf)
    if not blocks:
        return [], 0
    inodes, free = set(), 0
    for line in debugfs(image, 'icheck ' + ' '.join(str(b) for b in sorted(blocks))).splitlines():
        m = re.match(r'\d+\s+(\S.*)$', line)
        if m and m[1].isdigit():
            inodes.add(int(m[1]))
        elif m:
            free += 1                       # a block no file owns: what a replaced file left behind
    if not inodes:
        return [], free
    out = debugfs(image, 'ncheck ' + ' '.join(str(i) for i in sorted(inodes)))
    return sorted(line.split(None, 1)[1] for line in out.splitlines()[1:] if '\t' in line or ' ' in line), free


def calls(elf):
    """(what the file does with NAME, the flags of its calls) for an AArch64 ELF file's bytes."""
    if elf[:4] != b'\x7fELF' or elf[4] != 2 or struct.unpack_from('<H', elf, 18)[0] != 183:
        return 'not a 64-bit Arm program or library', []
    phoff, = struct.unpack_from('<Q', elf, 0x20)
    phnum, = struct.unpack_from('<H', elf, 0x38)
    loads, dynamic = [], None
    for i in range(phnum):
        kind, _, off, va, _, size, _, _ = struct.unpack_from('<IIQQQQQQ', elf, phoff + 56 * i)
        if kind == 1:
            loads.append((va, off, size))
        elif kind == 2:
            dynamic = (off, size)
    if not dynamic:
        return 'no dynamic section', []

    def at(va):
        for v, off, size in loads:
            if v <= va < v + size:
                return va - v + off
        raise ValueError(va)

    tags = {}
    for i in range(dynamic[1] // 16):
        tag, value = struct.unpack_from('<qQ', elf, dynamic[0] + 16 * i)
        tags.setdefault(tag, value)
    try:
        symtab, strtab = at(tags[6]), at(tags[5])
        jmprel, size = (at(tags[23]), tags[2]) if 23 in tags else (0, 0)
    except (KeyError, ValueError):
        return 'dynamic section not understood', []
    slot = None
    for i in range(size // 24):
        offset, info, _ = struct.unpack_from('<QQq', elf, jmprel + 24 * i)
        name, = struct.unpack_from('<I', elf, symtab + 24 * (info >> 32))
        if elf[strtab + name:strtab + name + len(NAME) + 1] == NAME + b'\0':
            slot = offset
    if slot is None:
        return 'does not call it through its linkage table (the C library offers it)', []
    # the table's entry for the slot: adrp x16, PAGE; ldr x17, [x16, #LOW]; add x16, ...; br x17
    load = 0xF9400211 | (((slot & 0xfff) // 8) << 10)
    entries = set()
    for p in range(4, len(elf) - 3, 4):
        if struct.unpack_from('<I', elf, p)[0] != load:
            continue
        adrp, = struct.unpack_from('<I', elf, p - 4)
        if adrp & 0x9F00001F != 0x90000010:             # adrp x16
            continue
        pages = ((adrp >> 5) & 0x7FFFF) << 2 | (adrp >> 29) & 3
        if pages & 0x100000:
            pages -= 1 << 21
        here = [va + (p - 4 - off) for va, off, size in loads if off <= p - 4 < off + size]
        if here and (here[0] & ~0xfff) + (pages << 12) == slot & ~0xfff:
            entries.add(p - 4)
    flags = []
    for p in range(0, len(elf) - 3, 4):
        word, = struct.unpack_from('<I', elf, p)
        if word & 0x7C000000 != 0x14000000:             # b and bl
            continue
        distance = word & 0x3FFFFFF
        if distance & 0x2000000:
            distance -= 1 << 26
        if p + 4 * distance not in entries:
            continue
        flag = None
        for back in range(1, 16):
            if p < 4 * back:
                break
            before, = struct.unpack_from('<I', elf, p - 4 * back)
            if before & 0xFFE0001F == 0x52800003:       # mov w3, #value
                flag = (before >> 5) & 0xffff
                break
            if before == 0x2A1F03E3:                    # mov w3, wzr
                flag = 0
                break
        flags.append(flag)
    return 'calls it', flags


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    for image in sys.argv[1:]:
        paths, free = files_naming(image)
        print('%s: %d files name %s%s' % (image.split('/')[-1], len(paths), NAME.decode(),
              '; %d more blocks with the name belong to no file' % free if free else ''))
        affected = 0
        for path in paths:
            what, flags = calls(debugfs(image, 'cat ' + path, binary=True))
            if not flags:
                print('  %-78s %s' % (path, what))
                continue
            count = {}
            for flag in flags:
                count[flag] = count.get(flag, 0) + 1
            text = ', '.join('%d x %s' % (n, FLAGS.get(flag, hex(flag) if flag is not None else '?'))
                             for flag, n in sorted(count.items(), key=lambda kv: -1 if kv[0] is None else kv[0]))
            affected += 0x100 in count
            print('  %-78s %2d calls: %s' % (path, len(flags), text))
        print('  %d files call it with AT_SYMLINK_NOFOLLOW' % affected)


if __name__ == '__main__':
    main()
