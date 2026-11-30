#!/usr/bin/env python3
"""Repackage the genuine OH first stage with an N30 super mapper and kernel."""
import argparse
import gzip
import hashlib
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile

def checked(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)

def align(n):
    return (n + 3) & ~3

def rewrite(original, init):
    result = bytearray()
    updated = set()
    pos = 0
    replacements = {'init': (stat.S_IFREG|0o755, init),
                    'etc/fstab.required': (stat.S_IFREG|0o644,
                        b'/dev/block/loop4 /usr ext4 ro,noload wait,required\n'
                        b'/dev/block/loop5 /vendor ext4 ro,noload wait,required\n')}
    while pos + 110 <= len(original):
        if original[pos:pos+6] != b'070701': raise ValueError('expected newc OH ramdisk')
        fields = [int(original[pos+i:pos+i+8],16) for i in range(6,110,8)]
        name_end = pos+110+fields[11]
        raw_name = original[pos+110:name_end]
        name = raw_name[:-1].decode()
        start = align(name_end)
        data = original[start:start+fields[6]]
        pos = align(start+len(data))
        if name.startswith('lib/firmware'): continue
        if name in replacements:
            fields[1], data = replacements[name]
            fields[4] = 1
            fields[6] = len(data)
            updated.add(name)
        result.extend(b'070701'+b''.join(f'{f:08x}'.encode() for f in fields)+raw_name)
        result.extend(bytes(-len(result)%4))
        result.extend(data)
        result.extend(bytes(-len(result)%4))
        if name == 'TRAILER!!!': break
    if updated != replacements.keys() or name != 'TRAILER!!!': raise ValueError('incomplete OH archive')
    return bytes(result)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('backup','mkbootimg','runtime','kernel','first-stage','lz4','out'):
        p.add_argument('--'+name,required=True,type=Path)
    a=p.parse_args()
    args={k:v.resolve() for k,v in vars(a).items()}
    backup=args['backup']; out=args['out']; tools=args['mkbootimg']
    if (backup/'device.txt').read_text().splitlines()[::2] != ['CPH2513','_a']:
        raise ValueError('wrong N30/slot capture')
    hashes={name:dig for dig,name in (line.split('  ',1) for line in (backup/'SHA256SUMS.raw').read_text().splitlines())}
    for name in ('boot_a.img','vendor_boot_a.img'):
        if hashlib.sha256((backup/name).read_bytes()).hexdigest()!=hashes[name]: raise ValueError(name)
    raw=args['runtime'].read_bytes()
    if hashlib.sha256(raw).hexdigest()!='9974fbf5adb5e566c96ac0f2f573ea8a0f6d9637355b5c472e50dee5d28d5087':
        raise ValueError('unexpected OH platform ramdisk')
    cpio=rewrite(gzip.decompress(raw),args['first_stage'].read_bytes())
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        w=Path(tmp)
        def unpack(img,name):
            return subprocess.check_output([sys.executable,tools/'unpack_bootimg.py','--boot_img',img,
                '--out',w/name,'--format=mkbootimg','-0']).decode().split('\0')[:-1]
        flags=unpack(backup/'boot_a.img','old')
        unpack(backup/'vendor_boot_a.img','vendor')
        vd=(w/'vendor/vendor_ramdisk').read_bytes()
        if vd[:4]!=(w/'old/ramdisk').read_bytes()[:4] or vd[:4]!=bytes.fromhex('02214c18'):
            raise ValueError('unexpected ramdisk format')
        compressed=subprocess.check_output([args['lz4'],'-l','-12','-c'],input=cpio)
        def decode(data): return subprocess.check_output([args['lz4'],'-dc'],input=data)
        if decode(vd+compressed)!=decode(vd)+cpio: raise ValueError('vendor/generic ramdisk mismatch')
        (w/'initrd').write_bytes(compressed)
        for flag,value in [('--kernel',str(args['kernel'])),('--ramdisk',str(w/'initrd'))]:
            flags[flags.index(flag)+1]=value
        cmdpos=flags.index('--cmdline')+1
        flags[cmdpos]=(flags[cmdpos]+' hardware=larry default_boot_device=soc/4804000.ufshc').strip()
        image=w/'boot-oh7-larry.img'
        checked([sys.executable,tools/'mkbootimg.py',*flags,'-o',image])
        result=unpack(image,'result')
        if result[result.index('--cmdline')+1]!=flags[cmdpos] or (w/'result/kernel').read_bytes()!=args['kernel'].read_bytes() or (w/'result/ramdisk').read_bytes()!=compressed:
            raise ValueError('boot roundtrip mismatch')
        # Keep the exact generic archive to exercise with a virtual disk.
        (out/'oh7-ramdisk.cpio.gz').write_bytes(gzip.compress(cpio,mtime=0))
        image.replace(out/image.name)
        print(hashlib.sha256((out/image.name).read_bytes()).hexdigest(),image.name)
if __name__=='__main__': main()
