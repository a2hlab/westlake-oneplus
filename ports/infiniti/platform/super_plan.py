#!/usr/bin/env python3
"""Offline super partition space planner for OnePlus 15 (infiniti, CPH2747, slot A).

Computes verified OpenHarmony 7 logical partition budgets inside OnePlus 15's
18,907,922,432-byte super partition without touching the device.
"""
import argparse
import json
import re
from pathlib import Path

SUPER_SIZE = 18907922432
KEEP_DRIVER_PARTS = ("system_a", "odm_a", "vendor_a", "vendor_dlkm_a", "system_dlkm_a")
OHOS_DEFAULTS = {
    "ohroot_a": 2688 * 1024 * 1024,    # ~2.625 GiB (fajita OH 7.0 system.img is ~2560 MiB)
    "ohvendor_a": 512 * 1024 * 1024,   # 512 MiB
    "ohdata_a": 2048 * 1024 * 1024,    # 2048 MiB persistent /data
}
METADATA_RESERVE = 4 * 1024 * 1024


def parse_lpdump_sizes(lpdump_text: str) -> dict[str, dict]:
    cur = None
    parts: dict[str, dict] = {}
    for raw in lpdump_text.splitlines():
        s = raw.strip()
        if s.startswith("Name: "):
            cur = s[6:]
            parts.setdefault(cur, {"bytes": 0, "extents": 0, "group": None})
        elif cur and s.startswith("Group: "):
            parts[cur]["group"] = s[7:]
        elif cur and " .. " in s and "linear super" in s:
            m = re.match(r"(\d+) \.\. (\d+) linear super (\d+)", s)
            if m:
                first, last, _ = map(int, m.groups())
                parts[cur]["bytes"] += (last - first + 1) * 512
                parts[cur]["extents"] += 1
    return {k: v for k, v in parts.items() if v["bytes"] > 0}


def build_plan(parts: dict[str, dict], super_size: int = SUPER_SIZE) -> dict:
    usable = super_size - METADATA_RESERVE
    total_allocated = sum(v["bytes"] for v in parts.values())
    free_now = max(0, usable - total_allocated)

    keep_drivers = {}
    for name in KEEP_DRIVER_PARTS:
        if name not in parts:
            raise ValueError(f"Required driver partition missing from lpdump: {name}")
        keep_drivers[name] = parts[name]["bytes"]

    ohos_total = sum(OHOS_DEFAULTS.values())
    headroom_dualboot = free_now - ohos_total
    if headroom_dualboot < 0:
        raise ValueError("OHOS dual-boot layout does not fit in free super space")

    return {
        "super_bytes": super_size,
        "usable_bytes": usable,
        "currently_allocated_bytes": total_allocated,
        "currently_free_bytes": free_now,
        "preserved_driver_partitions": keep_drivers,
        "preserved_driver_total_bytes": sum(keep_drivers.values()),
        "ohos_target_partitions": OHOS_DEFAULTS,
        "ohos_target_total_bytes": ohos_total,
        "dualboot_headroom_bytes": headroom_dualboot,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--lpdump", required=True, type=Path)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    parts = parse_lpdump_sizes(args.lpdump.read_text())
    plan = build_plan(parts)
    if args.json:
        print(json.dumps(plan, indent=2))
        return 0

    mib = 1024 * 1024
    print(f"Super capacity:          {plan['super_bytes']/mib:8.1f} MiB (usable {plan['usable_bytes']/mib:.1f} MiB)")
    print(f"Android slot A allocated:{plan['currently_allocated_bytes']/mib:8.1f} MiB (free {plan['currently_free_bytes']/mib:.1f} MiB)")
    print(f"OHOS 7 target set:       {plan['ohos_target_total_bytes']/mib:8.1f} MiB ({', '.join(OHOS_DEFAULTS)})")
    print(f"Dual-boot headroom:      {plan['dualboot_headroom_bytes']/mib:+8.1f} MiB (ZERO Android partitions touched!)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
