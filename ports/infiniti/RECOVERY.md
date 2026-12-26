# Recovery & Slot Safety Record — OnePlus 15 (`infiniti`, `CPH2747`, slot A)

## Slot Safety Rules (CRITICAL)

- **Active slot:** **Slot A (`_a`)** (`slot0_bootable=1`, `slot0_ok=1`).
- **Inactive slot:** **Slot B (`_b`) is unbootable** (`slot1_bootable=0`, `slot1_ok=0`).
- **NEVER switch active slot to B** (`fastboot set_active b` is forbidden).
- **NEVER modify or delete** Android slot A logical partitions (`system_a`, `system_ext_a`, `product_a`, `my_*_a`, `vendor_a`, `odm_a`, `system_dlkm_a`, `vendor_dlkm_a`), `vendor_boot_a`, `recovery_a`, `dtbo_a`, `vbmeta*`, `userdata`, `persist`, `modemst1`, `modemst2`, `fsg`, `fsc`, or `mdm1oemnvbktmp`.
- Because `super` (18.91 GiB) has ~6.88 GiB of free space with Android slot A untouched, OpenHarmony (`ohroot_a`, `ohvendor_a`, `ohdata_a`) fits cleanly without deleting any Android partition.

## Entering True Bootloader Fastboot (`unlocked: yes`)

- Hold **Volume Down + Power** (no Volume Up) during boot, or press **Volume Down** during the 5-second boot prompt (`Press Volume Down key to enter Fastboot mode...`).
- **Important UI quirk on this CN→Global `CPH2747` ABL:** Unlike OnePlus 13's graphical fastboot menu, this bootloader stays on the plain `"Press Volume Down key to enter Fastboot mode..."` text screen while **already active in unlocked Bootloader Fastboot** (`is-userspace: no`, `product: canoe`, `unlocked: yes`, `current-slot: a`). Pressing buttons on that screen won't change the UI, and `fastboot devices` on the host immediately works.

## Note on `fastbootd` (Userspace Fastboot)

Because this unit's CN→Global ABL passes `androidboot.vbmeta.device_state=locked` / `androidboot.verifiedbootstate=green` to Android and recovery, userspace `fastbootd` (`is-userspace: yes`) reports `unlocked: no` and rejects logical partition commands (`Command not available on locked devices`). True Bootloader Fastboot (`is-userspace: no`) reports `unlocked: yes` and accepts flashing `boot_a` / `init_boot_a`.

## Returning to Stock Android 16

From bootloader fastboot (`is-userspace: no`, `current-slot: a`):

```sh
fastboot flash boot_a <backup>/boot_a.img
fastboot flash init_boot_a <backup>/init_boot_a.img
fastboot reboot
```

- `init_boot_a.img` preserves Magisk 31.1 root; `stock_init_boot_a.img` (extracted from Magisk's backup) restores unpatched stock `init_boot_a`.
- Local verified backups (54 boot/firmware/DT/config files, 7 calibration partitions, and chunked SHA-256-verified `super`) live privately outside version control under `oneplus15-ohos/private/CPH2747-16.0.10.601-a/`.

## Zero-Button Round-Trip Switching (OH7 ↔ Rooted Android 16)

Because `boot_a` and `init_boot_a` are unmounted while running either OS, you can switch between OpenHarmony 7 and rooted Android 16 over USB without pressing hardware buttons:

1. From OpenHarmony (`hdc shell`): write `boot_a.img` and rooted `init_boot_a.img` to `/dev/block/by-name/{boot_a,init_boot_a}`, `sync`, and `reboot` into Android 16 (Magisk `su`).
2. From rooted Android (`adb shell su -c ...`): update unmounted `ohroot_a` / `ohvendor_a` extents in `/dev/block/by-name/super` if needed, write `boot-oh7-infiniti.img` and `init_boot-oh7-infiniti.img` to `/dev/block/by-name/{boot_a,init_boot_a}`, `sync`, and `reboot` straight back into OpenHarmony 7.
