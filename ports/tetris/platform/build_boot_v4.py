#!/usr/bin/env python3
"""Pure-Python Android Boot Header v4 packer/unpacker and OHOS ramdisk rewriter for CMF Phone 1 (tetris).

Observed CMF Phone 1 (A015 / MT6878, slot A) boot v4 split:
  - boot_a.img:      header v4 (1584 bytes, page 4096), legacy-LZ4 kernel (0x184c2102), ramdisk == 0, AVBf
  - init_boot_a.img: header v4 (1584 bytes, page 4096), kernel == 0, legacy-LZ4 ramdisk (0x184c2102), AVBf
"""
import argparse
import gzip
import hashlib
import shutil
import stat
import struct
import subprocess
from pathlib import Path

BOOT_MAGIC = b"ANDROID!"
BOOT_V4_HEADER_SIZE = 1584
BOOT_V4_PAGE_SIZE = 4096
LZ4_LEGACY_MAGIC = bytes.fromhex("02214c18")

FSTAB_REQUIRED_EXT4 = (
    b"/dev/block/mapper/ohroot /usr ext4 ro,noload wait,required\n"
    b"/dev/block/mapper/ohvendor /vendor ext4 ro,noload wait,required\n"
)
# Stock fajita init_early's supportedFileSystems[] only lists ext4/f2fs/overlay,
# so etc/fstab.required always declares ext4 while libtetris_erofs.so (preloaded
# by tetris-init) mounts /usr as EROFS first and falls back to ext4 automatically.
DEFAULT_FSTAB_REQUIRED = FSTAB_REQUIRED_EXT4


def align4(n: int) -> int:
    return (n + 3) & ~3


def page_align(n: int, page: int = BOOT_V4_PAGE_SIZE) -> int:
    return ((n + page - 1) // page) * page


def parse_boot_v4(data: bytes) -> dict:
    if len(data) < BOOT_V4_PAGE_SIZE:
        raise ValueError("image shorter than one v4 page")
    if data[:8] != BOOT_MAGIC:
        raise ValueError("missing ANDROID! boot magic")
    kernel_size, ramdisk_size, os_version, header_size = struct.unpack_from("<4I", data, 8)
    header_version, = struct.unpack_from("<I", data, 40)
    if header_version != 4 or header_size != BOOT_V4_HEADER_SIZE:
        raise ValueError(f"unsupported boot header version={header_version} size={header_size}")
    cmdline = data[44 : 44 + 1532].split(b"\0", 1)[0].decode("ascii")
    signature_size, = struct.unpack_from("<I", data, 1576)

    k_off = BOOT_V4_PAGE_SIZE
    r_off = k_off + page_align(kernel_size)
    s_off = r_off + page_align(ramdisk_size)
    if s_off + signature_size > len(data):
        raise ValueError("boot v4 payloads exceed image size")

    return {
        "header_version": header_version,
        "header_size": header_size,
        "os_version": os_version,
        "cmdline": cmdline,
        "kernel": data[k_off : k_off + kernel_size],
        "ramdisk": data[r_off : r_off + ramdisk_size],
        "signature": data[s_off : s_off + signature_size],
    }


def build_boot_v4(*, kernel: bytes = b"", ramdisk: bytes = b"", os_version: int = 0, cmdline: str = "") -> bytes:
    if bool(kernel) == bool(ramdisk):
        raise ValueError("boot v4 image must contain exactly one of kernel (boot) or ramdisk (init_boot)")
    cmd_bytes = cmdline.encode("ascii")
    if len(cmd_bytes) >= 1532:
        raise ValueError("cmdline exceeds v4 1532-byte limit")

    hdr = bytearray(BOOT_V4_PAGE_SIZE)
    hdr[0:8] = BOOT_MAGIC
    struct.pack_into("<4I", hdr, 8, len(kernel), len(ramdisk), os_version, BOOT_V4_HEADER_SIZE)
    struct.pack_into("<I", hdr, 40, 4)
    hdr[44 : 44 + len(cmd_bytes)] = cmd_bytes
    struct.pack_into("<I", hdr, 1576, 0)

    out = bytearray(hdr)
    if kernel:
        out.extend(kernel)
        out.extend(bytes(page_align(len(kernel)) - len(kernel)))
    if ramdisk:
        out.extend(ramdisk)
        out.extend(bytes(page_align(len(ramdisk)) - len(ramdisk)))
    return bytes(out)


def make_newc_entry(name: str, mode: int, data: bytes, ino: int) -> bytes:
    raw_name = name.encode("utf-8") + b"\x00"
    fields = [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(raw_name), 0]
    out = bytearray(b"070701" + b"".join(f"{f:08x}".encode("ascii") for f in fields) + raw_name)
    out.extend(bytes(-len(out) % 4))
    out.extend(data)
    out.extend(bytes(-len(out) % 4))
    return bytes(out)


def rewrite_ohos_cpio(
    original_cpio: bytes,
    init_binary: bytes,
    fstab: bytes = DEFAULT_FSTAB_REQUIRED,
    extra_files: dict[str, tuple[int, bytes]] | None = None,
) -> bytes:
    """Replace /init and etc/fstab.required (and add optional files) in an OHOS newc CPIO ramdisk."""
    result = bytearray()
    updated = set()
    pos = 0
    replacements = {
        "init": (stat.S_IFREG | 0o755, init_binary),
        "etc/fstab.required": (stat.S_IFREG | 0o644, fstab),
    }
    extras = dict(extra_files or {})
    max_ino = 10000
    last_name = None
    while pos + 110 <= len(original_cpio):
        if original_cpio[pos : pos + 6] != b"070701":
            raise ValueError("expected newc (070701) CPIO ramdisk")
        fields = [int(original_cpio[pos + i : pos + i + 8], 16) for i in range(6, 110, 8)]
        if fields[0] > max_ino:
            max_ino = fields[0]
        name_size = fields[11]
        file_size = fields[6]
        name_end = pos + 110 + name_size
        raw_name = original_cpio[pos + 110 : name_end]
        name = raw_name[:-1].decode("utf-8")
        last_name = name
        data_start = align4(name_end)
        data = original_cpio[data_start : data_start + file_size]
        pos = align4(data_start + file_size)

        if name.startswith("lib/firmware"):
            continue
        if name == "TRAILER!!!":
            for extra_name, (extra_mode, extra_data) in extras.items():
                max_ino += 1
                result.extend(make_newc_entry(extra_name, extra_mode, extra_data, max_ino))
        elif name in extras:
            fields[1], data = extras.pop(name)
            fields[4] = 1
            fields[6] = len(data)
        elif name in replacements:
            fields[1], data = replacements[name]
            fields[4] = 1
            fields[6] = len(data)
            updated.add(name)

        result.extend(b"070701" + b"".join(f"{f:08x}".encode("ascii") for f in fields) + raw_name)
        result.extend(bytes(-len(result) % 4))
        result.extend(data)
        result.extend(bytes(-len(result) % 4))
        if name == "TRAILER!!!":
            break

    if updated != set(replacements) or last_name != "TRAILER!!!":
        missing = sorted(set(replacements) - updated)
        raise ValueError(f"incomplete OHOS CPIO archive (missing={missing}, trailer={last_name})")
    return bytes(result)


def compress_lz4_legacy(raw_bytes: bytes, lz4_bin: str | None = None) -> bytes:
    lz4_path = lz4_bin or shutil.which("lz4")
    if not lz4_path:
        raise RuntimeError("lz4 binary required to pack legacy LZ4 payload (magic 02214c18)")
    out = subprocess.check_output([lz4_path, "-l", "-12", "-c"], input=raw_bytes)
    if out[:4] != LZ4_LEGACY_MAGIC:
        raise ValueError("unexpected lz4 output magic")
    return out


def attach_avb_footer_from_stock(new_payload: bytes, stock_full: bytes) -> bytes:
    """Preserve stock partition size, AVB0 vbmeta block, and updated AVBf footer."""
    if len(stock_full) < 64 or stock_full[-64:-60] != b"AVBf":
        return new_payload
    magic, ver_maj, ver_min, _orig_sz, vbmeta_off, vbmeta_sz = struct.unpack_from(
        ">4sIIQQQ", stock_full, len(stock_full) - 64
    )
    if magic != b"AVBf" or vbmeta_off + vbmeta_sz > len(stock_full) - 64:
        raise ValueError("invalid stock AVB footer")
    vbmeta_blob = stock_full[vbmeta_off : vbmeta_off + vbmeta_sz]
    if vbmeta_blob[:4] != b"AVB0":
        raise ValueError("stock AVB footer does not point to AVB0")

    aligned_payload = page_align(len(new_payload))
    if aligned_payload + vbmeta_sz > len(stock_full) - 64:
        raise ValueError("new payload + AVB0 exceeds partition size")

    out = bytearray(len(stock_full))
    out[: len(new_payload)] = new_payload
    out[aligned_payload : aligned_payload + vbmeta_sz] = vbmeta_blob
    struct.pack_into(
        ">4sIIQQQ",
        out,
        len(stock_full) - 64,
        b"AVBf",
        ver_maj,
        ver_min,
        aligned_payload,
        aligned_payload,
        vbmeta_sz,
    )
    return bytes(out)


def pack_boot_pair(
    *,
    stock_boot: Path,
    stock_init_boot: Path,
    kernel_image: Path,
    ohos_ramdisk_gz: Path,
    first_stage_init: Path,
    out_dir: Path,
    extra_cmdline: str = "hardware=tetris default_boot_device=soc/112b0000.ufshci",
    lz4_bin: str | None = None,
    preserve_avb: bool = True,
    erofs_preload: Path | None = None,
) -> tuple[Path, Path]:
    stock_boot_bytes = stock_boot.read_bytes()
    stock_init_bytes = stock_init_boot.read_bytes()
    boot_meta = parse_boot_v4(stock_boot_bytes)
    init_meta = parse_boot_v4(stock_init_bytes)
    if init_meta["ramdisk"][:4] != LZ4_LEGACY_MAGIC:
        raise ValueError("stock init_boot ramdisk is not legacy LZ4")

    kernel_bytes = kernel_image.read_bytes()
    if boot_meta["kernel"][:4] == LZ4_LEGACY_MAGIC and kernel_bytes[:4] != LZ4_LEGACY_MAGIC:
        kernel_bytes = compress_lz4_legacy(kernel_bytes, lz4_bin=lz4_bin)

    cmdline = (boot_meta["cmdline"] + " " + extra_cmdline).strip()
    new_boot = build_boot_v4(kernel=kernel_bytes, os_version=boot_meta["os_version"], cmdline=cmdline)

    extra_files = None
    if erofs_preload is not None:
        extra_files = {"lib64/libtetris_erofs.so": (stat.S_IFREG | 0o755, erofs_preload.read_bytes())}
    cpio = rewrite_ohos_cpio(
        gzip.decompress(ohos_ramdisk_gz.read_bytes()),
        first_stage_init.read_bytes(),
        fstab=DEFAULT_FSTAB_REQUIRED,
        extra_files=extra_files,
    )
    ramdisk_lz4 = compress_lz4_legacy(cpio, lz4_bin=lz4_bin)
    new_init_boot = build_boot_v4(
        ramdisk=ramdisk_lz4,
        os_version=init_meta["os_version"],
        cmdline=init_meta["cmdline"],
    )

    if preserve_avb:
        new_boot = attach_avb_footer_from_stock(new_boot, stock_boot_bytes)
        new_init_boot = attach_avb_footer_from_stock(new_init_boot, stock_init_bytes)

    rb = parse_boot_v4(new_boot)
    ri = parse_boot_v4(new_init_boot)
    if rb["kernel"] != kernel_bytes or rb["cmdline"] != cmdline:
        raise ValueError("boot v4 round-trip mismatch")
    if ri["ramdisk"] != ramdisk_lz4:
        raise ValueError("init_boot v4 round-trip mismatch")

    out_dir.mkdir(parents=True, exist_ok=True)
    boot_out = out_dir / "boot-oh7-tetris.img"
    init_out = out_dir / "init_boot-oh7-tetris.img"
    boot_out.write_bytes(new_boot)
    init_out.write_bytes(new_init_boot)
    return boot_out, init_out


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="cmd", required=True)

    insp = sub.add_parser("inspect", help="Inspect a boot_a.img or init_boot_a.img v4 image")
    insp.add_argument("image", type=Path)

    pack = sub.add_parser("pack", help="Build boot-oh7-tetris.img and init_boot-oh7-tetris.img")
    pack.add_argument("--stock-boot", required=True, type=Path)
    pack.add_argument("--stock-init-boot", required=True, type=Path)
    pack.add_argument("--kernel", required=True, type=Path)
    pack.add_argument("--ohos-ramdisk", required=True, type=Path)
    pack.add_argument("--first-stage", required=True, type=Path)
    pack.add_argument("--out", required=True, type=Path)
    pack.add_argument("--lz4", default=None)
    pack.add_argument("--erofs-preload", type=Path, default=None)

    args = p.parse_args()
    if args.cmd == "inspect":
        meta = parse_boot_v4(args.image.read_bytes())
        print(
            f"v{meta['header_version']} hdr={meta['header_size']} os_version=0x{meta['os_version']:x} "
            f"kernel={len(meta['kernel'])} kernel_magic={meta['kernel'][:4].hex() if meta['kernel'] else 'none'} "
            f"ramdisk={len(meta['ramdisk'])} "
            f"ramdisk_magic={meta['ramdisk'][:4].hex() if meta['ramdisk'] else 'none'}"
        )
        return 0

    boot_out, init_out = pack_boot_pair(
        stock_boot=args.stock_boot,
        stock_init_boot=args.stock_init_boot,
        kernel_image=args.kernel,
        ohos_ramdisk_gz=args.ohos_ramdisk,
        first_stage_init=args.first_stage,
        out_dir=args.out,
        lz4_bin=args.lz4,
        erofs_preload=args.erofs_preload,
    )
    for path in (boot_out, init_out):
        print(hashlib.sha256(path.read_bytes()).hexdigest(), path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
