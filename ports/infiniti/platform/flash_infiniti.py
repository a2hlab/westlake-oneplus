#!/usr/bin/env python3
"""Safety-checked OpenHarmony 7 flasher for OnePlus 15 (CPH2747 / infiniti / slot A).

Because OnePlus 15's 18.91 GB super partition has ~6.88 GiB free with Android slot A
fully intact, NO Android logical partitions are deleted or shrunk. We only create and
flash three OpenHarmony logical partitions in the free super space:
  - ohroot_a   (~2560 MiB) <- system-infiniti.img
  - ohvendor_a (~512 MiB)  <- vendor-infiniti.img
  - ohdata_a   (~2048 MiB) <- ohdata-infiniti.img

Slot safety: On CPH2747 with slot B unbootable, NEVER switch active slot to B, and
never touch Android slot A logical partitions, recovery_a, vendor_boot_a, dtbo_a,
vbmeta*, userdata, persist, modemst1/2, fsg, fsc, or mdm1oemnvbktmp.
"""
import argparse
import hashlib
import subprocess
from pathlib import Path

PROTECTED_PARTS = frozenset(
    {
        "system_a",
        "system_ext_a",
        "product_a",
        "my_product_a",
        "my_stock_a",
        "my_region_a",
        "my_preload_a",
        "odm_a",
        "vendor_a",
        "vendor_dlkm_a",
        "system_dlkm_a",
        "persist",
        "modemst1",
        "modemst2",
        "fsg",
        "fsc",
        "mdm1oemnvbktmp",
        "recovery_a",
        "vendor_boot_a",
        "dtbo_a",
        "vbmeta_a",
        "vbmeta_system_a",
        "vbmeta_vendor_a",
        "userdata",
    }
)

SUPER_IMAGES = (
    ("ohroot_a", "system-infiniti.img"),
    ("ohvendor_a", "vendor-infiniti.img"),
    ("ohdata_a", "ohdata-infiniti.img"),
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
    for fname in ("boot-oh7-infiniti.img", "init_boot-oh7-infiniti.img"):
        p = images_dir / fname
        if not p.is_file():
            raise FileNotFoundError(f"missing boot image: {p}")
        paths[fname] = p
    for fname in ("boot_a.img", "init_boot_a.img"):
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
    plan: list[tuple[list[str], bool]] = []
    for part, _ in SUPER_IMAGES:
        if part in PROTECTED_PARTS:
            raise ValueError(f"refusing to touch protected partition {part}")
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
            fastboot_cmd(serial, "set_active", "a"),
            fastboot_cmd(serial, "flash", "init_boot_a", str(paths["init_boot-oh7-infiniti.img"])),
            fastboot_cmd(serial, "boot", str(paths["boot-oh7-infiniti.img"])),
        ]
    return [
        fastboot_cmd(serial, "set_active", "a"),
        fastboot_cmd(serial, "flash", "boot_a", str(paths["boot-oh7-infiniti.img"])),
        fastboot_cmd(serial, "flash", "init_boot_a", str(paths["init_boot-oh7-infiniti.img"])),
        fastboot_cmd(serial, "reboot"),
    ]


def build_restore_boot_plan(serial: str, paths: dict[str, Path]) -> list[list[str]]:
    return [
        fastboot_cmd(serial, "flash", "boot_a", str(paths["stock:boot_a.img"])),
        fastboot_cmd(serial, "flash", "init_boot_a", str(paths["stock:init_boot_a.img"])),
        fastboot_cmd(serial, "reboot"),
    ]


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--serial", required=True)
    p.add_argument("--images", required=True, type=Path)
    p.add_argument("--backup", required=True, type=Path)
    p.add_argument("--phase", choices=("super", "boot", "restore-boot"), default="super")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--ram-boot", action="store_true", help="Keep stock boot_a untouched; RAM-boot OHOS kernel")
    mode.add_argument("--flash-boot", action="store_true", help="Flash both boot_a and init_boot_a")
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
            raise SystemExit("ERROR: --phase super requires fastbootd (is-userspace=yes).")
        if fastboot_getvar(args.serial, "current-slot") != "a":
            raise SystemExit("ERROR: expected current-slot=a")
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
            raise SystemExit("ERROR: --phase boot requires bootloader fastboot (is-userspace=no).")
        if fastboot_getvar(args.serial, "current-slot") != "a":
            raise SystemExit("ERROR: expected current-slot=a")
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
