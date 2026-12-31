# CMF Phone 1 (`tetris` / A015 / MT6878) Dual-Boot & Recovery Guide

## Safety Rules

- **Active slot only (`_a`):** On stock CMF Phone 1 (Nothing OS 4.1 / Android 16, build `B4.1-260928-1140`), slot `_a` is bootable and slot `_b` is unbootable. **Never** run `fastboot set_active b`.
- **Protected stock partitions:** Never modify, erase, or delete stock Android logical partitions (`system_a`, `system_ext_a`, `product_a`, `vendor_a`, `odm_a`, `system_dlkm_a`, `vendor_dlkm_a`, `odm_dlkm_a`), Virtual A/B `*-cow` extents, `vendor_boot_a`, `dtbo_a`, `vbmeta*`, `userdata`, or calibration/NVRAM partitions (`nvram`, `nvdata`, `nvcfg`, `persist`, `protect1`, `protect2`, `proinfo`, `seccfg`).
- **`super` free tail only:** OpenHarmony 7 logical partitions (`ohroot_a` 1,360 MiB LZ4HC EROFS, `ohvendor_a` 64 MiB ext4, `ohdata_a` 2,064 MiB ext4 `-m 0 -i 8192`) live exclusively in the unallocated tail of `super` (sectors `>= 11,706,368`, strictly past the highest Android/COW extent at sector `11,706,048`) under LP group `default`.

## Zero-Button OS Switching (`OH7 <-> Rooted Android`)

Because `boot_a` and `init_boot_a` are unmounted once either OS has booted:

### Switch from OpenHarmony 7 -> Stock Android (Nothing OS 4.1)

From `hdc shell` (or locally using `hdc file send` + `hdc shell`):
```sh
dd if=/data/local/tmp/boot_a.img of=/dev/block/by-name/boot_a bs=1048576 conv=fsync
dd if=/data/local/tmp/init_boot_a.img of=/dev/block/by-name/init_boot_a bs=1048576 conv=fsync
sync && reboot
```

### Switch from Rooted Android -> OpenHarmony 7

```sh
adb shell 'su -c "dd if=/data/local/tmp/boot-oh7-tetris.img of=/dev/block/by-name/boot_a bs=1048576 conv=fsync && dd if=/data/local/tmp/init_boot-oh7-tetris.img of=/dev/block/by-name/init_boot_a bs=1048576 conv=fsync && sync && reboot"'
```

## Hardware Fastboot Recovery

If OpenHarmony fails to boot:
1. During a bootloop or right as the device powers on, **release Power** and **hold ONLY Volume Up** until the MediaTek Boot Mode Menu appears (`[VOLUME_UP to select. VOLUME_DOWN is OK.]`).
2. Press **Volume Up** to highlight **`[Fastboot Mode]`** and press **Volume Down** to confirm (`fastboot devices` will respond immediately).
3. Flash back the backed-up stock slot A `boot_a.img` and `init_boot_a.img`:
   ```sh
   fastboot flash boot_a boot_a.img
   fastboot flash init_boot_a init_boot_a.img
   fastboot reboot
   ```
4. To completely remove OpenHarmony 7 logical partition entries from `super`, restore the backed-up original 1 MiB `super_header_1m.bin` from rooted Android:
   ```sh
   adb shell 'su -c "dd if=/data/local/tmp/super_header_1m.bin of=/dev/block/by-name/super bs=1048576 count=1 conv=notrunc,fsync && sync"'
   ```
