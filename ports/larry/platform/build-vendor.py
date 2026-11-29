#!/usr/bin/env python3
"""Prepare the N30 OH vendor image using the matching OH platform build."""
import json
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

package, output = map(lambda s: Path(s).resolve(), sys.argv[1:3])
vendor = package / 'vendor' / 'etc'
output.mkdir(exist_ok=True, parents=True)
with tempfile.TemporaryDirectory(dir=output) as temp:
    work = Path(temp)
    img = work/'vendor.img'
    shutil.copyfile(package/'images/vendor.img', img)
    cmds = []
    def remove(path):
        cmds.append('rm /etc/' + path)
    label = work/'label'
    label.write_bytes(b'u:object_r:vendor_etc_file:s0\0')
    def add(path, contents):
        dest = work / ('file-' + str(len(cmds)))
        dest.write_text(contents)
        cmds.extend([f'write {dest} /etc/{path}', f'ea_set -f {label} /etc/{path} security.selinux'])
    # Use the N30's board init and the HDI hosts supported by this vendor image.
    for name in ['init.fajita.cfg','init.fajita.sh','init.fajita.usb.cfg','init.insmod.sh',
                 'fstab.fajita','mount-data.sh','logdump.sh','param/product_fajita.para',
                 'param/hardware_fajita.para', 'init/hdf_devhost.cfg', 'init/bt_sock_service.cfg',
                 'init/intelligent_voice_engine.cfg','init/qpower_sa.cfg','init/timekeep_sa.cfg']:
        remove(name)
    hosts = json.loads((vendor/'init/hdf_devhost.cfg').read_text())
    required_hosts = {'composer_host', 'allocator_host', 'input_user_host', 'pin_auth_host', 'user_auth_host', 'power_host'}
    hosts['services'] = [service for service in hosts['services'] if service['name'] in required_hosts]
    missing = required_hosts - {service['name'] for service in hosts['services']}
    if missing:
        raise ValueError(f"Missing OpenHarmony host configuration: {', '.join(sorted(missing))}")
    add('init/hdf_devhost.cfg', json.dumps(hosts, indent=2))
    # The OH pre-init job uses mount_fstab_sp. The first stage has already handled root and vendor.
    add('fstab.larry', '/dev/block/loop6 /data ext4 nosuid,nodev,noatime wait\n')
    add('init.larry.cfg',json.dumps({'import':['/vendor/etc/init.larry.usb.cfg'],
        'jobs':[{'name':'init','cmds':[
            'export LIBGL_DRIVERS_PATH /vendor/lib64/chipsetsdk',
            'chown root composer_host /sys/class/backlight/panel0-backlight/brightness',
            'chmod 0664 /sys/class/backlight/panel0-backlight/brightness']}]},indent=2))
    usb = (vendor/'init.fajita.usb.cfg').read_text().replace('a600000.dwc3','4e00000.dwc3')
    usb = usb.replace('A8HEV4DG4D5DH002083','${ohos.boot.sn}')
    json.loads(usb)
    add('init.larry.usb.cfg', usb)
    add('param/hardware_larry.para','const.product.hardwareversion=CPH2513\n')
    add('param/product_larry.para','const.product.brand=OnePlus\nconst.build.product=larry\n'
        'const.product.model=CPH2513\nconst.product.name=OnePlus Nord N30 5G\n'
        'const.product.manufacturer=OnePlus\n')
    # With the vendor boot command line first, OH resolves hardware=qcom.
    # Both names intentionally select this N30's configurations.
    for alias, target in [('fstab.qcom','fstab.larry'),('init.qcom.cfg','init.larry.cfg')]:
        cmds.append(f'symlink /etc/{alias} {target}')
        cmds.append(f'ea_set -f {label} /etc/{alias} security.selinux')
    batch = work/'batch'
    batch.write_text('\n'.join(cmds) + '\n')
    run = subprocess.run(['debugfs','-w','-f',batch,img],text=True,capture_output=True,check=True)
    errors=[s for s in run.stderr.splitlines() if not s.startswith('debugfs ')]
    if errors: raise RuntimeError(errors)
    subprocess.run(['e2label',img,'ohvendor'],check=True)
    subprocess.run(['e2fsck','-fn',img],check=True)
    for path in ('init.larry.cfg','fstab.larry'):
        listing=subprocess.check_output(['debugfs','-R','ea_list /etc/'+path,img],text=True)
        if 'u:object_r:vendor_etc_file:s0' not in listing: raise RuntimeError(path)
    os.replace(img,output/'vendor.img')
    if (output/'data.img').exists(): sys.exit(0)
    data = work/'data.img'
    with data.open('wb') as disk: disk.truncate(1536 * 1024 * 1024)
    subprocess.run(['mke2fs','-q','-t','ext4','-b','4096','-L','ohdata','-O',
                    '^orphan_file,^metadata_csum_seed',data],check=True)
    subprocess.run(['e2fsck','-fn',data],check=True)
    os.replace(data,output/'data.img')
