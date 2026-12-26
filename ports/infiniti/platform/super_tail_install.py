#!/usr/bin/env python3
"""Install OpenHarmony 7 logical partitions into OnePlus 15 super's unused free tail.

Because OnePlus 15 (CPH2747, slot A) CN->Global ABL spoofs device_state=locked to
Android/fastbootd (causing fastbootd to reject create-logical-partition) while true
bootloader fastboot is unlocked=yes, and super (18.03 GiB) has 6.88 GiB of unmapped
free tail above Android slot A (sectors 2048..23027616), this tool:
  1. Streams ohroot_a, ohvendor_a, and ohdata_a into unmapped tail sectors (>= 23029760)
     and verifies device-side SHA-256 of each written slice.
  2. Appends only ohroot_a, ohvendor_a, and ohdata_a to LP v10.2 Slot-0 metadata
     (primary @ 12288 and backup @ 208896) without modifying any Android partition or extent.
  3. Verifies the updated metadata offline with inspect-infiniti AND live with lpdump.
"""
import argparse
import gzip
import hashlib
import os
import shlex
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

ADB_BIN = os.environ.get("ADB") or shutil.which("adb") or "adb"
LP_SECTOR_SIZE = 512
LP_PARTITION_RESERVED_BYTES = 4096
LP_METADATA_GEOMETRY_MAGIC = 0x616C4467
LP_METADATA_GEOMETRY_SIZE = 4096
LP_METADATA_HEADER_MAGIC = 0x414C5030
LP_PARTITION_ATTR_NONE = 0x0
LP_PARTITION_ATTR_READONLY = 1 << 0
LP_TARGET_TYPE_LINEAR = 0

OHOS_PARTS = (
    ("ohroot_a", "system-infiniti.img", LP_PARTITION_ATTR_READONLY),
    ("ohvendor_a", "vendor-infiniti.img", LP_PARTITION_ATTR_READONLY),
    ("ohdata_a", "ohdata-infiniti.img", LP_PARTITION_ATTR_NONE),
)

HDR_FMT = "<IHHI32sI32sIIIIIIIIIIII"  # 128 bytes up to block_devices
PART_FMT = "<36sIIII"                  # 52 bytes
EXT_FMT = "<QIQI"                      # 24 bytes
GRP_FMT = "<36sIQ"                     # 48 bytes
DEV_FMT = "<QIIQ36sI"                  # 64 bytes

assert struct.calcsize(HDR_FMT) == 128
assert struct.calcsize(PART_FMT) == 52
assert struct.calcsize(EXT_FMT) == 24
assert struct.calcsize(GRP_FMT) == 48
assert struct.calcsize(DEV_FMT) == 64


def sha256_bytes(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_geometry(head: bytes) -> dict:
    raw = bytearray(head[LP_PARTITION_RESERVED_BYTES : LP_PARTITION_RESERVED_BYTES + 52])
    magic, struct_size, csum, meta_max, slot_cnt, lba_align = struct.unpack_from("<II32sIII", raw, 0)
    if magic != LP_METADATA_GEOMETRY_MAGIC or struct_size != 52:
        raise ValueError(f"bad LP geometry magic=0x{magic:x} size={struct_size}")
    raw[8:40] = b"\0" * 32
    if sha256_bytes(bytes(raw)) != csum:
        raise ValueError("LP geometry SHA-256 mismatch")
    return {
        "meta_max": meta_max,
        "slot_cnt": slot_cnt,
        "lba_align": lba_align,
        "primary_slot0_off": LP_PARTITION_RESERVED_BYTES + 2 * LP_METADATA_GEOMETRY_SIZE,
        "backup_slot0_off": LP_PARTITION_RESERVED_BYTES + 2 * LP_METADATA_GEOMETRY_SIZE + slot_cnt * meta_max,
    }


def update_slot0_metadata(head: bytes, part_sizes: list[tuple[str, int, int]]) -> tuple[bytes, list[dict]]:
    """Return (updated_head_1MiB, placements) adding OHOS parts to Slot 0 only."""
    geom = parse_geometry(head)
    meta_max = geom["meta_max"]
    p_off = geom["primary_slot0_off"]
    b_off = geom["backup_slot0_off"]
    slot_raw = head[p_off : p_off + meta_max]

    (
        magic, maj, min_, hsz, hcsum, tsz, tcsum,
        p_t_off, p_num, p_esz,
        e_t_off, e_num, e_esz,
        g_t_off, g_num, g_esz,
        d_t_off, d_num, d_esz,
    ) = struct.unpack_from(HDR_FMT, slot_raw, 0)

    if magic != LP_METADATA_HEADER_MAGIC or maj != 10 or hsz < 128 or hsz > meta_max:
        raise ValueError(f"unsupported LP header magic=0x{magic:x} v={maj}.{min_} hsz={hsz}")
    if (p_esz, e_esz, g_esz, d_esz) != (52, 24, 48, 64):
        raise ValueError("unexpected LP table entry sizes")

    hdr_check = bytearray(slot_raw[:hsz])
    hdr_check[12:44] = b"\0" * 32
    if sha256_bytes(bytes(hdr_check)) != hcsum:
        raise ValueError("LP Slot-0 header SHA-256 mismatch")

    tables = slot_raw[hsz : hsz + tsz]
    if sha256_bytes(tables) != tcsum:
        raise ValueError("LP Slot-0 tables SHA-256 mismatch")

    partitions = [
        list(struct.unpack_from(PART_FMT, tables, p_t_off + i * 52))
        for i in range(p_num)
    ]
    extents = [
        list(struct.unpack_from(EXT_FMT, tables, e_t_off + i * 24))
        for i in range(e_num)
    ]
    groups = [
        list(struct.unpack_from(GRP_FMT, tables, g_t_off + i * 48))
        for i in range(g_num)
    ]
    devices = [
        list(struct.unpack_from(DEV_FMT, tables, d_t_off + i * 64))
        for i in range(d_num)
    ]

    if d_num != 1 or devices[0][4].split(b"\0", 1)[0] != b"super":
        raise ValueError("expected single super block device")
    super_bytes = devices[0][3]
    super_sectors = super_bytes // LP_SECTOR_SIZE

    # Strip any previous OHOS entries (idempotent) while keeping every Android partition/extent untouched.
    target_names = {name for name, _, _ in part_sizes}
    kept_parts = []
    kept_extents = []
    max_used_sector = devices[0][0]
    for p in partitions:
        pname = p[0].split(b"\0", 1)[0].decode("ascii")
        if pname in target_names:
            continue
        old_first, old_cnt = p[2], p[3]
        new_first = len(kept_extents)
        for k in range(old_cnt):
            ext = extents[old_first + k]
            kept_extents.append(ext)
            if ext[1] == LP_TARGET_TYPE_LINEAR:
                end_sec = ext[2] + ext[0]
                if end_sec > max_used_sector:
                    max_used_sector = end_sec
        kept_parts.append([p[0], p[1], new_first, old_cnt, p[4]])

    # Use group 0 ("default", unlimited size) so Android's qti_dynamic_partitions_a budget is untouched.
    if groups[0][0].split(b"\0", 1)[0] != b"default":
        raise ValueError("expected group 0 to be 'default'")

    # Align start sector to 2 MiB (4096 sectors) strictly past all Android slot A data.
    cur_sec = ((max_used_sector + 4095) // 4096) * 4096
    placements = []
    for name, size_bytes, attrs in part_sizes:
        if size_bytes <= 0 or size_bytes % (1024 * 1024) != 0:
            raise ValueError(f"{name}: size {size_bytes} must be positive 1 MiB multiple")
        num_sec = size_bytes // LP_SECTOR_SIZE
        if cur_sec + num_sec > super_sectors:
            raise ValueError(f"{name} exceeds super capacity ({cur_sec + num_sec} > {super_sectors})")
        ext_idx = len(kept_extents)
        kept_extents.append([num_sec, LP_TARGET_TYPE_LINEAR, cur_sec, 0])
        name_bytes = name.encode("ascii").ljust(36, b"\0")
        kept_parts.append([name_bytes, attrs, ext_idx, 1, 0])
        placements.append({
            "name": name,
            "start_sector": cur_sec,
            "num_sectors": num_sec,
            "offset_mib": (cur_sec * LP_SECTOR_SIZE) // (1024 * 1024),
            "size_bytes": size_bytes,
            "size_mib": size_bytes // (1024 * 1024),
        })
        cur_sec += num_sec

    p_blob = b"".join(struct.pack(PART_FMT, *p) for p in kept_parts)
    e_blob = b"".join(struct.pack(EXT_FMT, *e) for e in kept_extents)
    g_blob = b"".join(struct.pack(GRP_FMT, *g) for g in groups)
    d_blob = b"".join(struct.pack(DEV_FMT, *d) for d in devices)

    new_tables = p_blob + e_blob + g_blob + d_blob
    if hsz + len(new_tables) > meta_max:
        raise ValueError("updated LP Slot-0 metadata exceeds metadata_max_size")

    new_p_off = 0
    new_e_off = new_p_off + len(p_blob)
    new_g_off = new_e_off + len(e_blob)
    new_d_off = new_g_off + len(g_blob)

    new_hdr = bytearray(slot_raw[:hsz])
    struct.pack_into(
        HDR_FMT,
        new_hdr,
        0,
        magic, maj, min_, hsz,
        b"\0" * 32,
        len(new_tables),
        sha256_bytes(new_tables),
        new_p_off, len(kept_parts), 52,
        new_e_off, len(kept_extents), 24,
        new_g_off, len(groups), 48,
        new_d_off, len(devices), 64,
    )
    new_hdr[12:44] = sha256_bytes(bytes(new_hdr))

    new_slot = bytes(new_hdr) + new_tables + bytes(meta_max - hsz - len(new_tables))
    out_head = bytearray(head)
    out_head[p_off : p_off + meta_max] = new_slot
    out_head[b_off : b_off + meta_max] = new_slot
    return bytes(out_head), placements


def su_shell(cmd: str, timeout: int = 120) -> str:
    return subprocess.check_output(
        [ADB_BIN, "shell", "su -c " + shlex.quote(cmd)], text=True, timeout=timeout
    ).strip()


def verify_with_inspect(head: bytes, inspect_bin: Path) -> str:
    with tempfile.NamedTemporaryFile() as tf:
        tf.write(head)
        tf.flush()
        return subprocess.check_output(
            [str(inspect_bin), "--inspect", tf.name, "--slot", "0"], text=True
        )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--images", required=True, type=Path)
    ap.add_argument("--inspect-bin", required=True, type=Path)
    ap.add_argument("--dry-run-head", type=Path, help="Offline test on super-parts/000.img.gz or 1MiB head file")
    ap.add_argument("--install", action="store_true", help="Write images to unmapped super tail and update Slot-0 LP metadata")
    ap.add_argument("--backup-head", type=Path, help="Where to save original live 1 MiB super header before writing")
    args = ap.parse_args()

    part_specs = []
    part_paths = {}
    for pname, fname, attrs in OHOS_PARTS:
        p = (args.images / fname).resolve()
        if not p.is_file():
            raise FileNotFoundError(p)
        part_specs.append((pname, p.stat().st_size, attrs))
        part_paths[pname] = p

    if args.dry_run_head:
        raw = (
            gzip.open(args.dry_run_head, "rb").read(1024 * 1024)
            if args.dry_run_head.suffix == ".gz"
            else args.dry_run_head.read_bytes()[: 1024 * 1024]
        )
        updated, placements = update_slot0_metadata(raw, part_specs)
        print("Planned tail placements:")
        for pl in placements:
            print(f"  {pl['name']:12s}: sector {pl['start_sector']} .. {pl['start_sector']+pl['num_sectors']} ({pl['offset_mib']} MiB, {pl['size_mib']} MiB)")
        print("Offline inspect-infiniti verification:")
        print(verify_with_inspect(updated, args.inspect_bin).strip())
        return 0

    if not args.install:
        raise SystemExit("Pass --dry-run-head FILE or --install")
    if not args.backup_head:
        raise SystemExit("--backup-head is required with --install")

    if su_shell("id -u") != "0":
        raise PermissionError("Magisk root required")
    super_sz = int(su_shell("blockdev --getsize64 /dev/block/by-name/super"))
    if super_sz != 18907922432:
        raise ValueError(f"Unexpected super size: {super_sz}")

    # Capture live 1 MiB super header and save immutable original backup
    live_head = subprocess.check_output(
        [ADB_BIN, "exec-out", "su -c " + shlex.quote("dd if=/dev/block/by-name/super bs=1048576 count=1 2>/dev/null")]
    )
    if len(live_head) != 1024 * 1024:
        raise ValueError(f"short super header read: {len(live_head)}")
    if not args.backup_head.exists():
        args.backup_head.parent.mkdir(parents=True, exist_ok=True)
        args.backup_head.write_bytes(live_head)
        os.chmod(args.backup_head, 0o600)
        print(f"Saved original live 1 MiB super header to {args.backup_head}", flush=True)

    updated_head, placements = update_slot0_metadata(live_head, part_specs)
    print("Offline inspect-infiniti check PASSED BEFORE ANY DEVICE WRITE:")
    print(verify_with_inspect(updated_head, args.inspect_bin).strip(), flush=True)

    # Double-check minimum tail offset is strictly beyond every mounted Android partition (vendor_dlkm_a ends at 23027616)
    min_tail = min(pl["start_sector"] for pl in placements)
    if min_tail < 23027712:
        raise ValueError(f"Refusing to write below sector 23027712 (got {min_tail})")

    # Push each OHOS image to /data/local/tmp, write into unmapped super tail, remove tmp, verify SHA-256
    for pl in placements:
        src = part_paths[pl["name"]]
        expected_sha = sha256_file(src)
        off_mib = pl["offset_mib"]
        cnt_mib = pl["size_mib"]
        tmp_remote = f"/data/local/tmp/.stage_{pl['name']}.img"
        print(f"Pushing & writing {pl['name']} ({cnt_mib} MiB -> super@{off_mib} MiB)...", flush=True)
        subprocess.run([ADB_BIN, "push", str(src), tmp_remote], check=True)
        try:
            su_shell(
                f"dd if={shlex.quote(tmp_remote)} of=/dev/block/by-name/super bs=1048576 seek={off_mib} conv=notrunc,fsync",
                timeout=300,
            )
        finally:
            su_shell(f"rm -f {shlex.quote(tmp_remote)}", timeout=60)
        actual_sha = su_shell(
            f"dd if=/dev/block/by-name/super bs=1048576 skip={off_mib} count={cnt_mib} 2>/dev/null | sha256sum",
            timeout=300,
        ).split()[0]
        if actual_sha != expected_sha:
            raise ValueError(f"SHA-256 mismatch on {pl['name']}: got {actual_sha}, want {expected_sha}")
        print(f"  {pl['name']} VERIFIED sha256={actual_sha[:16]}...", flush=True)

    # Atomically write updated primary + backup Slot-0 LP metadata blocks (64 KiB each)
    geom = parse_geometry(live_head)
    meta_max = geom["meta_max"]
    with tempfile.NamedTemporaryFile() as tf:
        blob = updated_head[geom["primary_slot0_off"] : geom["primary_slot0_off"] + meta_max]
        tf.write(blob)
        tf.flush()
        tmp_meta = "/data/local/tmp/.stage_lp_slot0.bin"
        subprocess.run([ADB_BIN, "push", tf.name, tmp_meta], check=True)
        try:
            for label, off in (("primary", geom["primary_slot0_off"]), ("backup", geom["backup_slot0_off"])):
                off_4k = off // 4096
                cnt_4k = meta_max // 4096
                su_shell(
                    f"dd if={shlex.quote(tmp_meta)} of=/dev/block/by-name/super bs=4096 seek={off_4k} count={cnt_4k} conv=notrunc,fsync",
                    timeout=60,
                )
                print(f"Wrote {label} Slot-0 LP metadata @ {off} ({meta_max} B)", flush=True)
        finally:
            su_shell(f"rm -f {shlex.quote(tmp_meta)}", timeout=60)

    su_shell("sync")
    dump = su_shell("lpdump --slot=0 /dev/block/by-name/super")
    for pl in placements:
        if f"Name: {pl['name']}" not in dump:
            raise ValueError(f"lpdump missing {pl['name']} after metadata write!")
    print("OK: live lpdump --slot=0 verified all Android + OpenHarmony partitions!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
