# Recovery & Slot Safety Record — OnePlus 15 (`infiniti`, `CPH2747`, slot A)

## Slot Safety Rules (CRITICAL)

- **Active slot:** **Slot A (`_a`)** (`slot0_bootable=1`, `slot0_ok=1`).
- **Inactive slot:** **Slot B (`_b`) is unbootable** (`slot1_bootable=0`, `slot1_ok=0`).
- **NEVER switch active slot to B** (`fastboot set_active b` is forbidden).
- **NEVER modify or delete** Android slot A logical partitions (`system_a`, `system_ext_a`, `product_a`, `my_*_a`, `vendor_a`, `odm_a`, `system_dlkm_a`, `vendor_dlkm_a`), `vendor_boot_a`, `recovery_a`, `dtbo_a`, `vbmeta*`, `userdata`, `persist`, `modemst1`, `modemst2`, `fsg`, `fsc`, or `mdm1oemnvbktmp`.
- Because `super` (18.91 GiB) has ~6.88 GiB of free space with Android slot A untouched, OpenHarmony (`ohroot_a`, `ohvendor_a`, `ohdata_a`) fits cleanly without deleting any Android partition.

## Entering `fastbootd` (Userspace Fastboot)

Because OpenHarmony's `init_boot-oh7-infiniti.img` replaces Android's first-stage init, entering `fastbootd` (`fastboot reboot fastboot`) requires stock `init_boot_a.img` (or `stock_init_boot_a.img`) flashed temporarily into `init_boot_a` from bootloader fastboot first. After finishing `fastbootd` operations, return to bootloader (`fastboot reboot bootloader`) and restore `init_boot-oh7-infiniti.img` before booting OpenHarmony.

## Returning to Stock Android 16

From bootloader fastboot (`is-userspace: no`, `current-slot: a`):

```sh
fastboot flash boot_a <backup>/boot_a.img
fastboot flash init_boot_a <backup>/init_boot_a.img
fastboot reboot
```

- `init_boot_a.img` preserves Magisk 31.1 root; `stock_init_boot_a.img` (extracted from Magisk's backup) restores unpatched stock `init_boot_a`.
- Local verified backups (54 boot/firmware/DT/config files, 7 calibration partitions, and chunked SHA-256-verified `super`) live privately outside version control under `oneplus15-ohos/private/CPH2747-16.0.10.601-a/`.
