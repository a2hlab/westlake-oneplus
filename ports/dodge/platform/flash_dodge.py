#!/usr/bin/env python3
"""Safety-checked OpenHarmony 7 flasher for OnePlus 13 (CPH2653EEA / dodge / slot B).

Preserves stock driver partitions (odm_b, vendor_b, vendor_dlkm_b, system_dlkm_b),
recovery_b (fastbootd), vendor_boot_b, dtbo_b, vbmeta*, userdata, persist, and modemst*.

Frees space inside super by deleting the 5 idle VAB *-cow partitions (2711.3 MiB) and
my_stock_b (2534.0 MiB) = 5245.3 MiB total, then creates and flashes:
  - ohroot_b   (2560 MiB) <- system-dodge.img
  - ohvendor_b ( 200 MiB) <- vendor-dodge.img
  - ohdata_b   (1024 MiB) <- ohdata-dodge.img

Usage:
  # Preview all commands and verify local SHA-256 digests (no device writes):
  python3 platform/flash_dodge.py --serial SERIAL --images DIR --backup DIR --dry-run

  # Flash super logical partitions (device must be in fastbootd: is-userspace=yes):
  python3 platform/flash_dodge.py --serial SERIAL --images DIR --backup DIR --phase super

  # Flash init_boot_b and RAM-boot boot-oh7-dodge.img (keeps stock boot_b untouched):
  python3 platform/flash_dodge.py --serial SERIAL --images DIR --backup DIR --phase boot --ram-boot

  # Flash both boot_b and init_boot_b and reboot:
  python3 platform/flash_dodge.py --serial SERIAL --images DIR --backup DIR --phase boot --flash-boot

  # Restore stock boot_b and init_boot_b from backup:
  python3 platform/flash_dodge.py --serial SERIAL --images DIR --backup DIR --phase restore-boot
"""
import argparse
import hashlib
import subprocess
import sys
from pathlib import Path

DELETE_LOGICAL_PARTS = (
    "system_ext_b-cow",
    "system_b-cow",
    "my_product_b-cow",
    "vendor_b-cow",
    "product_b-cow",
    "my_stock_b",
)

PROTECTED_PARTS = frozenset(
    {
        "odm_b",
        "vendor_b",
        "vendor_dlkm_b",
        "system_dlkm_b",
        "persist",
        "modemst1",
        "modemst2",
        "fsg",
        "recovery_b",
        "vendor_boot_b",
        "userdata",
    }
)

SUPER_IMAGES = (
    ("ohroot_b", "system-dodge.img"),
    ("ohvendor_b", "vendor-dodge.img"),
    ("ohdata_b", "ohdata-dodge.img"),
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_sha256sums(sums_path: Path) -> dict[str, str]:
    out = {}
    for line in sums_path.read_text().splitlines():
        line = line.strip()
        if not line:
            continue
        digest, name = line.split(None, 1)
        out[name.strip()] = digest.strip()
    return out


def verify_local_images(images_dir: Path, backup_dir: Path) -> dict[str, Path]:
    sums = load_sha256sums(images_dir / "SHA256SUMS")
    paths: dict[str, Path] = {}
    for _, fname in SUPER_IMAGES:
        p = images_dir / fname
        if not p.is_file():
            raise FileNotFoundError(f"missing image: {p}")
        expected = sums.get(fname)
        if not expected:
            raise ValueError(f"{fname} missing from {images_dir / 'SHA256SUMS'}")
        actual = sha256_file(p)
        if actual != expected:
            raise ValueError(f"SHA-256 mismatch for {fname}: got {actual}, expected {expected}")
        paths[fname] = p
    for fname in ("boot-oh7-dodge.img", "init_boot-oh7-dodge.img"):
        p = images_dir / fname
        if not p.is_file():
            raise FileNotFoundError(f"missing boot image: {p}")
        paths[fname] = p
    for fname in ("boot_b.img", "init_boot_b.img"):
        p = backup_dir / fname
        if not p.is_file():
            raise FileNotFoundError(f"missing stock backup image: {p}")
        paths[f"stock:{fname}"] = p
    return paths


def fastboot_cmd(serial: str, *args: str) -> list[str]:
    return ["fastboot", "-s", serial, *args]


def fastboot_getvar(serial: str, var: str) -> str:
    p = subprocess.run(fastboot_cmd(serial, "getvar", var), capture_output=True, text=True)
    for line in (p.stdout + "\n" + p.stderr).splitlines():
        prefix = f"{var}:"
        if line.startswith(prefix):
            return line[len(prefix) :].strip()
    return ""


def build_super_plan(serial: str, paths: dict[str, Path]) -> list[tuple[list[str], bool]]:
    """Return list of (argv, ignore_missing_error) commands for fastbootd super flashing."""
    for name in DELETE_LOGICAL_PARTS:
        if name in PROTECTED_PARTS:
            raise ValueError(f"refusing to delete protected partition {name}")

    plan: list[tuple[list[str], bool]] = []
    # Delete existing OHOS partitions if re-running, plus target freed partitions.
    for part, _ in SUPER_IMAGES:
        plan.append((fastboot_cmd(serial, "delete-logical-partition", part), True))
    for part in DELETE_LOGICAL_PARTS:
        plan.append((fastboot_cmd(serial, "delete-logical-partition", part), True))

    for part, fname in SUPER_IMAGES:
        img = paths[fname]
        size = img.stat().st_size
        plan.append((fastboot_cmd(serial, "create-logical-partition", part, str(size)), False))
        plan.append((fastboot_cmd(serial, "flash", part, str(img)), False))
    return plan


def build_boot_plan(serial: str, paths: dict[str, Path], ram_boot: bool) -> list[list[str]]:
    if ram_boot:
        return [
            fastboot_cmd(serial, "set_active", "b"),
            fastboot_cmd(serial, "flash", "init_boot_b", str(paths["init_boot-oh7-dodge.img"])),
            fastboot_cmd(serial, "boot", str(paths["boot-oh7-dodge.img"])),
        ]
    return [
        fastboot_cmd(serial, "set_active", "b"),
        fastboot_cmd(serial, "flash", "boot_b", str(paths["boot-oh7-dodge.img"])),
        fastboot_cmd(serial, "flash", "init_boot_b", str(paths["init_boot-oh7-dodge.img"])),
        fastboot_cmd(serial, "reboot"),
    ]


def build_restore_boot_plan(serial: str, paths: dict[str, Path]) -> list[list[str]]:
    return [
        fastboot_cmd(serial, "flash", "boot_b", str(paths["stock:boot_b.img"])),
        fastboot_cmd(serial, "flash", "init_boot_b", str(paths["stock:init_boot_b.img"])),
        fastboot_cmd(serial, "reboot"),
    ]


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--serial", required=True)
    p.add_argument("--images", required=True, type=Path)
    p.add_argument("--backup", required=True, type=Path)
    p.add_argument("--phase", choices=("super", "boot", "restore-boot"), default="super")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--ram-boot", action="store_true", help="Keep stock boot_b untouched; RAM-boot OHOS kernel")
    mode.add_argument("--flash-boot", action="store_true", help="Flash both boot_b and init_boot_b")
    p.add_argument("--dry-run", action="store_true", help="Verify images and print commands without executing")
    args = p.parse_args()

    paths = verify_local_images(args.images.resolve(), args.backup.resolve())
    print("Verified local images & stock backups.")

    if args.phase == "super":
        plan = build_super_plan(args.serial, paths)
        if args.dry_run:
            for cmd, ign in plan:
                print((" [optional]" if ign else " [required]"), " ".join(cmd))
            return 0
        if fastboot_getvar(args.serial, "is-userspace") != "yes":
            raise SystemExit("ERROR: --phase super requires fastbootd (is-userspace=yes). Run `fastboot reboot fastboot` first.")
        if fastboot_getvar(args.serial, "current-slot") != "b":
            raise SystemExit("ERROR: expected current-slot=b")
        if fastboot_getvar(args.serial, "unlocked") != "yes":
            raise SystemExit("ERROR: bootloader must be unlocked")
        for cmd, ign in plan:
            print("+", " ".join(cmd))
            r = subprocess.run(cmd, text=True)
            if r.returncode != 0 and not ign:
                raise SystemExit(f"command failed ({r.returncode}): {' '.join(cmd)}")
        return 0

    if args.phase == "boot":
        ram_boot = not args.flash_boot
        cmds = build_boot_plan(args.serial, paths, ram_boot=ram_boot)
        if args.dry_run:
            for cmd in cmds:
                print(" [boot]", " ".join(cmd))
            return 0
        if fastboot_getvar(args.serial, "is-userspace") != "no":
            raise SystemExit("ERROR: --phase boot requires bootloader fastboot (is-userspace=no). Run `fastboot reboot bootloader` first.")
        if fastboot_getvar(args.serial, "product") != "sun":
            raise SystemExit("ERROR: expected bootloader product=sun")
        if fastboot_getvar(args.serial, "current-slot") != "b":
            raise SystemExit("ERROR: expected current-slot=b")
        for cmd in cmds:
            print("+", " ".join(cmd))
            subprocess.run(cmd, check=True)
        return 0

    cmds = build_restore_boot_plan(args.serial, paths)
    if args.dry_run:
        for cmd in cmds:
            print(" [restore]", " ".join(cmd))
        return 0
    if fastboot_getvar(args.serial, "is-userspace") != "no":
        raise SystemExit("ERROR: --phase restore-boot requires bootloader fastboot (is-userspace=no).")
    for cmd in cmds:
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
