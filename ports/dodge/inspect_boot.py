"""Offline validation and private extraction for the observed v4 OnePlus 13 boot layout."""
import argparse
import hashlib
import json
import os
import re
import struct
import subprocess

from capture import DEST, HOME, IMAGES, SUPER_SIZE, digest, parts_digest
from kernel_inputs import PIN, projects


def check(ok, message):
    if not ok:
        raise ValueError(message)


def split_trees(data):
    trees = []
    pos = 0
    while pos < len(data):
        check(len(data)-pos >= 40, 'Short DTB')
        magic, n = struct.unpack_from('>II', data, pos)
        check(magic == 0xd00dfeed and 40 <= n <= len(data)-pos, 'Invalid DTB size or magic')
        trees.append(data[pos:pos+n])
        pos += n
    check(trees, 'Empty tree list')
    return trees


def root_properties(tree):
    # Read only the root, never print chosen/bootargs or other private properties.
    _, total, start, strings, _, _, _, _, strlen, length = struct.unpack_from('>10I', tree)
    check(total == len(tree) and strings+strlen <= total and start+length <= total,
          'Bad FDT bounds')
    check(tree[start:start+8] == struct.pack('>II', 1, 0), 'Expected empty root node')
    i = start+8
    props = {}
    while i+4 <= start+length:
        token, = struct.unpack_from('>I', tree, i)
        i += 4
        if token in (1,2):
            return props
        if token == 4:
            continue
        check(token == 3 and i+8 <= start+length, 'Bad FDT property')
        size, offset = struct.unpack_from('>II', tree, i)
        i += 8
        check(i+size <= start+length and offset < strlen, 'FDT property out of bounds')
        end = tree.index(b'\0', strings+offset, strings+strlen)
        key = tree[strings+offset:end].decode('ascii')
        props[key] = tree[i:i+size]
        i += (size+3) & ~3
    raise ValueError('Unterminated root')


def overlays(data):
    check(len(data) >= 32, 'Short DTBO header')
    magic,total,header,stride,count,offset,_,version = struct.unpack_from('>8I', data)
    check(magic == 0xd7b7ab1e and version == 0 and stride == header == 32 and
          offset >= header and 0 < count and offset+stride*count <= total <= len(data),
          'Unexpected DTBO table')
    trees = []
    for i in range(count):
        n,start = struct.unpack_from('>II', data, offset+i*stride)
        check(start >= offset+stride*count and start+n <= total, 'DTBO out of bounds')
        parts = split_trees(data[start:start+n])
        check(len(parts) == 1, 'Expected a single overlay')
        trees.extend(parts)
    return trees


def vendor_trees(path):
    with path.open('rb') as source:
        header = source.read(2128)
        version,page,_,_,ramdisk = struct.unpack_from('<5I',header,8)
        size,dtb = struct.unpack_from('<II',header,2096)
        check(header[:8] == b'VNDRBOOT' and version == 4 and page == 4096 and size == 2128,
              'Unexpected vendor boot layout')
        source.seek(page + ((ramdisk+page-1)//page)*page)
        check(0 < dtb <= path.stat().st_size - source.tell(), 'Vendor DTB out of bounds')
        return split_trees(source.read(dtb))


def board(tree):
    p = root_properties(tree)
    out = {'sha256': hashlib.sha256(tree).hexdigest(), 'bytes':len(tree)}
    for key in ('model','compatible'):
        if key in p:
            out[key] = p[key].rstrip(b'\0').decode('ascii').split('\0')
    for key in ('oplus,project-id','qcom,board-id','qcom,msm-id'):
        if key in p:
            out[key] = [v for (v,) in struct.iter_unpack('>I',p[key])]
    return out


def verify_firmware():
    expect = {n+'.img' for n in IMAGES} | {'running.dtb'}
    sums = {}
    for line in (DEST/'SHA256SUMS.raw').read_text().splitlines():
        h,name = line.split('  ')
        check(name in expect and name not in sums,'Unexpected manifest entry')
        check(digest(DEST/name)[1] == h, 'Damaged backup: '+name)
        sums[name] = h
    check(sums.keys() == expect, 'Incomplete backup')
    return sums


def inspect_slot(slot):
    result = {}
    for name in ['boot','init_boot','recovery','vendor_boot','dtbo','vbmeta',
                 'vbmeta_vendor','vbmeta_system']:
        path = DEST/f'{name}_{slot}.img'
        with path.open('rb') as src:
            buf = src.read(4096)
            src.seek(-64,2)
            if name.startswith('vbmeta'):
                check(buf[:4] == b'AVB0','Missing vbmeta header')
                continue
            check(src.read(4) == b'AVBf','Missing AVB footer')
            if name in ('boot','init_boot','recovery'):
                version, = struct.unpack_from('<I',buf,40)
                kernel,ramdisk = struct.unpack_from('<II',buf,8)
                check(buf[:8] == b'ANDROID!' and version == 4, 'Invalid boot header')
                check((kernel > 0) == (name == 'boot') and
                      (ramdisk > 0) == (name != 'boot') and
                      4096+kernel+ramdisk < path.stat().st_size, 'Unexpected v4 contents')
                result[name] = dict(header_version=version,kernel_bytes=kernel,ramdisk_bytes=ramdisk)
    dtbs = vendor_trees(DEST/f'vendor_boot_{slot}.img')
    dtbos = overlays((DEST/f'dtbo_{slot}.img').read_bytes())
    result.update(base_trees=len(dtbs), overlays=len(dtbos))
    if slot == 'b':
        # Zero-based selections measured in /proc/bootconfig on this boot.
        for name,tree in [('base-2.dtb',dtbs[2]), ('overlay-2.dtbo',dtbos[2])]:
            result[name] = board(tree)
            dest = DEST/name
            if not dest.exists():
                with dest.open('xb') as f:
                    f.write(tree)
            check(dest.read_bytes() == tree, 'Extraction mismatch')
    return result


def check_overlay(live, overlay):
    check(23893 in overlay.get('oplus,project-id', []), 'Wrong project')
    for k in ('model','qcom,board-id','compatible'):
        check(k in live and live[k] == overlay.get(k), 'Running tree differs on '+k)


def avb_match(vbmeta, name, data):
    """Compare with a hash descriptor in the captured vbmeta. No trust-chain assertion."""
    check(len(vbmeta)>=256 and vbmeta[:4]==b'AVB0', 'Invalid vbmeta header')
    auth,aux = struct.unpack_from('>QQ',vbmeta,12)
    offset,size = struct.unpack_from('>QQ',vbmeta,96)
    check(offset+size <= aux and 256+auth+aux <= len(vbmeta), 'Invalid AVB bounds')
    pos = 256+auth+offset
    end = pos+size
    while pos < end:
        check(pos+16 <= end,'Short AVB descriptor')
        tag,n = struct.unpack_from('>QQ',vbmeta,pos)
        pos += 16
        check(pos+n <= end,'Oversized descriptor')
        if tag == 2:
            check(n >= 116,'Truncated hash descriptor')
            num,alg,p,s,d = struct.unpack_from('>Q32sIII',vbmeta,pos)
            check(116+p+s+d <= n, 'Invalid AVB hash size')
            j = pos+116
            if vbmeta[j:j+p] == name.encode():
                check(alg.rstrip(b'\0') == b'sha256' and d == 32 and
                      0 < num <= len(data), 'Invalid image size or algorithm')
                expected = vbmeta[j+p+s:j+p+s+d]
                check(hashlib.sha256(vbmeta[j+p:j+p+s]+data[:num]).digest() == expected,
                      'AVB hash mismatch for '+name)
                return num
        pos += n
    raise ValueError('Missing descriptor for '+name)


def verify_original():
    stock = (HOME/'stock-CPH2653-16.0.10.600-EEA'/'init_boot.img').read_bytes()
    digest256 = hashlib.sha256(stock).hexdigest()
    check(len(stock)==8388608 and digest256 ==
          'bb1953d9e2b589e16374d9ba14c39bf3e89ccef8c09c110ad45b977824a80386',
          'Unexpected EU stock image')
    patched = (DEST/'init_boot_b.img').read_bytes()
    length, = struct.unpack_from('<I',patched,12)
    cpio = subprocess.run(['lz4','-d','-c'],input=patched[4096:4096+length],
                          check=True,capture_output=True).stdout
    # SHA-1 is the original-file identifier recorded by Magisk.
    marker = re.findall(b'SHA1=([a-f0-9]{40})',cpio)
    check(b'.backup/.magisk' in cpio and marker == [hashlib.sha1(stock).hexdigest().encode()],
          'Original image differs from the identifier in Magisk')
    size = avb_match((DEST/'vbmeta_b.img').read_bytes(),'init_boot',stock)
    return dict(sha256=digest256, magisk_original_match=True, vbmeta_b_verified_bytes=size)


def verify_super():
    checksum,name = (DEST/'SUPER.sha256.raw').read_text().strip().split('  ')
    check(name=='super.img' and parts_digest(DEST/'super-parts') == (SUPER_SIZE,checksum),
          'Shared system image failed verification')
    return dict(bytes=SUPER_SIZE,sha256=checksum)


def kernel_digest(boot):
    with boot.open('rb') as f:
        hdr = f.read(4096)
        check(len(hdr)==4096 and hdr[:8]==b'ANDROID!' and struct.unpack_from('<I',hdr,40)[0]==4,
              'Expected v4 boot image')
        size, = struct.unpack_from('<I',hdr,8)
        check(0 < size <= boot.stat().st_size-4096, 'Truncated kernel')
        return hashlib.sha256(f.read(size)).hexdigest()


def verify_kernel():
    check(kernel_digest(DEST/'boot_b.img')==PIN['image_sha256'],'Kernel differs from pinned CI image')
    return dict(projects=len(projects()),release=PIN['release'],sha256=PIN['image_sha256'])


def report():
    sums = verify_firmware()
    live = board((DEST/'running.dtb').read_bytes())
    slots = {s:inspect_slot(s) for s in 'ba'}
    check_overlay(live,slots['b']['overlay-2.dtbo'])
    return dict(verified=len(sums), running=live, slots=slots, kernel=verify_kernel())


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', action='store_true', help='Check the separate stock init_boot')
    parser.add_argument('--super', action='store_true', help='Decompress and verify the OS archive')
    args = parser.parse_args()
    values = report()
    if args.stock:
        values['stock'] = verify_original()
    if args.super:
        values['super'] = verify_super()
    print(json.dumps(values,indent=2))
