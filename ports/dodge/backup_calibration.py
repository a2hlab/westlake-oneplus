#!/usr/bin/env python3
"""Read-only SHA-256-verified backup of OnePlus 13 device-unique calibration partitions.

Captures persist, modemst1, modemst2, and fsg (~76 MiB total) into
private/CPH2653-16.0.10.600-b/calibration/ without modifying the phone.
Keep private/ local and out of version control or cloud uploads.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

from capture import DEST, IDENTITY, PROPS, digest, require_target, save

CALIB_PARTITIONS = ("persist", "modemst1", "modemst2", "fsg")
CALIB_DIR = DEST / "calibration"


def run_adb(serial, *args, timeout=120):
    return subprocess.check_output(["adb", "-s", serial, *args], text=True, timeout=timeout).strip()


def su_shell(serial, cmd, timeout=120):
    return run_adb(serial, "shell", "su -c " + shlex.quote(cmd), timeout=timeout)


def verify_device(serial):
    props = run_adb(serial, "shell", "; ".join("getprop " + p for p in PROPS)).splitlines()
    require_target(props)
    if su_shell(serial, "id -u") != "0":
        raise PermissionError("Magisk root is unavailable")


def capture_partition(serial, name, out_dir):
    src_dev = f"/dev/block/by-name/{name}"
    size = int(su_shell(serial, f"blockdev --getsize64 {src_dev}"))
    if size <= 0 or size > 256 * 1024 * 1024:
        raise ValueError(f"Unexpected size for {name}: {size}")
    expected_sha = su_shell(serial, f"sha256sum {src_dev}", timeout=240).split()[0]
    if not re.fullmatch(r"[0-9a-f]{64}", expected_sha):
        raise ValueError(f"Invalid device sha256 for {name}: {expected_sha}")

    dest = out_dir / f"{name}.img"
    if dest.exists():
        if dest.is_symlink() or digest(dest) != (size, expected_sha):
            raise ValueError(f"Existing {dest.name} differs from device; refusing to overwrite")
        return {"partition": name, "bytes": size, "sha256": expected_sha, "status": "already_verified"}

    if shutil.disk_usage(out_dir).free < size + 2 * 1024**3:
        raise ValueError(f"Insufficient local disk space to capture {name}")

    cmd = "su -c " + shlex.quote(f"cat {src_dev}")
    with subprocess.Popen(["adb", "-s", serial, "exec-out", cmd], stdout=subprocess.PIPE) as proc:
        with proc.stdout as stream:
            save(dest, stream, (size, expected_sha))
        if proc.wait(timeout=30):
            raise OSError(f"ADB stream failed for {name}")
    os.chmod(dest, 0o600)
    return {"partition": name, "bytes": size, "sha256": expected_sha, "status": "captured"}


def verify_offline(out_dir=CALIB_DIR):
    receipt_path = out_dir / "calibration-receipt.json"
    receipt = json.loads(receipt_path.read_text())
    records = receipt.get("partitions", [])
    if [r["partition"] for r in records] != list(CALIB_PARTITIONS):
        raise ValueError("Unexpected calibration partition list in receipt")
    for rec in records:
        p = out_dir / f"{rec['partition']}.img"
        actual_size, actual_sha = digest(p)
        if actual_size != rec["bytes"] or actual_sha != rec["sha256"]:
            raise ValueError(f"Checksum mismatch for {p.name}")
    return records


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--serial", help="ADB device serial (e.g. <device-serial>)")
    ap.add_argument("--verify", action="store_true", help="Verify existing calibration backup offline")
    args = ap.parse_args()

    if args.verify:
        records = verify_offline(CALIB_DIR)
        print(f"Verified {len(records)} calibration partitions in {CALIB_DIR}")
        return 0

    if not args.serial:
        raise SystemExit("--serial is required unless --verify is passed")

    verify_device(args.serial)
    CALIB_DIR.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.chmod(CALIB_DIR, 0o700)

    records = []
    sha_lines = []
    for name in CALIB_PARTITIONS:
        rec = capture_partition(args.serial, name, CALIB_DIR)
        records.append(rec)
        sha_lines.append(f"{rec['sha256']}  {name}.img\n")
        print(f"{name}.img {rec['status']} ({rec['bytes']:,} bytes) sha256={rec['sha256'][:16]}...")

    (CALIB_DIR / "SHA256SUMS.raw").write_text("".join(sha_lines))
    os.chmod(CALIB_DIR / "SHA256SUMS.raw", 0o600)
    receipt = {
        "model": IDENTITY[0],
        "soc": IDENTITY[1],
        "build": IDENTITY[2],
        "slot": IDENTITY[3],
        "partitions": records,
    }
    (CALIB_DIR / "calibration-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    os.chmod(CALIB_DIR / "calibration-receipt.json", 0o600)
    verify_offline(CALIB_DIR)
    print(f"OK: {len(records)} calibration partitions captured and verified offline.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
