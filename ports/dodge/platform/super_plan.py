#!/usr/bin/env python3
"""Offline super partition space planner for OnePlus 13 (dodge, CPH2653EEA, slot B).

Computes verified OpenHarmony 7 logical partition budgets inside OnePlus 13's
13,329,498,112-byte super partition without touching the device.
"""
import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from capture import DEST, SUPER_SIZE

KEEP_DRIVER_PARTS = ("odm_b", "vendor_b", "vendor_dlkm_b", "system_dlkm_b")
OHOS_DEFAULTS = {
    "ohroot_b": 2688 * 1024 * 1024,    # ~2.625 GiB (fajita OH 7.0 system.img is 2560 MiB)
    "ohvendor_b": 512 * 1024 * 1024,   # 512 MiB
    "ohdata_b": 1024 * 1024 * 1024,    # 1024 MiB rescue/spare /data
    "ohcompat_b": 384 * 1024 * 1024,   # 384 MiB minimal Android linker/bionic compat extract
}
# Reserve 4 MiB for LP geometry + 3 metadata slots + alignment overhead.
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

    cow_parts = {k: v["bytes"] for k, v in parts.items() if k.endswith("-cow")}
    cow_bytes = sum(cow_parts.values())

    keep_drivers = {}
    for name in KEEP_DRIVER_PARTS:
        if name not in parts:
            raise ValueError(f"Required driver partition missing from lpdump: {name}")
        keep_drivers[name] = parts[name]["bytes"]
    keep_driver_bytes = sum(keep_drivers.values())

    ohos_total = sum(OHOS_DEFAULTS.values())
    ohos_only_remaining = usable - keep_driver_bytes - ohos_total
    if ohos_only_remaining < 0:
        raise ValueError("OHOS-primary layout does not fit inside super")

    # Dual-boot budget: reclaim idle VAB -cow partitions plus OxygenOS OEM app partitions
    # (my_stock_b, my_product_b) only if needed. Report exact cow-only vs oem-reclaim headroom.
    cow_only_delta = (free_now + cow_bytes) - ohos_total
    oem_reclaim_candidates = {
        k: parts[k]["bytes"]
        for k in ("my_stock_b", "my_product_b", "my_region_b")
        if k in parts
    }
    return {
        "super_bytes": super_size,
        "usable_bytes": usable,
        "currently_allocated_bytes": total_allocated,
        "currently_free_bytes": free_now,
        "idle_cow_partitions": cow_parts,
        "idle_cow_total_bytes": cow_bytes,
        "preserved_driver_partitions": keep_drivers,
        "preserved_driver_total_bytes": keep_driver_bytes,
        "ohos_target_partitions": OHOS_DEFAULTS,
        "ohos_target_total_bytes": ohos_total,
        "cow_only_headroom_bytes": cow_only_delta,
        "ohos_primary_headroom_bytes": ohos_only_remaining,
        "oem_reclaim_candidates": oem_reclaim_candidates,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--lpdump", type=Path, default=DEST / "lpdump-1.txt")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    parts = parse_lpdump_sizes(args.lpdump.read_text())
    plan = build_plan(parts)
    if args.json:
        print(json.dumps(plan, indent=2))
        return 0

    mib = 1024 * 1024
    print(f"Super capacity:         {plan['super_bytes']/mib:8.1f} MiB (usable {plan['usable_bytes']/mib:.1f} MiB)")
    print(f"Currently allocated:    {plan['currently_allocated_bytes']/mib:8.1f} MiB (free {plan['currently_free_bytes']/mib:.1f} MiB)")
    print(f"Idle VAB -cow space:    {plan['idle_cow_total_bytes']/mib:8.1f} MiB ({len(plan['idle_cow_partitions'])} partitions)")
    print(f"Preserved stock drivers:{plan['preserved_driver_total_bytes']/mib:8.1f} MiB ({', '.join(KEEP_DRIVER_PARTS)})")
    print(f"OHOS 7 target set:      {plan['ohos_target_total_bytes']/mib:8.1f} MiB ({', '.join(OHOS_DEFAULTS)})")
    print(f"Headroom (COW-only):    {plan['cow_only_headroom_bytes']/mib:+8.1f} MiB")
    print(f"Headroom (OHOS-primary):{plan['ohos_primary_headroom_bytes']/mib:+8.1f} MiB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
