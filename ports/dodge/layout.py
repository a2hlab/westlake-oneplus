"""Validate the captured dodge slot B layout without mounting or modifying any image."""
import argparse
import gzip
import hashlib
import json
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from capture import DEST, PART, SUPER_SIZE
from inspect_boot import check

FSTYPES = {'system_b':'erofs','system_ext_b':'erofs','product_b':'erofs','vendor_b':'erofs',
           'odm_b':'erofs','system_dlkm_b':'erofs','vendor_dlkm_b':'ext4'}
LP = Path(__file__).resolve().parents[2]/'common/tools/lp_extents.py'
LP_SHA = '911ff08f33cbe757662de11d955cd2a8fe69aa83494d7fd4cdc852a34736371b'


def read_map(dump,names):
    lines = dump.splitlines()
    check(lines and lines[0]=='Slot 1:' and 'Current slot: _b' in lines and
          'Update state: none' in lines, 'Expected idle slot B')
    result = {k:[] for k in names}
    name = None
    ranges = []
    for line in lines:
        line = line.strip()
        if line.startswith('Name: '):
            name = line[6:]
            logical = 0
        elif name in result and ' .. ' in line:
            m = re.fullmatch(r'(\d+) \.\. (\d+) linear super (\d+)',line)
            check(m, 'Unsupported extent for '+name)
            first,last,base = map(int,m.groups())
            size = (last-first+1)*512
            start = base*512
            check(first == logical and size>0 and size%4096==start%4096==0 and
                  start >= 4096 and start+size <= SUPER_SIZE, 'Bad extent in '+name)
            logical = last+1
            result[name].append((start,size))
            ranges.append((start,start+size))
    check(all(result.values()), 'Missing required partition')
    ranges.sort()
    check(all(right<=following for (_,right),(following,_) in zip(ranges,ranges[1:])),
          'Overlapping physical extents')
    return result


def compare_lp(folder,layout):
    check(hashlib.sha256(LP.read_bytes()).hexdigest()==LP_SHA, 'Unexpected Westlake reader version')
    with gzip.open(folder/'000.img.gz','rb') as src, tempfile.NamedTemporaryFile() as head:
        head.write(src.read(1024*1024))
        head.flush()
        for slot in ('0','1'):
            output = subprocess.check_output([sys.executable,str(LP),head.name,slot],text=True)
            if slot=='1':
                lp = {k:[] for k in layout}
                for line in output.splitlines()[2:]:
                    name,off,size,*_ = line.split()
                    if name in lp:
                        lp[name].append((int(off),int(size)))
                check(lp==layout,'Partition map differs between live lpdump and super metadata')


def mapped_blocks(extents,raw,offset):
    logical = 0
    for start,size in extents:
        left = max(start,offset)
        right = min(start+size,offset+len(raw))
        if left<right:
            yield logical+left-start,raw[left-offset:right-offset]
        logical += size


def merkle(leaves,salt):
    check(len(leaves)>0 and len(leaves)%32==0,'Incomplete SHA-256 leaf list')
    while len(leaves)>32:
        padded = leaves+bytes(-len(leaves)%4096)
        leaves = b''.join(hashlib.sha256(salt+padded[i:i+4096]).digest()
                          for i in range(0,len(padded),4096))
    return leaves


def read_logical(folder,extents,offset,size,part=PART):
    """Read a small contiguous logical record, even if physically fragmented."""
    check(0<=offset and 0<size<=1024*1024 and offset+size<=sum(n for _,n in extents),
          'Invalid metadata range')
    result = bytearray()
    for start,length in extents:
        if offset>=length:
            offset -= length
            continue
        while offset<length and len(result)<size:
            index,within = divmod(start+offset,part)
            take = min(length-offset,size-len(result),part-within)
            with gzip.open(folder/f'{index:03d}.img.gz','rb') as src:
                src.seek(within)
                block = src.read(take)
            check(len(block)==take,'Short logical read')
            result.extend(block)
            offset += take
        if len(result)==size:
            return bytes(result)
        offset = 0
    raise ValueError('Incomplete logical read')


def tree_roots(folder,layout):
    odm = layout['odm_b']
    footer = read_logical(folder,odm,sum(n for _,n in odm)-64,64)
    check(footer[:4]==b'AVBf','Missing ODM footer')
    offset,length = struct.unpack_from('>QQ',footer,20)
    records = [(DEST/(name+'.img')).read_bytes()
               for name in ('vbmeta_b','vbmeta_system_b','vbmeta_vendor_b')]
    records.append(read_logical(folder,odm,offset,length))
    roots = {}
    for index,data in enumerate(records):
        check(data[:4]==b'AVB0','Missing vbmeta')
        auth,aux = struct.unpack_from('>QQ',data,12)
        start,length = struct.unpack_from('>QQ',data,96)
        check(start+length <= aux and 256+auth+aux <= len(data),'Bad descriptor bounds')
        i = 256+auth+start
        end = i+length
        while i<end:
            check(i+16<=end,'Short descriptor')
            tag,n = struct.unpack_from('>QQ',data,i)
            i += 16
            check(i+n<=end,'Oversized descriptor')
            if tag==1:
                check(n>=164,'Short hashtree descriptor')
                ver,size,_,_,db,hb,_,_,_,alg,p,s,d = struct.unpack_from('>I3Q3I2Q32s3I',data,i)
                check(ver==1 and db==hb==4096 and alg.rstrip(b'\0')==b'sha256' and
                      d==32 and 164+p+s+d<=n and size%4096==0, 'Unexpected hashtree format')
                j = i+164
                name = data[j:j+p].decode()+'_b'
                check((index==3)==(name=='odm_b'),'Unexpected ODM descriptor source')
                check(name not in roots,'Duplicate hashtree')
                roots[name] = (size,data[j+p:j+p+s],data[j+p+s:j+p+s+d])
            i += n
    check(set(roots)==set(FSTYPES), 'Unexpected set of protected partitions')
    return roots


def filesystem(data):
    if data[1024:1028]==bytes.fromhex('e2e1f5e0'):
        return 'erofs'
    if data[1080:1082]==bytes.fromhex('53ef'):
        return 'ext4'
    raise ValueError('Unknown filesystem')


def verify_logical(folder,layout,summary):
    # Read physical extents once. Store the 32-byte leaf hashes in logical order.
    roots = tree_roots(folder,layout)
    leaves = {k:bytearray(size//4096*32) for k,(size,_,_) in roots.items()}
    seen = {k:0 for k in layout}
    magic = {}
    for index,begin in enumerate(range(0,SUPER_SIZE,PART)):
        stop = min(begin+PART,SUPER_SIZE)
        if not any(offset<stop and offset+length>begin for entries in layout.values()
                   for offset,length in entries):
            continue
        with gzip.open(folder/f'{index:03d}.img.gz','rb') as src:
            raw = src.read(PART+1)
        check(len(raw)==stop-begin,'Wrong compressed part size')
        for name,entries in layout.items():
            for logical,block in mapped_blocks(entries,memoryview(raw),begin):
                seen[name] += len(block)
                if logical==0:
                    magic[name] = filesystem(block)
                if name in roots:
                    size,salt,_ = roots[name]
                    for off in range(0,min(len(block),size-logical),4096):
                        j = (logical+off)//4096*32
                        leaves[name][j:j+32] = hashlib.sha256(salt+block[off:off+4096]).digest()
        del raw
    check(magic==FSTYPES,'Filesystem types differ from the live mounts')
    for name in layout:
        check(seen[name]==summary[name]['bytes'],'Missing data for '+name)
        summary[name]['filesystem_verified'] = True
        if name in roots:
            size,salt,expected = roots[name]
            check(size<=seen[name] and merkle(leaves[name],salt)==expected,
                  'AVB root mismatch for '+name)
            summary[name]['avb_bytes_verified'] = size


def report(verify=False):
    folder = DEST/'super-parts'
    layout = read_map((DEST/'lpdump-1.txt').read_text(),FSTYPES)
    compare_lp(folder,layout)
    summary = {k:{'extents':len(v),'bytes':sum(n for _,n in v),'filesystem':FSTYPES[k]}
               for k,v in layout.items()}
    if verify:
        verify_logical(folder,layout,summary)
    return summary


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--verify',action='store_true',help='Also reconstruct the filesystems and compare AVB hashes')
    print(json.dumps(report(parser.parse_args().verify),indent=2))
