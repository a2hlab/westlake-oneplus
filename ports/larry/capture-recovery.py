#!/usr/bin/env python3
"""Capture the N30 OS partitions to a private directory. No device writes."""
import argparse
import fcntl
import gzip
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile


def local_digest(path):
    digest = hashlib.sha256()
    size = 0
    opener = gzip.open if path.name.endswith(".gz") else open
    with opener(path, "rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            digest.update(block)
            size += len(block)
    return size, digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", required=True)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    os.umask(0o077)
    args.directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    fd = os.open(args.directory, os.O_RDONLY)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit("Another capture is using this directory")
        capture(args)
    finally:
        os.close(fd)


def capture(args):
    adb = [args.adb, "-s", args.serial]

    def shell(command, root=False):
        if root:
            command = "su -c " + shlex.quote(command)
        return subprocess.check_output([*adb, "shell", command], text=True).strip()

    def check_state():
        model = shell("getprop ro.product.model")
        if model != "CPH2513" or shell("getprop ro.soc.model") != "SM6375":
            raise SystemExit("Expected a OnePlus CPH2513 with SM6375")
        if shell("id -u", root=True) != "0":
            raise SystemExit("ADB shell requires root access to read the partitions")
        snapshot = shell("snapshotctl dump", root=True)
        if "Update state: none" not in snapshot.splitlines():
            raise SystemExit("Cannot capture a consistent super image during an OTA")
        build = shell("getprop ro.lineage.version")
        slot = shell("getprop ro.boot.slot_suffix")
        if not build.endswith("-larry") or slot not in ("_a", "_b"):
            raise SystemExit(f"Expected a larry LineageOS build on slot A or B: {build}, {slot}")
        return model, build, slot

    identity = check_state()
    manifest = args.directory / "SHA256SUMS.raw"
    if manifest.exists():
        raise SystemExit("Completed capture already exists. Use a new directory for a new snapshot.")
    names = [name + "_" + slot for slot in ("a", "b") for name in
             ("boot", "vendor_boot", "dtbo", "vbmeta", "vbmeta_system", "vbmeta_vendor")]
    names.append("super")
    sums = []
    for name in names:
        device = "/dev/block/by-name/" + name
        size = int(shell("blockdev --getsize64 " + device, root=True))
        filename = name + (".img.gz" if name == "super" else ".img")
        path = args.directory / filename
        print(f"{name}: verifying source ({size:,} bytes)", flush=True)
        expected = shell("sha256sum " + device, root=True).split()[0]
        if path.exists():
            if local_digest(path) != (size, expected):
                raise SystemExit(f"Existing {path} differs from phone. Use a new directory.")
        else:
            suffix = ".partial.gz" if name == "super" else ".partial"
            with tempfile.NamedTemporaryFile(dir=args.directory, suffix=suffix, delete=False) as handle:
                partial = Path(handle.name)
            try:
                opener = gzip.open(partial, "wb", compresslevel=1) if name == "super" else partial.open("wb")
                with opener as dst, subprocess.Popen(
                    [*adb, "exec-out", "su -c " + shlex.quote("cat " + device)],
                    stdout=subprocess.PIPE,
                ) as proc:
                    with proc.stdout:
                        shutil.copyfileobj(proc.stdout, dst, length=1024 * 1024)
                    if proc.wait():
                        raise SystemExit(f"ADB read failed for {name}")
                if local_digest(partial) != (size, expected):
                    raise SystemExit(f"Size/hash mismatch for {name}")
                os.replace(partial, path)
            finally:
                partial.unlink(missing_ok=True)
        sums.append(f"{expected}  {name}.img\n")
        print(f"{name}: verified", flush=True)
    if identity != check_state():
        raise SystemExit("Device state changed during capture")
    for slot in (0, 1):
        result = shell(f"lpdump --slot={slot} /dev/block/by-name/super", root=True)
        (args.directory / f"lpdump-{slot}.txt").write_text(result + "\n")
    (args.directory / "device.txt").write_text("\n".join(identity) + "\n")
    with tempfile.NamedTemporaryFile(mode="w", dir=args.directory, delete=False) as tmp:
        tmp.writelines(sums)
    os.replace(tmp.name, manifest)
    print(f"Verified {len(sums)} partitions. Hashes refer to uncompressed images.")


if __name__ == "__main__":
    main()
