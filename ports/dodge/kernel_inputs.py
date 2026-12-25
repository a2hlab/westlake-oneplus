"""Verify pinned common-kernel build inputs on any host. No device connection."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parent
PIN = json.loads((ROOT/'sources.json').read_text())['running_common_kernel']


def parse(contents, pin):
    if hashlib.sha256(contents).hexdigest() != pin['manifest_sha256']:
        raise ValueError('Unexpected build manifest SHA-256')
    entries = ElementTree.fromstring(contents).findall('project')
    revisions = {}
    for item in entries:
        revision = item.get('revision','')
        path = item.get('path','')
        if not re.fullmatch('[a-f0-9]{40}',revision):
            raise ValueError('Unpinned source '+path)
        if not path or path in revisions or Path(path).is_absolute() or '..' in Path(path).parts:
            raise ValueError('Bad project path')
        revisions[path] = revision
    if revisions.get('common')!=pin['revision'] or len(revisions)!=33:
        raise ValueError('Unexpected common kernel revision or project count')
    return revisions


def projects():
    return parse((ROOT/PIN['manifest_file']).read_bytes(), PIN)


def check_tree(root):
    for path,expected in projects().items():
        project = root/path
        if not (project/'.git').exists():
            raise ValueError('Missing checkout '+path)
        head = subprocess.check_output(['git','-C',str(project),'rev-parse','HEAD'], text=True)
        if head.strip()!=expected:
            raise ValueError('Mismatched revision for '+path)
        if subprocess.check_output(['git','-C',str(project),'status','--porcelain','--untracked-files=no']):
            raise ValueError('Tracked changes in '+path)


def check_image(path):
    if (path.stat().st_size != PIN['image_bytes'] or
            hashlib.sha256(path.read_bytes()).hexdigest() != PIN['image_sha256']):
        raise ValueError('Kernel differs from the Google CI image')


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--tree',type=Path,help='Root of the unmodified repo checkout')
    cli.add_argument('--image',type=Path,help='Google CI Image or a byte-identical copy')
    args = cli.parse_args()
    print(PIN['release'],len(projects()),'manifest pins verified')
    if args.image:
        check_image(args.image)
        print('CI image matches', PIN['image_sha256'])
    if args.tree:
        check_tree(args.tree)
        print('Project revisions and tracked files match')
