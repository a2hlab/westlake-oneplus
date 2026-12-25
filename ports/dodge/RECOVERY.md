# Recovery record for CPH2653, EU 16.0.10.600

The working state on this phone is unlocked, Magisk rooted and booted from B. The Fastboot round trip and offline image checks are separate from a restore. No restore has been attempted. Flashing, wiping, changing slots, relocking and installing a new OS are outside this procedure.

## Return to Android

1. In Magisk 31.1, open Home, tap the power icon and choose **Reboot to Bootloader**. This is the route exercised on the phone. An alternative from an authorized Mac is `adb -d reboot bootloader` when only one USB phone is connected.
2. In the bootloader, use the read-only queries below if the state needs confirming. Stop if the phone, mode or slot differs from the recorded baseline.
3. Use the volume keys to highlight **START** and press Power once. Let the orange warning pass. Android's [boot flow](https://source.android.com/docs/security/features/verifiedboot/boot-flow) associates this warning with unlocked devices.
4. After Android starts, unlock the screen and check `adb devices -l`. The transport ID can change after each reboot. The verified baseline returned to B with Magisk running.

| Command | Observed value |
| --- | --- |
| `fastboot getvar is-userspace` | no |
| `fastboot getvar product` | sun |
| `fastboot getvar unlocked` | yes |
| `fastboot getvar current-slot` | b |

## Local backups

* `private/CPH2653-16.0.10.600-b/` holds the operating phone's 64 allowlisted boot and firmware images, the live device tree and both logical partition listings. `SHA256SUMS.raw` is the inventory of the 65 source files. The two selected trees extracted from the vendor and overlay images can be regenerated.
* `private/stock-CPH2653-16.0.10.600-EEA/init_boot.img` is the original candidate obtained through the [EU firmware archive](https://roms.danielspringer.at/index.php?archive_device=Oneplus+13&archive_region=EU&view=ota). Its 8 MiB file hash matches Magisk's original SHA-1 identifier. Its first 2,727,936 bytes match the salted SHA-256 descriptor in the phone's slot B vbmeta. The entire file also has a pinned SHA-256 in `sources.json`. This validates the image against the device's metadata. The full OTA and the manufacturer's signing chain have not been independently verified.
* `init_boot_b.img` in the phone backup contains Magisk. Restoring the original image could remove root. The kernel in slot A has a different build ID, so do not substitute slot A's images for B.
* `super-parts/` in the device backup stores the shared Android system as an ordered set of gzip files. Treat it as incomplete until `SUPER.sha256.raw` exists and the verification below succeeds. The source checksum checkpoint alone is insufficient.
* The captures omit user data, authentication material, calibration partitions and other unlisted storage. This is a development backup of selected partitions. It cannot reproduce the entire phone after a wipe.

## Verify without a phone

Run `python3 -B inspect_boot.py --stock --super` and `python3 -B layout.py --verify` here. The first command verifies the manifest, stock init_boot, selected trees, kernel and entire uncompressed system image. The second compares the live layout with the on-disk metadata, reconstructs the active system partitions in memory and checks their filesystem signatures. Six SHA-256 tree roots come from the three captured slot B vbmeta images. The seventh comes from the embedded vbmeta record in ODM. These checks establish internal consistency against the captured metadata. They do not authenticate a signing key or test a live restore.

For an interrupted segmented transfer on the same phone and build, reconnect, read the current transport number from `adb devices -l` and use `python3 -B capture.py --transport-id NUMBER --super`. The tool rechecks the source SHA-256 and update state. A changed source needs a separate capture. Keep the old backup intact.

If a plain system image is needed later, first verify the complete set, then stream the members in filename order to a new regular file on storage with at least 13,329,498,112 bytes free. The following offline example uses a fresh temporary directory. It never targets a block device.

```sh
set -eu
backup="$PWD/private/CPH2653-16.0.10.600-b"
test -s "$backup/SUPER.sha256.raw"
work=$(mktemp -d)
cd "$work"
gzip -dc "$backup"/super-parts/[0-9][0-9][0-9].img.gz > super.img
shasum -a 256 -c "$backup/SUPER.sha256.raw"
printf '%s\\n' "$work/super.img"
```

Before any destructive test, preserve a second verified copy outside this Mac and establish a model-specific recovery route for the exact firmware, including an independent boot path if Android fails. No other storage location has received these files.
