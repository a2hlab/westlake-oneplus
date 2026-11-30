#!/usr/bin/env python3
"""Build and round-trip check a RAM-only diagnostic for a captured Nord N30."""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
# images/ramdisk.img from the SHA-256-verified Oniro v7.0.4 ARM64 release.
ONIRO_RAMDISK_SHA256 = "9a69bb50dba92811b5c1b0f2854c445a7f17596b02935e91a416d448e6435403"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as image:
        for chunk in iter(lambda: image.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def make_cpio(work, output):
    # The Linux newc format stores device majors/minors directly. Host device
    # numbers and host file inodes must not enter the boot image.
    with output.open("wb") as archive:
        inode = 0

        def entry(name, mode, payload=b"", rdev_major=0, rdev_minor=0):
            nonlocal inode
            inode += 1
            path = name.encode("ascii") + b"\0"
            # inode, mode, uid, gid, links, mtime, size, dev, rdev, name size, checksum.
            fields = (inode, mode, 0, 0, 1, 0, len(payload), 0, 0, rdev_major,
                      rdev_minor, len(path), 0)
            header = b"070701" + "".join(f"{number:08x}" for number in fields).encode("ascii")
            archive.write(header + path + bytes(-(len(header) + len(path)) % 4))
            archive.write(payload + bytes(-len(payload) % 4))

        for name in ("dev", "sys", "config", "lib", "lib64"):
            entry(name, stat.S_IFDIR | 0o755)
        entry("dev/console", stat.S_IFCHR | 0o600, rdev_major=5, rdev_minor=1)
        entry("lib64/libc.so", stat.S_IFLNK | 0o777, b"../lib/ld-musl-aarch64.so.1")
        for name in ("init", "lib/ld-musl-aarch64.so.1"):
            entry(name, stat.S_IFREG | 0o755, (work / Path(name).name).read_bytes())
        entry("TRAILER!!!", 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backup", type=Path, required=True)
    compiler = parser.add_mutually_exclusive_group(required=True)
    compiler.add_argument("--native-sdk", type=Path, help="OpenHarmony native SDK")
    compiler.add_argument("--compiled-init", type=Path, help="probe-init.c compiled on another host")
    parser.add_argument("--mkbootimg-dir", type=Path, required=True)
    parser.add_argument("--runtime-ramdisk", type=Path, required=True)
    parser.add_argument("--runtime-sha256", default=ONIRO_RAMDISK_SHA256,
                        help="SHA-256 from the supplying build (default: Oniro v7.0.4)")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    tools = args.mkbootimg_dir.resolve()
    backup = args.backup.resolve()
    model, build, slot = (backup / "device.txt").read_text().splitlines()
    if model != "CPH2513" or not build.endswith("-larry") or slot not in ("_a", "_b"):
        raise SystemExit(f"Unexpected capture: {model}, {build}, {slot}")
    source = backup / f"boot{slot}.img"
    sums = {}
    for line in (backup / "SHA256SUMS.raw").read_text().splitlines():
        digest, name = line.split("  ", 1)
        sums[name] = digest
    vendor = backup / f"vendor_boot{slot}.img"
    for captured in (source, vendor):
        if sha256(captured) != sums[captured.name]:
            raise SystemExit(f"{captured.name} differs from its verified capture")
    with source.open("rb") as f:
        header = f.read(4096)
    if header[:8] != b"ANDROID!" or struct.unpack_from("<I", header, 40)[0] != 3:
        raise SystemExit("Expected Android boot header 3")
    runtime = args.runtime_ramdisk.resolve()
    if sha256(runtime) != args.runtime_sha256.lower():
        raise SystemExit("Runtime ramdisk differs from the expected SHA-256")

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out) as temp:
        work = Path(temp)
        init = work / "init"
        if args.compiled_init:
            shutil.copyfile(args.compiled_init, init)
            init.chmod(0o755)
        else:
            sdk = args.native_sdk.resolve()
            subprocess.run([sdk / "llvm/bin/clang", "--target=aarch64-linux-ohos",
                            "--sysroot=" + str(sdk / "sysroot"), "-fPIE", "-pie", "-Os", "-Wall",
                            "-Wextra", "-Werror", HERE / "probe-init.c", "-o", init], check=True)
        elf = init.read_bytes()
        if (elf[:6] != b"\x7fELF\x02\x01" or len(elf) < 64 or
                struct.unpack_from("<HH", elf, 16) != (3, 183)):
            raise SystemExit("Expected a position-independent 64-bit little-endian AArch64 init")
        # Import only the runtime loader. The supplying board has a different kernel,
        # fstab and init configuration.
        loader = "lib/ld-musl-aarch64.so.1"
        with (work / Path(loader).name).open("wb") as dst:
            subprocess.run(["bsdtar", "-xOf", str(runtime), loader], stdout=dst, check=True)
        def unpack(image, dest):
            return subprocess.check_output([sys.executable, tools / "unpack_bootimg.py",
                                            "--boot_img", image, "--out", dest,
                                            "--format=mkbootimg", "-0"]).decode().split("\0")[:-1]

        original = work / "original"
        flags = unpack(source, original)
        vendor_dir = work / "vendor"
        unpack(vendor, vendor_dir)
        vendor_data = (vendor_dir / "vendor_ramdisk").read_bytes()
        original_magic = (original / "ramdisk").read_bytes()[:4]
        cpio = work / "probe.cpio"
        make_cpio(work, cpio)
        ramdisk = work / "ramdisk"
        if original_magic == vendor_data[:4] == bytes.fromhex("02214c18"):
            lz4 = shutil.which("lz4")
            if not lz4:
                raise SystemExit("The N30 uses legacy LZ4. Install the lz4 CLI or add it to PATH.")
            with ramdisk.open("wb") as dst:
                subprocess.run([lz4, "-l", "-12", "-c", cpio], stdout=dst, check=True)

            def decompress(data):
                return subprocess.check_output([lz4, "-d", "-c"], input=data)
        elif original_magic[:2] == vendor_data[:2] == b"\x1f\x8b":
            ramdisk.write_bytes(gzip.compress(cpio.read_bytes(), mtime=0))
            decompress = gzip.decompress
        else:
            raise SystemExit("Unsupported or inconsistent boot/vendor_boot ramdisk compression")
        # Android appends the generic archive directly after the vendor stream.
        # Checking each stream in isolation misses failures at their boundary.
        if decompress(vendor_data + ramdisk.read_bytes()) != decompress(vendor_data) + cpio.read_bytes():
            raise SystemExit("Vendor and generic ramdisks failed concatenated decompression")
        flags[flags.index("--ramdisk") + 1] = str(ramdisk)
        image = work / "boot-larry-probe.img"
        subprocess.run([sys.executable, tools / "mkbootimg.py", *flags, "-o", image], check=True)
        checked = work / "checked"
        unpack(image, checked)
        with image.open("rb") as f:
            new_header = f.read(4096)
        if (new_header[:12] != header[:12] or new_header[16:] != header[16:]
                or sha256(checked / "kernel") != sha256(original / "kernel")
                or (checked / "ramdisk").read_bytes() != ramdisk.read_bytes()):
            raise SystemExit("Repacked image failed round-trip verification")
        decoded = decompress((checked / "ramdisk").read_bytes())
        for entry in ("init", loader):
            packed = subprocess.check_output(["bsdtar", "-xOf", "-", entry], input=decoded)
            if packed != (work / Path(entry).name).read_bytes():
                raise SystemExit(f"Packaged /{entry} failed verification")
        for artifact in (init, image):
            os.replace(artifact, out / artifact.name)
        print(f"{sha256(out / image.name)}  {image.name}")


if __name__ == "__main__":
    main()
