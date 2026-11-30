"""Turn developer mode on in the N30 OpenHarmony system image.

The N30 board kernel has no /proc/dsmm/developer, the file OH init reads the
developer-mode state from (base/startup/init, InitLoadParamFiles). The
parameter const.security.developermode.state therefore never exists, and hdcd
exits at once with "non developer mode, hdcd does not start".

This rewrites /system/etc/param/hdc.para in place, same length, so exactly one
4096-byte data block of the image changes.

  make_delta.py BASE.img OUT_DIR [BASE_SHA256]

Written to OUT_DIR: system-devmode.img (BASE with the change: flash this one on a phone
that has no OpenHarmony yet), devmode-on.sparse (a one-block Android sparse image, for a
phone whose ohroot_a already holds exactly BASE: see apply.py) and devmode-undo.sparse.
With BASE_SHA256, any other base image is refused; for the sparse image give the hash
read back from the phone.  Needs debugfs and e2fsck (e2fsprogs) on PATH; on macOS run it
in a Linux container.
"""
import hashlib, shutil, struct, subprocess, sys
from pathlib import Path

if len(sys.argv) not in (3, 4):
    raise SystemExit(__doc__)
BASE = Path(sys.argv[1])
BASE_SHA = sys.argv[3] if len(sys.argv) == 4 else None
OUT = Path(sys.argv[2])
IMAGE = OUT / 'system-devmode.img'
PARA = '/system/etc/param/hdc.para'
LINE = b'const.security.developermode.state=true\n'

def debugfs(image, command):
    return subprocess.check_output(['debugfs', '-R', command, str(image)], stderr=subprocess.DEVNULL)

def digest(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for data in iter(lambda: f.read(4 << 20), b''):
            h.update(data)
    return h.hexdigest()

def new_content(raw):
    params = [l for l in raw.split(b'\n') if l.strip() and not l.lstrip().startswith(b'#')]
    assert params and all(b'developermode' not in l for l in params)
    head = (b'# hdc parameters. N30 port: the board kernel has no /proc/dsmm/developer,\n'
            b'# so init never learns the developer-mode state and hdcd refuses to start.\n'
            b'# Declare it here; init loads it like any other const parameter.\n')
    body = head + LINE + b'\n'.join(params) + b'\n'
    pad = len(raw) - len(body)
    assert pad >= 0, 'new content longer than the original file'
    while pad:                      # pad with short comment lines to the exact old length
        n = min(pad, 64)
        if n == 1:
            body += b'\n'
        else:
            body += b'#' * (n - 1) + b'\n'
        pad -= n
    assert len(body) == len(raw)
    return body

def main():
    base_sha = digest(BASE)
    if BASE_SHA and base_sha != BASE_SHA:
        raise SystemExit('base image hashes to %s, not to the hash given' % base_sha)
    OUT.mkdir(parents=True, exist_ok=True)
    raw = debugfs(BASE, 'cat ' + PARA)
    assert b'Block size:               4096' in debugfs(BASE, 'stats')
    block = int(debugfs(BASE, 'bmap ' + PARA + ' 0'))
    assert len(raw) < 4096
    new = new_content(raw)
    with BASE.open('rb') as f:
        f.seek(block * 4096)
        prior = f.read(4096)
    assert prior[:len(raw)] == raw
    updated = new + prior[len(raw):]
    if IMAGE.exists():
        raise FileExistsError(IMAGE)
    shutil.copyfile(BASE, IMAGE)
    with IMAGE.open('r+b') as f:
        f.seek(block * 4096); assert f.read(4096) == prior
        f.seek(block * 4096); f.write(updated); f.flush()
    assert debugfs(IMAGE, 'cat ' + PARA) == new
    assert debugfs(IMAGE, 'ea_list ' + PARA) == debugfs(BASE, 'ea_list ' + PARA)
    subprocess.run(['e2fsck', '-fn', str(IMAGE)], check=True, stdout=subprocess.DEVNULL)
    total = BASE.stat().st_size // 4096
    def chunk(kind, n, data=b''):
        return struct.pack('<HHII', kind, 0, n, 12 + len(data)) + data
    def sparse(data):
        return (struct.pack('<IHHHHIIII', 0xed26ff3a, 1, 0, 28, 12, 4096, total, 3, 0)
                + chunk(0xcac3, block) + chunk(0xcac1, 1, data) + chunk(0xcac3, total - block - 1))
    (OUT / 'devmode-on.sparse').write_bytes(sparse(updated))
    (OUT / 'devmode-undo.sparse').write_bytes(sparse(prior))
    (OUT / 'hdc.para.new').write_bytes(new)
    (OUT / 'hdc.para.orig').write_bytes(raw)
    sha = digest(IMAGE)
    (OUT / 'SHA256SUMS').write_text(''.join(f'{digest(OUT/n)}  {n}\n' for n in
        ['system-devmode.img', 'devmode-on.sparse', 'devmode-undo.sparse']))
    (OUT / 'block.txt').write_text(f'{block}\n')
    print('base sha256', base_sha)
    print('changed block', block, 'new system sha256', sha)
    print(new.decode())

if __name__ == '__main__':
    main()
