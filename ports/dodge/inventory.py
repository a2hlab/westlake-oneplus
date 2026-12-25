"""Read a small OnePlus 13 inventory on Android. No root, reboot, or device writes."""
import argparse
import json
import re
import subprocess
import sys


MODELS = {"CPH2649", "CPH2653", "CPH2655", "PJZ110"}
PARTITION = re.compile(
    r"(?:boot|init_boot|vendor_boot|vendor_kernel_boot|dtbo|recovery|vbmeta(?:_system|_vendor)?"
    r"|super|system|system_ext|vendor|product|odm|vendor_dlkm|odm_dlkm|system_dlkm|metadata"
    r"|userdata|persist|misc)(?:_[ab])?"
)


class Stop(Exception):
    pass


def select(listing, transport_id=None):
    rows = [line.split() for line in listing.splitlines()
            if line.strip() and not line.startswith(("List of devices", "*"))]
    if not rows:
        raise Stop("No ADB device. Connect the OnePlus 13 and authorize USB debugging.")
    if transport_id is None and len(rows) != 1:
        raise Stop("Multiple ADB devices. Select the OnePlus 13 with --transport-id.")
    result = []
    for row in rows:
        if len(row) < 3 or row[1] != "device":
            continue
        for field in row[2:]:
            match = re.fullmatch(r"transport_id:(\d+)", field)
            if match and (transport_id is None or str(transport_id) == match[1]):
                result.append(match[1])
    if len(result) != 1:
        raise Stop("No matching authorized transport. Check adb devices -l.")
    return result[0]


def collect(read):
    info = {k: read("getprop", k) for k in
            ("ro.product.manufacturer", "ro.product.model", "ro.soc.model")}
    model, soc = info["ro.product.model"], info["ro.soc.model"]
    if (info["ro.product.manufacturer"] or "").lower() != "oneplus" or model not in MODELS:
        raise Stop("Unrecognized OnePlus 13 model. Check the device and its regional SKU.")
    if soc and not re.fullmatch(r"SM8750(?:[-_].*)?", soc, re.I):
        raise Stop("The reported SoC does not match SM8750. Check the device identity.")
    for key in (
        "ro.product.device", "ro.product.name", "ro.board.platform", "ro.product.cpu.abi",
        "ro.build.display.id", "ro.build.version.incremental", "ro.build.version.release",
        "ro.build.version.security_patch", "ro.product.first_api_level", "ro.boot.slot_suffix",
        "ro.boot.flash.locked", "ro.boot.verifiedbootstate", "ro.virtual_ab.enabled",
        "ro.boot.dynamic_partitions", "ro.boot.boot_devices", "ro.build.ab_update",
    ):
        info[key] = read("getprop", key)
    info["kernel"] = read("uname", "-r")
    info["machine"] = read("uname", "-m")
    page = read("getconf", "PAGE_SIZE")
    info["page_bytes"] = int(page) if page and page.isdigit() else None
    info["display"] = read("wm", "size")
    info["density"] = read("wm", "density")
    names = read("ls", "-1", "/dev/block/by-name")
    info["visible_partitions"] = sorted(n for n in (names or "").splitlines()
                                        if PARTITION.fullmatch(n)) or None
    info["visible_gpu_nodes"] = [p for p in ("/dev/kgsl-3d0", "/dev/dri/card0", "/dev/dri/renderD128")
                                 if read("ls", "-1", p) == p] or None
    return info


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--transport-id", type=int, help="transport_id from adb devices -l")
    args = parser.parse_args()
    try:
        listing = subprocess.check_output(["adb", "devices", "-l"], text=True, timeout=12)
        target = select(listing, args.transport_id)

        def read(*command):
            res = subprocess.run(["adb", "-t", target, "shell", *command],
                                 capture_output=True, text=True, timeout=8)
            if res.returncode and "adb:" in res.stderr:
                raise Stop("ADB connection lost. Discarding the partial inventory.")
            if res.returncode:
                return None
            return res.stdout.strip() or None

        info = collect(read)
        if read("getprop", "ro.product.model") != info["ro.product.model"]:
            raise Stop("Could not recheck the selected phone. Discarding the inventory.")
        print(json.dumps(info, indent=2))
        return 0
    except (OSError, subprocess.SubprocessError, Stop) as error:
        print(f"Inventory stopped. {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
