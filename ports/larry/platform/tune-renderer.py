#!/usr/bin/env python3
"""Select llvmpipe in an existing software-rendered N30 OpenHarmony vendor image."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def read_file(image, path):
    return subprocess.check_output(['debugfs', '-R', 'cat ' + path, image], stderr=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('vendor', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    config_path = '/etc/init.larry.cfg'
    if args.vendor.resolve() == args.output.resolve():
        parser.error('use a separate output path')
    product = read_file(args.vendor, '/etc/param/product_larry.para').splitlines()
    if b'const.product.model=CPH2513' not in product:
        parser.error('expected a Nord N30 CPH2513 vendor image')
    config = json.loads(read_file(args.vendor, config_path))
    pre_init, = [job for job in config['jobs'] if job['name'] == 'pre-init']
    commands = pre_init['cmds']
    if 'export MESA_LOADER_DRIVER_OVERRIDE kms_swrast' not in commands:
        parser.error('requires the N30 Mesa KMS software renderer and its matching system image')
    if commands.count('export GALLIUM_DRIVER softpipe') != 1 or any('LP_NUM_THREADS' in c for c in commands):
        parser.error('unexpected renderer configuration')
    index = commands.index('export GALLIUM_DRIVER softpipe')
    commands[index:index + 1] = ['export GALLIUM_DRIVER llvmpipe', 'export LP_NUM_THREADS 4']
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        work = Path(tmp).resolve()
        image = work / 'vendor.img'
        shutil.copyfile(args.vendor, image)
        cfg = work / 'init.larry.cfg'
        cfg.write_text(json.dumps(config, indent=2) + '\n')
        label = work / 'label'
        label.write_bytes(b'u:object_r:vendor_etc_file:s0\0')
        batch = work / 'batch'
        batch.write_text(f'rm {config_path}\nwrite "{cfg}" {config_path}\n'
                         f'ea_set -f "{label}" {config_path} security.selinux\n')
        run = subprocess.run(['debugfs', '-w', '-f', batch, image], capture_output=True, text=True, check=True)
        if any(not row.startswith('debugfs ') for row in run.stderr.splitlines()):
            raise RuntimeError(run.stderr)
        if read_file(image, config_path) != cfg.read_bytes():
            raise ValueError('renderer configuration readback failed')
        xattrs = subprocess.check_output(['debugfs', '-R', 'ea_list ' + config_path, image], stderr=subprocess.DEVNULL)
        if b'u:object_r:vendor_etc_file:s0' not in xattrs:
            raise ValueError('missing vendor configuration file label')
        subprocess.run(['e2fsck', '-fn', image], check=True)
        image.replace(args.output)


if __name__ == '__main__':
    main()
