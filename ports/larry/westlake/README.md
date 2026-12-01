# Westlake on the Nord N30

Westlake runs Android apps on OpenHarmony; with its on-device installer an app installed from the Play Store
becomes an OpenHarmony app with its own icon (westlake-oneplus `westlake/`, the same setup as the OnePlus 6).
State on 2026-11-30 (host session, nobody at the phone).

## What the images carry

| Image | Files | From |
|---|---|---|
| vendor | `etc/init/westlake.cfg`: the boot service `westlake_boot`, run once boot completes: `/data/local/tmp/a2hlab-installed/westlake-boot.sh` (Westlake's spawn router, installer helper, Play hosts; placed by [`common/westlake/08-installer.sh`](../../../common/westlake/08-installer.sh)) | [`common/patches/oh/device/board/oneplus/0007-oneplus6-westlake-boot.patch`](../../../common/patches/oh/device/board/oneplus/0007-oneplus6-westlake-boot.patch) |
| system | `lib64/libwestlake_bms_ext.z.so`, `etc/app/bms-extensions.json`, `etc/westlake/managed-host.hap`: the bundle manager extension that installs Westlake's managed bundles unsigned | oh-7.0 patch `device/board/oneplus/0008` |

`platform/build-vendor.py` keeps `westlake.cfg` of the fajita vendor image, and the system image is the fajita
build's, so images built from a fajita build with both patches have them. [`add-westlake.sh`](add-westlake.sh)
adds them to a pair built before; the two images on the phone were made that way and written with
`tools/sync_image.py` on 2026-11-30:

| Partition | Before (on the phone) | After |
|---|---|---|
| ohroot_a | `a2b92fba49c63e72…` | `6393670187a92dbb…` (35 blocks, 0.1 MiB) |
| ohvendor_a | `ec2542eb19629aa3…` (what `super` held; the mounted copy was `c3a6ed24…`, same files) | `943ba7acb5bc023c…` (7 blocks) |

The system image changed again afterwards (the C library, [`../system/musl/README.md`](../system/musl/README.md):
`69478db5fddf708d…`).

**The next image written to this phone with `sync_image.py` must be made from the images on the phone**
([`../docs/FLASHING.md`](../docs/FLASHING.md), section 4.7), or from a build that has the patches: older images no
longer match the partitions, and the tool refuses.

## Measured on 2026-11-30

- Westlake's framework and runtime from the OnePlus 6 work unchanged: of the 48 OpenHarmony libraries Westlake links
  against, one differs from the OnePlus 6's (`libutils.z.so`).
- Android identity: [`oneplus-nord-n30.keyinfo`](oneplus-nord-n30.keyinfo) (westlake `tools/make_device_profile.py`):
  OnePlus CPH2513, device and name OP5958L1, board holi, SoC SM6375, as the phone's vendor build.prop says; Android
  15, the release of Westlake's framework. Not the certified stock fingerprint the vendor build.prop carries.
- Play services and the Play Store signed in; eight apps installed from the Store and opened from their icons
  (Speedtest, Goodreads, Pocket Casts, Simplenote, Files by Google, Microsoft To Do, Wikipedia, Feedly).
- After a reboot on the new images: the boot service ran by itself (router, installer helper, both Play hosts),
  seven of the eight opened from their icons, and Google Keep installed from the Store **unsigned** and opened.
- Open: Goodreads crashes on every start since the reboot, in its Bugsnag NDK library (`SIGSEGV` at 0x10 on the
  "Bugsnag Default" thread, right after it installs its signal handlers); the same build opens on a OnePlus 6.
  Not investigated further.
