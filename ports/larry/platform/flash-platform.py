#!/usr/bin/env python3
"""Install on the captured N30 in userspace fastboot, switching boot only at the end."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

PARTITIONS = (('ohroot_a','system-larry.img'), ('ohvendor_a','vendor.img'), ('ohdata_a','data.img'))
def sha(path):
    h=hashlib.sha256()
    with path.open('rb') as f:
        while chunk:=f.read(4*1024*1024): h.update(chunk)
    return h.hexdigest()

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial',required=True)
    p.add_argument('--images',type=Path,required=True)
    p.add_argument('--backup',type=Path,required=True)
    p.add_argument('--fastboot',default=shutil.which('fastboot') or 'fastboot')
    opts=p.parse_args()
    if (opts.backup/'device.txt').read_text().splitlines()[::2]!=['CPH2513','_a']:
        sys.exit('Expected CPH2513 slot A backup')
    expected=dict((name,digest) for digest,name in (s.split(None,1) for s in
        (opts.images/'SHA256SUMS').read_text().splitlines()))
    for name in ('boot-oh7-larry.img',*(im for _,im in PARTITIONS)):
        if sha(opts.images/name)!=expected[name]: sys.exit('Image checksum mismatch: '+name)
    def call(*args, timeout=30, must=True):
        r=subprocess.run([opts.fastboot,'-s',opts.serial,*args],text=True,stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=timeout)
        print(r.stdout, end='',flush=True)
        if must: r.check_returncode()
        return r
    def var(k, allow_missing=False, timeout=30):
        r=call('getvar',k,must=False,timeout=timeout)
        if allow_missing and re.search(r"FAILED \(remote: 'Partition not found'\)",r.stdout):
            return None
        r.check_returncode()
        m=re.search(r'^'+re.escape(k)+r':\s*(.+)$',r.stdout,re.MULTILINE)
        if not m: sys.exit('Missing variable '+k)
        return m.group(1).strip()
    def require(k, values, timeout=30):
        if var(k,timeout=timeout) not in values: sys.exit('Unexpected '+k)
    mode=var('is-userspace',timeout=150)
    if mode=='no':
        require('product',{'holi'})
        require('current-slot',{'a'})
        call('reboot','fastboot',timeout=100)
        require('is-userspace',{'yes'},timeout=60)
    elif mode!='yes':
        sys.exit('Expected bootloader fastboot or fastbootd')
    require('current-slot',{'a'})
    # Fastbootd obtains product from Android recovery properties on this model.
    require('product',{'holi','larry','CPH2513','OP5958L1'})
    require('snapshot-update-status',{'none'})
    if int(var('partition-size:super'),0)!=12884901888: sys.exit('Unexpected super size')
    if int(var('partition-size:boot_a'),0)!=(opts.backup/'boot_a.img').stat().st_size:
        sys.exit('Unexpected boot partition size')
    fresh=[]
    for partition,image in PARTITIONS:
        length=(opts.images/image).stat().st_size
        logical=var('is-logical:'+partition,allow_missing=True)
        if logical is None:
            fresh.append(partition)
        elif logical!='yes' or int(var('partition-size:'+partition),0)!=length:
            sys.exit('Existing partition differs: '+partition)
    # New volumes can always be retried. Never implicitly overwrite OH user data on reinstall.
    # A state file records only this installation's incomplete data initialization.
    pending=opts.images/('.'+opts.serial+'.ohdata-initializing')
    if 'ohdata_a' in fresh:
        pending.touch(exist_ok=True)
    for partition,image in PARTITIONS:
        length=(opts.images/image).stat().st_size
        if partition in fresh:
            call('create-logical-partition',partition,str(length))
        require('is-logical:'+partition,{'yes'})
        if int(var('partition-size:'+partition),0)!=length: sys.exit('Unexpected allocated size')
    for partition,image in PARTITIONS:
        if partition=='ohdata_a' and not pending.exists(): continue
        call('-S','32M','flash',partition,str(opts.images/image),timeout=900)
        if partition=='ohdata_a': pending.unlink()
    call('reboot','bootloader')
    for _ in range(90):
        devices=subprocess.check_output([opts.fastboot,'devices'],text=True)
        if any(line.split()[:1]==[opts.serial] for line in devices.splitlines()): break
        time.sleep(1)
    require('is-userspace',{'no'})
    require('current-slot',{'a'})
    require('product',{'holi'})
    if int(var('partition-size:boot_a'),0)!=(opts.backup/'boot_a.img').stat().st_size:
        sys.exit('Unexpected physical boot partition size')
    call('flash','boot_a',str(opts.images/'boot-oh7-larry.img'),timeout=120)
    require('current-slot',{'a'})
    call('reboot')
if __name__=='__main__': main()
