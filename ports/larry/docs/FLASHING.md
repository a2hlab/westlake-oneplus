# Taking a OnePlus Nord N30 5G to OpenHarmony 7.0

The whole procedure in the order someone would do it: what is needed, the backups, the
partition layout, building each image, the first flash, the first boot, the loop used for
every change after that, the ways back, the limits, and the last step: Android off the
phone (section 10).

## Read this first

This is the record of how one phone got there, written down as a procedure. It is not a
tested installer.

- Nobody has run it from the first step to the last, on this phone or on a second one. The
  phone the port was made on got its images in steps between 2026-11-27 and 2026-11-30, in
  two working sessions, and some of those steps were done by hand.
- Sections 3 to 9 describe OpenHarmony installed beside LineageOS, which is how the port
  was made. Since the evening of 2026-11-29 the port's phone is OpenHarmony only
  (section 10). Where that changed a statement of the earlier sections, the statement says
  so.
- The images on the phone are not what the scripts alone produce. Section 4.8 lists exactly
  what differs. A phone flashed with the output of the scripts alone has not been booted.
- Every stage below carries one of three marks:

| Mark | Meaning |
|---|---|
| **done as written** | this script with these arguments ran against the phone, or made a file that is on the phone. At that time the scripts lived in a working directory and had the host names, the serial number and the paths written into them; the copies here take those from the environment and the arguments. Where the copy in this repository was itself run, the text says so |
| **done by hand** | done for this phone during the port without a script that is in this repository; described from the record of the session that did it |
| **not run** | described from the scripts; the step was not run in this form |

The scripts of the first session (`capture-recovery.py`, and in `platform/` everything
except `build_composer.py` and `keep_powered.py`) are here in the state that session left
them in. It changed them while it worked and did not record which revision made which
image. For those, "done as written" means that the output or the log of the run fits what
the script here does, and each place says what was compared.

| Stage | Status in one line |
|---|---|
| 2.1 capture of the OS partitions under LineageOS | done as written (2026-11-27) |
| 2.2 backup of the device-unique partitions | done as written, but only after OpenHarmony was running (2026-11-29) |
| 4.1 kernel | done by hand |
| 4.2 boot image | `build-boot.py`: done as written with the copy here (2026-11-29), and its output is on the phone; the first stage in it is the first session's binary, `build-first-stage.sh` was not run again |
| 4.3 system image | adaptation and GPU libraries: done as written; developer mode: done as written, on another base image; the Camera application's packages and the rebuilt `libutils.z.so`: done as written with the copies here (2026-11-30) |
| 4.4 vendor image | base script: an earlier version made the first install's image, the one here was not run; bridge layer, GPU and panel files: done as written; the buffer library: done by hand |
| 4.5 Mesa for the GPU | done as written in the port's working directory; the copy here was not re-run |
| 4.6 display composer | done as written with the copy here, on the build machine |
| 4.9 cameras | the daemon's build: done as written in the port's working directory, not re-run from the copy here; the driver: built again from the copy here (2026-11-30), the phone's but for its build identifier; the layout and the image: done as written with the copies here (2026-11-29), the files of 2026-11-30 put in from a stage made by hand |
| 4.10 video encoder | done as written with the copy here (2026-11-30): the library it builds is the one on the phone, byte for byte |
| 5 first flash through fastboot | done as written with the first image set (2026-11-28), which booted but did not get as far as a picture; with the final images: not run |
| 6 first boot | described from the logs of the boots that were observed |
| 7 the loop for every later change | done as written, nine images in one day, then the images of section 10, then two system and two vendor images on 2026-11-30; of the copies here, the sync tool and the check ran on the phone, the reboot tool did not; the guard acted three times, on test images of section 10 |
| 8 ways back | `set_active a`: done on every reboot; flashing a whole vendor image through fastbootd: done three times (2026-11-29); LineageOS boot image back to boot LineageOS: done before the install, not since, and not possible after section 10; older image pairs and slot B: not run |
| 10 OpenHarmony only | done as written on 2026-11-29 with the working copies of the scripts; of the copies here, the data move ran on the phone against stand-ins, the flashing script only as far as its argument check |

Commands are run from the top of this repository unless they say otherwise. Words in
capitals stand for things of your own:

| Placeholder | What it is |
|---|---|
| `SERIAL` | the phone's serial number. fastboot and hdc show the same string on this phone |
| `BACKUP` | the private directory `capture-recovery.py` fills (section 2.1). Keep it outside any repository |
| `DEVPARTS` | the private directory `backup_parts.py` fills (section 2.2). Keep it outside any repository |
| `OH_ROOT` | the OpenHarmony 7.0 source tree whose `out/fajita` holds the finished build |
| `KERNEL_SRC` | the phone's kernel source |
| `OHOS_NDK` | an OpenHarmony native SDK: the directory with `llvm/` and `sysroot/` |
| `IMAGES` | the directory with the four images of the first flash (section 5) |
| `WORK` | any scratch directory |

Scripts that change an image need `debugfs` and `e2fsck` (e2fsprogs) and therefore Linux.
On macOS the port ran them in a Linux container that had Python 3 and e2fsprogs, with the
image directories mounted into it.

## 1. What is needed

### 1.1 The phone

- A OnePlus Nord N30 5G, model CPH2513, SoC SM6375, with the bootloader unlocked, running
  LineageOS for `larry` with root for the ADB shell (`su`). The port's phone had
  `24.0-20261017-NIGHTLY-larry` on slot A. Unlocking and installing LineageOS were done
  before the port and are not covered here.
- No system update pending: `snapshotctl dump` has to say `Update state: none`. The capture
  script checks it.
- What this phone's bootloader does and does not do:
  - its fastboot reports product `holi`;
  - it rejects `fastboot boot` (`unknown command`). A kernel cannot be tried from RAM: every
    boot image has to be flashed to `boot_a`;
  - logical partitions can only be flashed in userspace fastboot (fastbootd, product
    `OP5958L1`). fastbootd is part of the LineageOS boot image. The OpenHarmony boot image
    has none.
- The port uses what this LineageOS install holds in `super`, `modem_a`, `bluetooth_a`,
  `dsp_a` and `persist`: the vendor kernel modules, firmware, HAL libraries and calibration.
  They are used where they are and never copied ([`BINARIES.md`](BINARIES.md), section 5).
  So that part of the LineageOS install has to stay, for good. The rest of it stays until
  section 10, which removes Android's system and data and keeps a 328 MiB extract of the
  system partition for the driver programs to run on.

### 1.2 Hosts and tools

The port used two machines: a development host (macOS) with the phone on USB, and a Linux
x86-64 build machine that holds the OpenHarmony tree.

| Tool | For | Where | Version in the port |
|---|---|---|---|
| `adb`, `fastboot` (Android platform tools) | the capture under LineageOS, the first flash, every reboot through the bootloader | development host | not recorded |
| `hdc` (OpenHarmony SDK toolchains) | shell and file transfer under OpenHarmony | development host | not recorded |
| Python 3 | every `.py` script | both | 3.9 on the development host |
| e2fsprogs (`debugfs`, `e2fsck`, `mke2fs`, `e2label`) | every script that makes or changes an image | Linux, or a Linux container | not recorded |
| `lz4` command line tool | the boot image (the phone's ramdisks are legacy LZ4) | development host | not recorded |
| AOSP `mkbootimg` at commit `d2bb0af5ba6d3198a3e99529c97eda1be0b5a093` | the boot image | development host | that commit |
| an OpenHarmony native SDK, API 26 | `build-ndk.sh` | development host | 26.0.0.105 (clang 15.0.4) |
| the OpenHarmony tree with its finished build, about 300 GB ([`ports/enchilada/README.md`](../../enchilada/README.md#what-you-need)) | the system and vendor images, five libraries, Mesa | build machine | OpenHarmony 7.0.0.38 |
| Docker with a container that has ninja, pkg-config, glslang, bison, flex and ccache | the Mesa build (`gpu/build-gpu.sh`) | build machine | meson 1.7.2 and ninja 1.11.1 inside |
| Android Clang r596125 | the kernel | build machine | r596125 (22.0.2) |

### 1.3 The OpenHarmony build, shared with the OnePlus 6

The N30 has no OpenHarmony product of its own. Its system image is the image of the
OnePlus 6 build (product `fajita`, OpenHarmony 7.0.0.38), changed afterwards, and its vendor
image starts from that build's vendor image. Build it as
[`ports/enchilada/README.md`](../../enchilada/README.md) says; its source pins and patches
are in [`common/`](../../../common/README.md). The N30 takes from `$OH_ROOT/out/fajita`:

| File | Used by | Checked against |
|---|---|---|
| `packages/phone/images/system.img` (2684354560 bytes) | `platform/adapt-system.sh` | SHA-256 `df083af3126118860b9eef5536affe91589f680df6ff10ef4bbd1996f7ae8e1d` |
| `packages/phone/images/ramdisk.img` | `platform/build-boot.py` | SHA-256 `9974fbf5adb5e566c96ac0f2f573ea8a0f6d9637355b5c472e50dee5d28d5087` |
| `packages/phone/images/vendor.img`, `packages/phone/vendor/etc/` | `platform/build-vendor.py` | nothing |
| the tree itself: compiler, headers, ninja files, libraries | the builds of sections 4.4 to 4.6 | nothing |

The two hashes are those of the one build the port used. A new build of the same sources
will have other hashes (whether this build is reproducible bit for bit was not tested).
Then the constant in the script has to be replaced. That was **not run**: the port only
ever used the one build.

### 1.4 The kernel source

LineageOS `android_kernel_oneplus_sm6375` at commit
`410239fbcdd647b66eca7011b9c3053e52cf1d9d`, the revision the installed LineageOS kernel
reports
([source](https://github.com/LineageOS/android_kernel_oneplus_sm6375/tree/410239fbcdd647b66eca7011b9c3053e52cf1d9d)).

## 2. Back up what cannot be rebuilt

Do both before anything is flashed. On the port's phone the second one was done late, see
its status.

### 2.1 The OS partitions, under LineageOS: done as written

```sh
python3 ports/larry/capture-recovery.py --serial SERIAL BACKUP
```

It needs an authorised ADB connection and `su` in the ADB shell. It reads, and checks
against the size and SHA-256 taken on the phone, both copies of `boot`, `vendor_boot`,
`dtbo`, `vbmeta`, `vbmeta_system` and `vbmeta_vendor` and the whole `super` (12 GiB, stored
gzipped): 13 partitions. It also saves the two partition tables of `super`
(`lpdump-0.txt`, `lpdump-1.txt`), `device.txt` (model, LineageOS version, slot) and
`SHA256SUMS.raw` (hashes of the uncompressed images). Nothing is written to the phone.

`BACKUP` is also an input later: `build-boot.py` takes the stock boot and vendor boot images
from it, and `flash-platform.py` and `devmode/apply.py` check the phone against it.

Status: run on the port's phone on 2026-11-27. Of restoring from it, only this was tried:
the saved `boot_a` was written back twice on 2026-11-28, LineageOS booted both times and the
partition hashed to the saved image. That was before OpenHarmony was installed. Restoring
`super` or any other partition from the capture has never been tried.

### 2.2 The partitions that exist only on this handset: done as written, late

```sh
SERIAL=SERIAL python3 ports/larry/tools/backup_parts.py DEVPARTS
```

The capture above does not cover the modem's storage, `persist`, the OPLUS copies of the
radio settings and the other small partitions. They hold the radio calibration, the phone's
identity and the sensor calibration, and nothing can rebuild them. This script saves every
partition in `/dev/block/by-name` except the ones the capture has and a few large or
regenerated ones (the list is at the top of the script). For each partition: SHA-256 on the
phone, `dd | gzip` to `/data/local/tmp/bk`, transfer, compare the unpacked bytes with that
hash, delete the copy on the phone.

Status: run on the port's phone on 2026-11-29: 84 partitions, no failure, about 168 MB.
Among them are `modemst1`, `modemst2`, `fsg`, `fsc`, `persist`, `oplusdycnvbk`,
`oplusstanvbk_a` and `_b`, the `mdm1m9kefs` partitions, and `xbl`, `abl` and `tz` of both
slots.

The script works through the hdc root shell, so it ran when OpenHarmony was already
installed. The safer order is to save these partitions before the first flash. No script
here does that: `capture-recovery.py` does not cover them and `backup_parts.py` needs hdc.
The same `dd` through `adb` with root under LineageOS would do it; that was **not run**.

`DEVPARTS` holds the phone's identity. Keep it private.

## 3. The partition layout

OpenHarmony goes into three new logical partitions inside the phone's `super`, in slot A.
Everything Android has stays where it is. `super` of the port's phone after the install,
read from a copy of its first 4 MiB with `common/tools/lp_extents.py`:

| Partition | Byte offset in `super` | Bytes | Whose |
|---|---|---|---|
| `odm_a` | 1048576 | 578146304 | Android |
| `product_a` | 579338240 | 2539954176 | Android |
| `system_a` | 3119513600 | 1179963392 | Android |
| `system_ext_a` | 4299685888 | 598646784 | Android |
| `vendor_a` | 4898422784 | 383209472 | Android |
| `vendor_dlkm_a` | 5281677312 | 10174464 | Android |
| `ohroot_a` | 5292163072 | 2684354560 | OpenHarmony system image |
| `ohvendor_a` | 7976517632 | 209715200 | OpenHarmony vendor image |
| `ohdata_a` | 8186232832 | 1610612736 | OpenHarmony `/data` |

`super` is 12884901888 bytes. The three new partitions are as large as their images and lie
behind Android's. `flash-platform.py` creates them (section 5).

How OpenHarmony gets at them. The boot image carries a small first stage
([`platform/larry-init.c`](../platform/larry-init.c)) that runs before OpenHarmony's own
init. It reads the partition table of `super`, checks its checksums, and maps `ohroot_a` on
`/dev/block/loop4` (the root file system), `ohvendor_a` on `loop5` (`/vendor`) and
`ohdata_a` on `loop6` (`/data`, the only one that is written). It also makes
`/dev/block/oh-super`, a node for the whole of `super`, and the Binder devices.

What stays Android's and is used read-only. At boot `larry-mounts.sh`
([`vendor/stage/bin/`](../vendor/stage/bin/larry-mounts.sh)) mounts `vendor_dlkm_a`,
`vendor_a`, `odm_a` and `system_a` out of `super` (on `loop8` to `loop11`) and `modem_a`,
`bluetooth_a` and `dsp_a` by name, all read-only, under `/vendor/android`. Up to
`vendor-bridge8` the four `super` partitions were in the script as numbers, the offsets and
sizes of the table above, which are those of this one phone and of the Android build that
was installed. Since the vendor image of section 10 the script asks `larry-lp`
([`vendor/src/larry-lp.c`](../vendor/src/larry-lp.c)) for each partition by name; it reads
the table the way the first stage does and checks the same checksums. On the host the same
table can be printed from a copy of the first MiB of `super`:

```sh
gzip -dc BACKUP/super.img.gz | head -c 1048576 > WORK/super-head.bin
python3 common/tools/lp_extents.py WORK/super-head.bin
```

Outside `super`:

- `boot_a` (167772160 bytes) holds the OpenHarmony boot image.
- `vendor_boot_a`, `dtbo_a` and the `vbmeta` partitions stay as LineageOS left them. The
  OpenHarmony boot image is built to go with the stock vendor boot image and overlay.
- Android's `userdata`, the firmware partitions and the boot partitions of slot B are not
  written by anything in sections 4 to 9. Section 10 writes `userdata` and `boot_b`.

Slots. OpenHarmony is in slot A only. Two facts about the slots matter later and are spelled
out in section 8: no slot is marked "successful", and slot B has no system partition in
`super`.

## 4. Build the images

### 4.1 The kernel: done by hand

No script here builds the kernel, and the commands that built it were not recorded. What the
record of the first session gives:

- source: section 1.4; configuration: the one captured from the phone; compiler: Android
  Clang r596125;
- [`kernel/0001-ohos-ipc-and-logging.patch`](../kernel/0001-ohos-ipc-and-logging.patch):
  OpenHarmony's access-token driver, the Binder token transport, hilog and hievent. It uses
  two reserved fields of the task structure;
- [`kernel/0002-touchpanel-axis-ranges.patch`](../kernel/0002-touchpanel-axis-ranges.patch):
  the touch driver announces the axis ranges it produces. Without it OpenHarmony skips the
  touchscreen;
- what the result has to keep: the release string `5.4.302-qgki-g410239fbcdd6` and the
  symbol versions of the stock kernel, because the phone's own modules from `vendor_dlkm_a`
  are loaded into it. The first session compared the symbol-version references of the 39
  vendor modules with the new kernel: 2,694 match the kernel and the other 589 match other
  modules.

The output used below is the uncompressed arm64 `Image`.

### 4.2 The boot image

```sh
# where the OpenHarmony tree is (its native SDK and its mbedtls are used). The script
# writes next to itself, so run it in a copy:
cp ports/larry/platform/build-first-stage.sh ports/larry/platform/larry-init.c \
   ports/larry/platform/metadata_format.h WORK/
(cd WORK && OH_SOURCE=OH_ROOT sh build-first-stage.sh)      # -> WORK/init-larry

# on the development host
git clone https://android.googlesource.com/platform/system/tools/mkbootimg WORK/mkbootimg
git -C WORK/mkbootimg checkout --detach d2bb0af5ba6d3198a3e99529c97eda1be0b5a093
python3 ports/larry/platform/build-boot.py --backup BACKUP --mkbootimg WORK/mkbootimg \
    --runtime OH_ROOT/out/fajita/packages/phone/images/ramdisk.img \
    --kernel Image --first-stage WORK/init-larry --lz4 "$(command -v lz4)" --out IMAGES
```

`build-boot.py` takes the header and the command line from the stock `boot_a` image in
`BACKUP`, puts in the new kernel, and builds the ramdisk from OpenHarmony's with two changes:
`init` is the first stage of section 3, and `etc/fstab.required` names `loop4` for the root
and `loop5` for `/vendor`. It adds `hardware=larry default_boot_device=soc/4804000.ufshc` to
the command line, compresses the ramdisk the way the phone's vendor ramdisk is compressed,
checks that the two decompress as one stream, and writes `boot-oh7-larry.img` (boot header
version 3) and `oh7-ramdisk.cpio.gz`.

Status, in three parts:

- The boot image of the first install (2026-11-28, kernel with patch `0001` only) has the
  plain first stage: the `init` of its ramdisk is the 26216-byte `init-larry` kept beside
  it, and its command line ends the way `build-boot.py` writes it. Neither script was run
  again for this guide, so it is not checked that `larry-init.c` as committed is exactly
  the source of that binary. `flash-platform.py` flashed the image and the phone restarted
  into it. Nothing could be seen of that boot: no USB device appeared for about two and a
  half minutes, and then the phone was in the bootloader again. The log does not say why.
- Every boot that was observed from the next one on, until the evening of 2026-11-29, used
  boot images of the first session whose first stage is a reporter that sends the kernel
  log over USB and then starts the mapping program, which it carries inside itself. The
  source of the reporter is **not in this repository**. Taken out of the last of those
  images, the carried program is `init-larry` byte for byte (SHA-256 `b8a5be60…fae95a`).
- On 2026-11-29 `build-boot.py` of this repository was run with that `init-larry`, the
  kernel with both patches and the same OpenHarmony ramdisk: **done as written**. Its output
  (46813184 bytes, SHA-256 `fe0cf41f…4bf047`) was compared part by part with the image
  that was on the phone: header arguments, command line and kernel are equal, and the
  ramdisk differs in exactly one of 244 entries, `init` (26216 bytes against 75696). It
  was flashed to `boot_a` and `boot_b` in section 10, and every boot since has used it:
  hdc comes up as before, about 30 seconds after the reboot command.
- `build-first-stage.sh` was still not run again. The first stage on the phone is the
  first session's binary, and it is not checked that `larry-init.c` as committed is exactly
  its source.

### 4.3 The system image

```sh
cp OH_ROOT/out/fajita/packages/phone/images/system.img WORK/system-larry.img
sh ports/larry/platform/adapt-system.sh WORK/system-larry.img
python3 ports/larry/devmode/make_delta.py WORK/system-larry.img WORK/devmode
#   -> WORK/devmode/system-devmode.img
sh ports/larry/gpu/make-stage.sh GPU_OUT WORK/gpu-stage         # GPU_OUT: section 4.5
python3 common/tools/patch_image.py WORK/devmode/system-devmode.img IMAGES/system-larry.img \
    WORK/gpu-stage/system
```

1. `adapt-system.sh` checks the hash of the copy (section 1.3) and removes the init
   configurations of four OnePlus 6 modem services (`rmtfs`, `pd-mapper`, `tqftpserv`,
   `qrtr-ns`). The N30 starts its own from the vendor image. **Done as written**: the
   system image of the first install is the build's image without exactly these four
   files, and the script as committed, run again on 2026-11-29 on a copy of the build's
   image, gives that image file by file.
2. `make_delta.py` forces developer mode on. This kernel has no `/proc/dsmm/developer`, the
   file OpenHarmony's init reads the developer-mode state from, so without the change `hdcd`
   exits at once and there is no shell. The script rewrites `/system/etc/param/hdc.para` in
   place, same length, so one 4096-byte block of the image changes. **Done as written, on
   another base**: on the phone it was applied to the system image the first session had
   left there (the output of step 1 with that session's changes by hand, see below), and
   flashed as a one-block sparse image (`devmode/apply.py`, section 8.3). Run on that
   base, the script as committed reproduces the port's image and both sparse files bit
   for bit.
3. The five GPU libraries (section 4.5) go into `/system/lib64` in place of the Mesa
   libraries that are there. **Done as written** (`patch_image.py` made the system image
   that is on the phone).
   The image is named `system-larry.img` here because that is the name `flash-platform.py`
   looks for.

Two more changes, both of 2026-11-30, both put in with `patch_image.py` and the loop of
section 7:

```sh
# 4. the Camera application's two packages with their direction tables corrected:
#    ../camera/README.md, "Build", step 4 (patch_camera_app.py, then OpenHarmony's signing tool)
#    -> WORK/sys/system/app/com.ohos.camera/Camera.hap and cameraPicker.hap

# 5. the utility library without the system call this kernel lacks, where the OpenHarmony build is:
OH_ROOT=OH_ROOT OH_OUT=out/fajita python3 ports/larry/system/c_utils/build_utils.py
#    -> system/c_utils/work/fixed/libutils.z.so; copy it to WORK/sys/system/lib64/chipset-sdk-sp/

python3 common/tools/patch_image.py IMAGES/system-larry.img NEW-SYSTEM.img WORK/sys "system/=u:object_r:system_file:s0"
```

4. The stock Camera application takes an upright phone for one lying on its side and holds
   rotation values for another back camera; [`../camera/README.md`](../camera/README.md),
   "Which way up", has the measurements. The tool changes 10 and 8 places of the two
   packages' compiled code and accepts only the version it knows (6.0.1.130). **Done as
   written** with the copy here; its two packages, signed, are in the image on the phone.
5. OpenHarmony removes directories with a call that needs Linux 5.8; on this kernel nothing
   was removed and success was reported ([`../system/README.md`](../system/README.md)).
   `build_utils.py` first makes the build's own library again, to the byte, and then the
   same with one patch. **Done as written** with the copy here; its output is the library
   in the image on the phone. Fifteen other files of the image carry the same code and
   are not changed by this.

What the phone's system image has in addition, **done by hand** in the first session, with no
script: the power manager library rebuilt with
[`platform/0006-boot-display-grace.patch`](../platform/0006-boot-display-grace.patch) and
one line in `/system/etc/param/powermgr.para` (`const.power.boot_display_grace_ms = 120000`);
a directory `/system/lib64/dri` with three links left from the software-rendering Mesa
install; and mode 755 instead of 644 on `libEGL_mesa.so`. The image was not tested without
them.

### 4.4 The vendor image

```sh
# 1. the base: the OnePlus 6 build's vendor image with the N30's board files
python3 ports/larry/platform/build-vendor.py OH_ROOT/out/fajita/packages/phone WORK/vendor0
#    -> WORK/vendor0/vendor.img and WORK/vendor0/data.img (an empty 1536 MiB ext4, label ohdata)

# 2. the binaries of the bridge layer (BINARIES.md lists each one)
OHOS_NDK=OHOS_NDK OH_ROOT=OH_ROOT KERNEL_SRC=KERNEL_SRC ports/larry/build-ndk.sh
#    on the build machine, in a checkout of this repository:
OH_ROOT=OH_ROOT python3 ports/larry/audio/build_adapter.py
OH_ROOT=OH_ROOT python3 ports/larry/sensors/build_oh.py vdi
OH_ROOT=OH_ROOT python3 ports/larry/misc/build_oh.py vdi
#    and the composer, section 4.6. Bring the out/ directories together in one checkout.
#    the encoder library, section 4.10, on the development host:
OHOS_SDK=OHOS_NDK KERNEL_SRC=KERNEL_SRC OH_SRC=OH_ROOT sh ports/larry/venc/build.sh

# 3. the bridge layer into the image
sh ports/larry/vendor/stage-binaries.sh
python3 ports/larry/vendor/build_vendor.py WORK/vendor0/vendor.img WORK/vendor1.img

# 4. the GPU libraries and the init configuration that selects them
sh ports/larry/gpu/add-vendor-dir.sh WORK/vendor1.img
python3 common/tools/patch_image.py WORK/vendor1.img IMAGES/vendor.img \
    WORK/gpu-stage/vendor u:object_r:vendor_lib_file:s0
cp WORK/vendor0/data.img IMAGES/data.img
```

1. `build-vendor.py` removes the OnePlus 6 board files from the vendor image, keeps six of
   its driver hosts, and adds the N30's: `fstab.larry` (`/data` on `loop6`),
   `init.larry.cfg`, `init.larry.usb.cfg`, product and hardware parameters. **Not run** in
   this form. An earlier version of it made the vendor image of the first install: that
   image has two driver hosts where the script now keeps six, and no backlight lines in
   `init.larry.cfg`. The script here needs the build's package directory and was not run
   for this guide. Steps 3 and 4 replace both of those files.
2. **Done as written** for all of them during the port. Of the copies here, `build-ndk.sh` was
   run again on 2026-11-29: 12 of the 13 files it builds for the image came out bit-identical
   to the phone's, and `pd-mapper` is a later build variant ([`BINARIES.md`](BINARIES.md)).
   The three builds against the OpenHarmony tree were changed only to take the tree from
   `OH_ROOT` and were not re-run after that. `venc/build.sh` was run from the copy here on
   2026-11-30 (section 4.10).
3. `vendor/build_vendor.py` writes everything under `vendor/stage/` into a copy of the base:
   the scripts that mount the phone's Android partitions and start its drivers, the init
   and driver-host configurations, and the binaries. **Done as written**: it made
   `vendor-bridge1` to `vendor-bridge4`. Since section 10 the stage also holds
   `etc/fstab.larry` with two lines for `/data`, `bin/larry-data.sh`, and the programs
   `larry-lp` and `larry-reset`, and since 2026-11-30 the encoder library
   (`lib64/passthrough/indirect/libavcenc_ohos.z.so`) and the device rule for the encoder
   in `etc/ueventd.config`; `build_vendor.py` was not run with those. **That stage is for a phone whose `userdata` belongs to
   OpenHarmony** (section 10.3 says why): for an install beside Android, take
   `etc/fstab.larry`, `bin/larry-data.sh` and its line in `etc/init/larry_bridge.cfg` out
   of the stage first. The stage without them is what ran until `vendor-bridge8`; the
   stage with them was not run on a phone that still had Android's data.
4. **Done as written** for `patch_image.py` and the stage. `add-vendor-dir.sh` was written
   afterwards, see below; it was run on image copies only.

What the phone's vendor image has that these four steps do not give. The port did not start
from the output of step 1 but from a vendor image the first session had worked on by hand:

- `lib64/passthrough/libdisplay_buffer_vendor.z.so`, the buffer allocator, rebuilt with the
  `display_gralloc` parts of `platform/` patches `0001` and `0004`. **Done by hand, no
  script.** Those parts make the allocator open the DRM render node instead of the
  display's primary node, at the first allocation, and leave the DRM master role to the
  composer. The only images that ran with the OnePlus 6 build's library were those of the
  first install, which also had the unpatched composer, and their renderer failed during
  EGL setup (section 5). So expect to need this library. It can be built the way
  `build_composer.py` builds the composer, from the recorded commands of this library;
  nobody has written that down as a script.
- the directory `/vendor/lib64/chipsetsdk` with its six links, which came with the
  software-rendering Mesa. `add-vendor-dir.sh` now creates the same directory, with its
  links. (`patch_image.py` at that time stopped with "directory missing in the image";
  since the camera layer it creates a missing directory itself, but not the links.)
- the composer library, then with patches `0001`, `0003`, `0004` and `0005`. Section 4.6
  replaces it.

### 4.5 Mesa for the Adreno 619

```sh
# on the build machine. TOP: a directory that holds build-gpu.sh and patches/ and that the
# container sees under the same path; it defaults to the script's own directory.
OH_ROOT=OH_ROOT bash ports/larry/gpu/build-gpu.sh        # -> TOP/out  (= GPU_OUT above)
```

The script clones the OpenHarmony Mesa 25.0.7 fork at commit `4b39f42`, applies
`gpu/patches/0001` to `0027`, and builds zink (GLES on Vulkan) and Turnip with its KGSL
backend with the OpenHarmony tree's compiler. The compile runs in a Docker container
(`CONTAINER`, default `oh`). [`notes/gpu.md`](notes/gpu.md) has the options, the reasons,
the five defects found on the way and every test.

Status: **done as written** in the port's working directory, including one run from an empty
directory. That run gave three of the five libraries bit-identical to the tested build; the
other two differ in the commit id they embed and in the output order of Mesa's code
generators, and passed the tests on the phone. The copy here differs from that script in
taking the tree from `OH_ROOT`, and in the author line of patches `0002` and `0023`; it was
**not re-run** after either change.

Both images have to carry the same build of the libraries, and both have to be on the phone
together. With the libraries replaced and the old init configuration left in place the
system has no EGL at all ([`notes/gpu.md`](notes/gpu.md), 6.7).

### 4.6 The display composer and the `platform/` patches

| Patch | Applies to | Built into |
|---|---|---|
| `0001-open-n30-drm-card` | OpenHarmony `device/soc/qualcomm/sdm845/hardware/display` | composer library, buffer library |
| `0002-mesa-n30-software-display` | Mesa | the software renderer of the first images; `gpu/patches/0001` carries it now |
| `0003-drm-plane-geometry` | display | composer library |
| `0004-n30-render-node-and-panel` | display | composer library, buffer library |
| `0005-preserve-active-scanout` | display | composer library |
| `0006-boot-display-grace` | `base/powermgr/power_manager` | power manager library in the system image (section 4.3) |
| `0007-keep-panel-powered` | display | composer library |
| `0008-detach-planes-at-power-down` | display | composer library |

The composer library `libdisplay_composer_vendor.z.so`:

```sh
# on the build machine
mkdir -p WORK/tree/device/soc/qualcomm/sdm845/hardware/display
cp -R OH_ROOT/device/soc/qualcomm/sdm845/hardware/display/src \
      WORK/tree/device/soc/qualcomm/sdm845/hardware/display/
for n in 0001 0003 0004 0005 0007 0008; do
    (cd WORK/tree && patch -p1 < REPO/ports/larry/platform/$n-*.patch)
done
OH_ROOT=OH_ROOT python3 ports/larry/platform/build_composer.py \
    WORK/tree/device/soc/qualcomm/sdm845/hardware/display/src/display_device \
    ports/larry/platform/out/composer RECIPE_DIR
```

`REPO` is the top of this repository. `build_composer.py` does not run the OpenHarmony build.
It repeats the compile and link commands that build recorded for this library, with the
sources from the first argument and every output in the second. `RECIPE_DIR` holds those
recorded commands in three files, `commands.json`, `link.txt` and `deps.rsp`; the head of the
script says what each is. They were taken from the build's ninja files during the port. They
are **not in this repository** and taking them is not scripted. The recorded commands carry
the absolute path of the tree they came from, and the script stops if that is not
`OH_ROOT/out/fajita`: they have to be recorded from the tree that is used.

Status: **done as written** with the copy here on 2026-11-29, on the build machine, with
sources that had the six patches: the result is the library on the phone, SHA-256
`e54397874d257abb210a213c69ce1ca897d847e91035f3b90bcd6228e2f4b04c`, 149008 bytes. With the
sources before `0008`, the same recipe gave the library of the image before
(`2a5da570…407c9d`, 147752 bytes), and with the sources before `0007` the library of the
image before that (`6ffdd9b0…e4b172`), bit for bit.

The `patch` loop itself is reconstructed. It was checked on 2026-11-29 with the port's copy
of the composer sources: with the four older patches taken out and those four and `0007`
applied again, the result equals the patched sources, with the `patch` of macOS and with
GNU patch 2.7.6. `0008` applied on top of that the same way gives the sources the library
on the phone was built from, with the `patch` of macOS and with GNU patch 2.8. That the
tree's directory equals that copy before the patches was not compared, and the
`display_gralloc` parts of `0001` and `0004` were not applied in that check (the copy has
no such directory).

`0007` is made by [`platform/keep_powered.py`](../platform/keep_powered.py) from the
sources as they are after `0005`; the patch file here is its output. `0008` is the plain
difference between the sources after `0007` and the edited sources. What the two do, and
why `0008` was needed, is known issue 1 of [`../README.md`](../README.md).

### 4.7 Which images are on the phone

| Partition | Image | SHA-256 | How it got there |
|---|---|---|---|
| `boot_a`, `boot_b` | `boot-oh7-larry.img` as `build-boot.py` makes it, 46813184 bytes (section 4.2) | `fe0cf41f05cd5680004fde1ed7dcc1222068982e9f59eb46a1b9fcf83c4bf047` | fastboot, 2026-11-29 (section 10) |
| `ohroot_a` | `system-cam2.img` + Westlake's files ([`../westlake/README.md`](../westlake/README.md)) + the rebuilt C library ([`../system/musl/README.md`](../system/musl/README.md)) | `69478db5fddf708d2b8c976ade35b61e2cf0eda7b5c7b152a77e7d5a70c473e2` | `sync_image.py`, 2026-11-30 |
| `ohvendor_a` | `vendor-bridge13-guard.img` + Westlake's files ([`../westlake/README.md`](../westlake/README.md)) | `943ba7acb5bc023c13f3d93d63ea94e93c55d015454341a240e48610c91c011b` | `sync_image.py`, 2026-11-30 |
| `ohcompat_a` | `compat.img` (section 10.2) | `39f7abc3ebc578b027b28ec541e23206ec2811011baca21f7638d412b4ea8012` | fastbootd, 2026-11-29 |
| `userdata` | OpenHarmony's data, moved there from `ohdata_a` (section 10.4) | | `move_data.sh`, 2026-11-29 |
| `ohdata_a` | made empty at the first install; OpenHarmony's data until the move; the spare since | | fastbootd, 2026-11-28 |

The partitions with a hash were read back on the phone after they were written and hash to
these images (`ohcompat_a` in 328 pieces of 1 MiB). The images are kept outside the
repository. Until section 10 the phone had a boot image of the first session on `boot_a`
(46833664 bytes, `59674080…8d33b1`) and `vendor-bridge8-camera.img`
(`f2451509…6d9a77`) on `ohvendor_a`. From section 10 until 2026-11-30 it had
`system-gpu.img` (`e8f417d7…fadbbc`) and `vendor-bridge11-layout.img` (`67385e77…6ae132`).

How each was made, step by step:

- system: `system.img` of the build → `adapt-system.sh` → changed by hand in the first
  session (section 4.3; it had also set `GALLIUM_DRIVER=softpipe` for the render service
  in `/system/etc/init/graphic.cfg`) → `make_delta.py` → the one block of `graphic.cfg`
  put back to the build's own, written on the running phone with `dd` by hand →
  `patch_image.py` with the GPU libraries (`system-gpu.img`) → `patch_image.py` with a
  first pair of corrected Camera packages (`system-cam1.img`, `1aed88fd…a50d42`, 35 changed
  blocks) → `patch_image.py` with the final pair and the rebuilt `libutils.z.so`
  (`system-cam2.img`, 5942 changed blocks: this time the three files went into free blocks,
  section 7).
- vendor: `build-vendor.py` in one of its versions → changed by hand in the first session
  (section 4.4) →
  `vendor/build_vendor.py` → `patch_image.py` with the GPU libraries → `patch_image.py`
  with the composer as it was with patch `0007` and the new `larry-touchd` →
  `patch_image.py` with the composer of section 4.6 (`vendor-bridge6-plane-detach.img`,
  `692ff288…ab904f`) → `patch_image.py` with the camera layer of section 4.9, in two
  steps (`vendor-bridge7-camera.img`, then `vendor-bridge8-camera.img`) → `patch_image.py`
  with the seven files of section 10.3 (`vendor-bridge11-layout.img`) → `patch_image.py`
  with the six files of the encoder and the half turn (`vendor-bridge12-venc.img`,
  `103f8fd2…140667`, 61 changed blocks: the camera driver and daemon, the encoder library,
  `larry-camera-host.sh`, `larry-bridge.sh`, `ueventd.config`) → `patch_image.py` with
  `larry-guard.sh` (`vendor-bridge13-guard.img`, 8 changed blocks).

### 4.8 How far the scripts alone get

Measured on 2026-11-29: both images were made again from the two images of the first
install with scripts of this repository only (`vendor/build_vendor.py`,
`gpu/add-vendor-dir.sh`, `devmode/make_delta.py`, `common/tools/patch_image.py`) and
compared file by file with the images on the phone. The first install's system image is
what `adapt-system.sh` gives. Its vendor image comes from an earlier `build-vendor.py`
(section 4.4), so the script as it is here is not part of this measurement.

- vendor image: all 360 entries of the phone's image are there, with the same SELinux
  labels. Content differs in `libdisplay_buffer_vendor.z.so` (section 4.4), in
  `bin/pd-mapper` (build variant) and in one comment line of `bin/larry-guard.sh`. The mode
  differs on three files.
- system image: content differs in `powermgr.para` and `libpowermgrservice.z.so`, the
  directory `lib64/dri` is missing, and `libEGL_mesa.so` has mode 644 instead of 755
  (section 4.3).
- boot image: the first stage (section 4.2).

A phone with exactly these differences has not been booted. Images rebuilt from the same
inputs are equal file by file but not bit by bit: `debugfs` stamps the time on what it
writes.

The comparison was made with the vendor image that was on the phone at that time
(`vendor-bridge5-keep-powered.img`). The image on the phone now differs from that one in the
composer library of section 4.6, in the 17 entries of the camera layer, which was
rebuilt and compared on its own (section 4.9), in the files of section 10.3 and in the
files of 2026-11-30 (section 4.7). Of those last ones the encoder library and the camera
driver were built again from this repository and compared (sections 4.9 and 4.10); the
scripts and configuration files are the files of `vendor/stage/` and `camera/vendor/`.
The system image differs in addition by the three files of section 4.3, steps 4 and 5.

### 4.9 The cameras

A layer on top of the vendor image of section 4.4: the daemon that runs the phone's own
Android camera library, OpenHarmony's driver library for it, their start scripts and
configuration. [`../camera/README.md`](../camera/README.md) says how the parts fit together,
which way up the pictures stand and why, what was checked on the phone and what is missing
(nobody has looked at the camera since the changes of 2026-11-30).

```sh
# 1. the Android side and two test programs, on the development host
sh ports/larry/camera/build.sh larry_camd camprobe

# 2. the driver library and the service-level test program, on the build machine
#    (the driver compiles venc/larry_venc.c in: KERNEL_SRC for two headers of the video driver)
OH_ROOT=OH_ROOT KERNEL_SRC=KERNEL_SRC python3 ports/larry/camera/vdi/build_vdi.py
OH_ROOT=OH_ROOT python3 ports/larry/camera/tools/build_ohcam.py
#    bring vdi/out/libcamera_host_vdi_impl_1.0.z.so to camera/out/ of the checkout of step 1

# 3. the files as they lie in the image, and the image
HCGEN=HC_GEN sh ports/larry/camera/stage.sh WORK/camera-stage
python3 common/tools/patch_image.py VENDOR.img VENDOR-camera.img WORK/camera-stage \
    "bin/=u:object_r:vendor_bin_file:s0,lib64/=u:object_r:vendor_lib_file:s0,etc/=u:object_r:vendor_etc_file:s0,sys_prod/=u:object_r:vendor_etc_file:s0"
```

1. `build.sh` compiles for Android, not for OpenHarmony: the daemon runs on the phone's
   own C library inside the Android root directory. It needs the sysroot of an Android NDK,
   the Android camera HAL headers and three libraries copied from the phone to link
   against; [`BINARIES.md`](BINARIES.md), section 7, lists them. **Done as written** in the
   port's working directory. The sources here are those sources byte for byte; the copy
   here was not run.
2. Both scripts repeat the compiler and linker flags the OpenHarmony build recorded for a
   library of its own (the camera host service; the camera framework's JS binding) and
   write under their own directory only. **Done as written** in the port's working
   directory on the build machine. `build_vdi.py` was run again from the copy here on
   2026-11-30: its library equals the one on the phone except for the 16 bytes of the
   build identifier, which covers the name of the directory it was built in.
   `build_ohcam.py` was not run from here.
3. `HC_GEN` is OpenHarmony's HDF configuration compiler, built from
   `drivers/hdf_core/framework/tools/hc-gen` of the tree. `stage.sh` also makes the image's
   `etc/init/hdf_devhost.cfg`: the bridge layer's file with the camera host added.
   `VENDOR.img` has to carry the bridge layer as it is in this repository: its
   `larry-bridge.sh` starts the daemon and mounts the `sys_prod` directory where
   applications find it, and its `product_larry.para` has the parameter that lets the
   user's storage come up without `hmdfs` (the Camera application waits for the media
   library, which waits for that storage). **Done as written** with the copies here on
   2026-11-29, on the outputs of steps 1 and 2 from the working directory: `stage.sh` gives
   the 11 files of the stage the phone's image was made from, byte for byte, and
   `patch_image.py` with that stage and the two bridge files on
   `vendor-bridge6-plane-detach.img` gives an image whose 374 entries all equal
   `vendor-bridge8-camera.img` in type, mode, owner, size, content and SELinux label.

On the phone the layer went on in two steps with the loop of section 7:
`vendor-bridge7-camera.img` (63 changed blocks: everything but the next three) and
`vendor-bridge8-camera.img` (20 more: the capability file for the Camera application, the
`sys_prod` mount in `larry-bridge.sh`, and the driver-host file as `stage.sh` writes it,
with the camera host last). No library of a running critical service is replaced, so
nothing was frozen for the write.

On 2026-11-30 the layer changed with the encoder and the half turn of the back camera's
pictures (`vendor-bridge12-venc.img`, section 4.7): a new driver library and daemon, and
`larry-camera-host.sh` with the line that names the cameras whose frames are turned. Those
files went into the image from a stage made by hand; `stage.sh` gives the same files, and
was not run again for it.

Check after the boot, besides section 6 (the test programs are sent by hand, to
`/data/local/tmp/camera`):

```sh
hdc -t SERIAL shell 'tail -3 /dev/.larry.log; grep ready /data/log/larry/larry-camd.log | tail -1'
hdc -t SERIAL shell 'acm dump -i 100 | grep Verified; mount | grep -e " /sys_prod " -e " /storage/media/100/local "'
hdc -t SERIAL shell /data/local/tmp/camera/ohcam-test          # the cameras the camera service offers
hdc -t SERIAL shell /data/local/tmp/camera/ohcam-test 0 2 1    # back camera: 2 s of preview, one photo
```

`ohcam-test` prints numbers about the frames and the photo and keeps no picture. On the
boot that was checked the daemon was started 12.8 s into the boot and had its two cameras
at 18.9 s.

### 4.10 The video encoder

The phone's hardware H.264 encoder, used from its kernel driver: by the camera driver for
the Camera application's recordings (it is compiled into the driver library of section
4.9), and by a small library that OpenHarmony's codec service opens by name.
[`../venc/README.md`](../venc/README.md) says why this build had no encoder, how the parts
fit together, what was checked and what the limits are.

```sh
# on the development host
OHOS_SDK=OHOS_NDK KERNEL_SRC=KERNEL_SRC OH_SRC=OH_ROOT sh ports/larry/venc/build.sh
#   -> venc/out/libavcenc_ohos.z.so and four test tools
sh ports/larry/vendor/stage-binaries.sh     # puts it into vendor/stage/lib64/passthrough/indirect/
```

The kernel source and the OpenHarmony tree are read for three interface headers, which are
not copied into this repository. In the vendor image the library needs two more things,
both in `vendor/stage/`: the rule in `etc/ueventd.config` and the lines in
`bin/larry-bridge.sh` that give the encoder's device node to the camera host and to the
group of the codec service.

**Done as written** with the copy here on 2026-11-30: the library is the one in the image
on the phone, byte for byte. Check after a boot (the tools are sent by
`tools/push_test_tools.sh`):

```sh
hdc -t SERIAL shell 'ls -l /dev/video33'                                    # camera_host vcodec, rw-rw----
hdc -t SERIAL shell /data/local/tmp/venc/oh-venc-test list                  # the encoders the codec service offers
hdc -t SERIAL shell 'cd /data/local/tmp/venc && ./oh-venc-test buffer 1280 720 45 out.h264 -'
#   45 pictures in, 45 access units out; the service's log names "larry-venc: hardware encoder"
```

## 5. The first flash, through fastboot

`IMAGES` has to hold exactly these names, and their hashes:

```sh
cd IMAGES && shasum -a 256 boot-oh7-larry.img system-larry.img vendor.img data.img > SHA256SUMS
```

With the phone in the bootloader's fastboot mode, LineageOS's boot image still on `boot_a`,
and slot A active:

```sh
python3 ports/larry/platform/flash-platform.py --serial SERIAL --images IMAGES --backup BACKUP
```

What it does, in order:

1. checks the hashes of the four images and that `BACKUP` is a capture of a CPH2513 on
   slot A;
2. in the bootloader: product `holi`, current slot `a`; then `fastboot reboot fastboot`,
   which starts fastbootd from the LineageOS boot image;
3. in fastbootd: current slot `a`, no snapshot update pending, `super` 12884901888 bytes,
   `boot_a` as large as the saved image;
4. creates `ohroot_a`, `ohvendor_a` and `ohdata_a` with the sizes of the images, or checks
   that they exist with exactly those sizes;
5. flashes the three images with `fastboot -S 32M flash`. On a later run it leaves an
   `ohdata_a` that was already initialised alone;
6. `fastboot reboot bootloader`, checks again, flashes `boot-oh7-larry.img` to `boot_a`, and
   reboots.

From step 6 on the phone starts OpenHarmony. LineageOS's partitions are all still there, and
its boot image is in `BACKUP`.

Status: **done as written** on 2026-11-28 with the first image set: the system image straight
from `adapt-system.sh`, the vendor image from an earlier `build-vendor.py`, the boot image
with the plain first stage. The install log shows the steps above, and what `-S 32M` is
for: a first attempt with 256 MB pieces failed at the second piece of the system image
(`usb_write failed`); in 32 MB pieces all 68 went through.

That image set did not get as far as a picture. Nothing was seen of its first boot
(section 4.2). In the boots the first session then observed with its reporting first
stage, OpenHarmony's init ran both of its stages, loaded the security policy and started
`foundation` and `render_service`, and the phone rebooted after the renderer failed
during EGL setup. The first picture came later in that session, after it had put in, by
hand, the display patches of section 4.6, the buffer library of section 4.4 and a
software renderer.

With the images of section 4 it was **not run**. The phone's later images arrived another
way: test flashes of the first session with scripts of its own, one block through
`devmode/apply.py`, and then the loop of section 7.

Running it again on a phone that already has OpenHarmony needs one step first: step 2 only
reaches fastbootd while the LineageOS boot image is on `boot_a`, so flash `BACKUP/boot_a.img`
there before. **Not run** in this form.

## 6. The first boot

What a good boot looks like, from the boots that were observed:

- OpenHarmony reported its boot complete between 33.5 and 35.6 seconds of kernel uptime in
  the four boots the first session's record gives a figure for (software rendering).
- With the bridge images, `reboot_oh.py` reported the shell usable 30 or 31 seconds after
  `fastboot reboot` on each of the seven reboots it timed on 2026-11-29. The tool waits until
  the phone has been up for more than 22 seconds, because the hdc daemon answers once
  earlier in the boot and USB is then set up again.
- The bridge writes its progress to `/dev/.larry.log`. On the boot of 2026-11-29 that the
  check below was recorded on: Android partitions mounted and 412 firmware files linked at
  5.7 s, sound card at 11.0 s, sensor daemon at 11.9 s, `wlan0` at 14.8 s.

Check it from the host:

```sh
hdc list targets                                   # the serial number shows up
hdc -t SERIAL shell cat /dev/.larry.log
OHOS_NDK=OHOS_NDK OH_ROOT=OH_ROOT KERNEL_SRC=KERNEL_SRC ports/larry/build-ndk.sh   # test tools, once
SERIAL=SERIAL sh ports/larry/tools/push_test_tools.sh
SERIAL=SERIAL sh ports/larry/tools/check_drivers.sh        # "quick" as argument: first five parts only
```

`check_drivers.sh` prints the boot log, the state of the DSPs and the modem, the services
and driver hosts, device nodes and the clock, and then exercises the sensors, the vibrator
and Bluetooth through OpenHarmony's own services. **Done as written**, after every boot of a
new image on 2026-11-29; the copy here was run on the phone in its `quick` form.

None of this says whether the glass shows the picture. A screenshot is drawn again by the
render service, and the scan-out buffer (`fbdump`) is what is sent to the panel, not what
the panel shows. Since 2026-11-29 there is a check that needs nobody at the phone:
`tools/tp_picture.sh` on the phone, with `common/tools/fbpaint.c`, `tools/panel_cycle.sh` and
`tools/tp_picture.py`, reads the touch sensor's raw capacitance map while patterns are
painted into the scan-out buffer. It was measured in both states, with a picture on the
glass and without, and tells them apart; known issue 1 of [`../README.md`](../README.md)
has the figures and the commands. `push_test_tools.sh` above puts its three files on the
phone.

Then reboot once through the bootloader (section 7, step 3) so that the try counter of
slot A is full again: the first boot has used one of seven (section 8.1).

If no hdc target appears, there is nothing on the phone to look at from the host with the
boot image as the scripts build it. `devmode/watch.py OUT_DIR` waits for the target and, with
the first session's boot images only, saves their USB boot report. The way back is section 8.

## 7. Every change after that, without touching the phone

Once OpenHarmony runs with an hdc shell, images are changed from the host and written from
the running phone. Nobody has to press a key. This is development tooling, not an update
mechanism.

```sh
export SERIAL=SERIAL

# 1. make NEW.img from OLD.img, the image that is on the phone now
python3 common/tools/patch_image.py OLD.img NEW.img STAGE_DIR [LABEL_FOR_NEW_FILES]
#    (the label for all new files, or one per directory: "bin/=LABEL,lib64/=LABEL")
#    or, for the whole bridge layer:  python3 ports/larry/vendor/build_vendor.py BASE.img NEW.img

# 2. write the blocks that differ, from the running phone
python3 ports/larry/tools/sync_image.py ohvendor_a OLD.img NEW.img [--freeze PROCESS]
#    (or ohroot_a for the system image)

# 3. reboot through the bootloader, with the guard
python3 ports/larry/tools/reboot_oh.py --guard

# 4. check
sh ports/larry/tools/check_drivers.sh
```

1. `patch_image.py` replaces or adds the files of `STAGE_DIR` in a copy of an image. A file
   that exists keeps its mode, owner and label. A new file gets mode 0755 if the staged
   file is executable and 0644 otherwise, and a directory that is missing is created with
   the label of its parent. `STAGE_DIR` is laid out like the image.

   Since 2026-11-30 a replaced file is written into free blocks under a temporary name
   and takes the old file's name afterwards; the tool then checks that every block of the
   old file still holds what it held, and gives no image if one does not. So the old file's
   content stays where it was, and a phone that runs from the old image goes on reading
   intact files while step 2 writes the new blocks beside them. Before that change a
   replaced file was overwritten where it lay, which is what `--freeze` in step 2 is for.
2. `sync_image.py` reads from the phone where the partition lies inside `super` (the
   mappings of `loop4` and `loop5`), and then:
   - the partition on the phone must hash to `OLD.img`, or nothing is written;
   - the 4 KiB blocks that differ go to `/data/local/tmp/sync` and are written with `dd`
     through `/dev/block/oh-super`;
   - the caches are dropped, the whole partition is read back, and it must hash to
     `NEW.img`.

   The partition stays mounted while this runs, and the kernel goes on serving old blocks
   from its cache: **reboot right after**. `--freeze PROCESS` stops a process just before the
   write. It is for a write that replaces libraries a critical service has mapped: the
   service would crash on the changed pages, and five crashes of a critical service make
   init reboot the phone. The port froze `render_service` for the GPU libraries and
   `composer_host` for the composer. With images from the `patch_image.py` of 2026-11-30
   nothing was frozen, not even for `libutils.z.so`, which nearly every process has mapped:
   the phone ran on for the half minute until its reboot, and came up.

   `OLD.img` has to be the very file that is on the phone. A rebuild from the same inputs
   will not do (section 4.8). Keep every image that has been on the phone.
3. `reboot_oh.py` asks OpenHarmony to reboot to the bootloader, runs `fastboot set_active a`
   there (section 8.1), and boots again. With `--guard` it first creates
   `/data/larry-guard-armed` on the phone. While that file is there, `larry-guard.sh` in the
   vendor image sends the phone to the bootloader by itself if no host has removed the file
   three minutes into the boot, and at once on a second boot. The tool removes the file as
   soon as the shell answers. `--hold` leaves it armed, for an image that may come up and
   then die; remove it within three minutes:
   `hdc -t SERIAL shell 'rm -f /data/larry-guard-armed /data/larry-guard-booted; sync'`.

   The guard's way to the bootloader is `reboot bootloader`, a program of the system image
   that needs that image's libraries. Since `vendor-bridge13-guard.img` it waits 20
   seconds after that command and, if the phone is still up, calls
   `/vendor/bin/larry-reset bootloader`, which needs the C library alone. That is for a
   system image whose libraries are what broke: then neither `reboot` nor the hdc daemon
   starts. A broken C library is beyond it, which is one reason that library is not
   changed with nobody at the phone (section 9).
4. Section 6.

Status: **done as written** on 2026-11-29. Eight vendor images and one system image went onto
the phone this way: 0.08 to 0.4 MiB of changed blocks for a change in the bridge layer, the
composer or the cameras, 24.1 and 23.8 MiB for the two GPU images. Every one of those boots came up. The guard was armed
each time and did not have to act. It acted later the same day, on the test images of
section 10.3: once the return after three minutes, when nobody had removed the file, and
twice the return on a second boot, out of a reboot loop. One more loop ran without it,
because the file had been removed as soon as the shell answered, 39 seconds into a boot
that died seconds later; it was ended from the host in one of the few seconds in which the
shell answers during each round (`hdc shell /vendor/bin/larry-reset bootloader`). So with
`--hold`, watch a new image for about 100 seconds before the file is removed: the critical
services alive, and no `critical service crashed` in the kernel log.

On 2026-11-30 two system and two vendor images went on the same way, in two reboots
(section 4.7): 0.03 to 0.2 MiB of changed blocks for three of them and 23.2 MiB for
`system-cam2.img`. Both boots came up, with the shell 30 seconds after the reboot command;
the guard was armed with `--hold`, taken off by the host at 100 seconds, and did not have
to act. Its second way to the bootloader was run as a dry test on the phone: a copy of
the script with flag files of its own, the waits shortened and the two reboot commands
replaced by lines that only report, in four cases (not armed; armed with no host; second
boot; disarmed in time). `larry-reset bootloader` itself has been used from the shell
(above); the guard calling it has not happened.
What `reboot_oh.py` does when the phone comes back in
the bootloader instead of booting, and the refusals of `sync_image.py` (the phone does not
hold `OLD.img`, wrong image size, mapping not on `super`), were tested against a stand-in
for the phone: stub `hdc` and `fastboot` programs and a file in place of `super`.

Of the copies in this repository: `sync_image.py` was run on the phone on 2026-11-29, read
the three mappings (`loop4`: 5292163072 + 2684354560, `loop5`: 7976517632 + 209715200, both
on `/dev/block/oh-super`) and stopped at "phone already has NEW". `check_drivers.sh quick`
ran. `reboot_oh.py` was run only as far as its argument check.

On 2026-11-30 `sync_image.py` was split in two: `tools/sync_image.py` keeps what is the
N30's (the two partitions and where the phone has them mapped), and the compare, the write
and the check moved to `common/tools/sync_image.py`, shared with the other models. **The
split copy has not been run on this phone.** Against a stand-in of the same kind (a stub
`hdc`, a file in place of `super`) it makes the same hdc calls, sends the same bytes and
prints the same lines as the copy before it, in 16 cases
(writes, `--freeze`, the refusals, a transfer that fails or arrives damaged), and the
shared part wrote and verified a scratch loop device on a OnePlus 6.
`tools/backup_parts.py` and `tools/fps_probe.py` were split the same way and have not been
run on this phone since either; against that stand-in they make the same calls and print
the same lines as before (four and three cases).

The two scripts in the vendor image have switches of their own, files that the hdc shell can
create: `/data/larry-skip-modem` (no modem, no Wi-Fi), `/data/larry-skip-wlan`,
`/data/larry-skip-sensors`, `/data/larry-skip-camera` (the camera daemon is not started),
`/data/larry-skip-gpu` (the GPU's device node stays closed, and
Mesa falls back to its software path, which is far too slow to use and only keeps the
system drawing). And a breaker: if a boot dies in its first 40 seconds, the next one skips
the whole driver bridge and the GPU once, so the phone comes up and can be looked at. The port's
logs show none of these switches, nor the breaker, in action on the phone: treat them as
untested.

## 8. Ways back

### 8.1 The slots and the try counter

What the phone showed, in the order it was learned:

- The bootloader clears a slot's flags when that slot's boot partition is flashed:
  `fastboot flash boot_b` in section 10 took slot B from "successful, seven tries" to "not
  successful, seven tries". That is how slot A lost its flag at the first install.
  `fastboot set_active`, in the bootloader or in fastbootd, gives seven tries and "not
  successful" as well.
- So since 2026-11-29 neither slot is marked "successful", and there is no command of
  fastboot that marks one.
- While slot B was still marked successful, a boot of slot A that did not pass through
  `fastboot set_active a` took one of its seven tries (seven to six, read on 2026-11-29),
  and in the first session slot A ran out once (section 8.2).
- Since slot B lost its flag the counter of slot A has not moved: it read seven before and
  after each of the plain reboots that were looked at, three of them in a row at the end of
  section 10, with the flags read from the partition table itself. Why is not known; nobody
  here has read this bootloader's code. **Do not rely on it.**
- `reboot_oh.py` runs `fastboot set_active a` on every reboot it does, which puts the
  counter back to seven whatever it was. **Done as written**, on every reboot of 2026-11-29.
- If the counter does run out: the phone ends up in the bootloader's fastboot mode or on
  slot B (section 8.2). `fastboot set_active a` and `fastboot reboot` from a computer bring
  slot A back.
- The flag is one bit in the partition table of the boot storage unit: bit 54 of the
  attribute field of the `boot_a` entry (bits 48 and 49 priority, 50 active, 51 to 53 the
  tries, 55 unbootable). The unit was `/dev/block/sde` on most boots and `/dev/block/sdd` on
  one: find it through the link `/dev/block/by-name/boot_a`. `check_drivers.sh` prints the
  decoded flags of both slots. [`slot_flag.py`](../../../common/tools/slot_flag.py) (in
  `common/tools`) works out, from a dump and without writing anything, the four blocks that
  would set the flag. On a OnePlus 6, where the flag was set on the phone with `sgdisk`, the
  four blocks it works out from a copy of the table from before are byte for byte what
  `sgdisk` wrote. On this phone they
  have **not** been written: a damaged table there cannot be repaired over fastboot. That
  is the owner's decision. Android set this flag from its boot-control service after a
  good boot; an OpenHarmony-only phone has nothing that does, and every later
  `fastboot flash boot_a`, which each fastbootd session of section 8.3 needs twice, would
  clear it again.

### 8.2 Slot B is not a way back into Android

Since section 10, `boot_b` holds the same OpenHarmony boot image as `boot_a`, so that no
slot starts an Android that has no system and no data left. Slot B has **not been
booted**: the first stage reads slot 0 of the table of `super` and the `_a` names whatever
the slot, and the `vendor_boot` and `dtbo` of slot B are those of slot A (below), so it may
well start the same OpenHarmony, but nobody has seen it.

What was known about slot B before that. The port's notes called it "LineageOS". The
evidence did not support relying on that:

- Nobody watched a boot of slot B during the port.
- The bootloader reports slot B as successful, bootable, with seven tries. Its `dtbo`,
  `vendor_boot`, `abl`, `xbl` and `xbl_config` are byte for byte those of slot A. Its boot
  image is not the one that was on `boot_a` under LineageOS.
- The partition table of `super` saved on 2026-11-29 lists the same nine `_a` partitions in
  both of its copies and no `_b` partition at all. An Android started from slot B has no
  system partition to mount.
- The one time slot A ran out of tries, in the first session, its record says that the
  bootloader then reported slot B active, slot A unbootable and no tries left on A, and
  that selecting A again gave the seven tries back. It does not say that anything booted
  from slot B.
- Before the install it was no different. The first session's record says of the capture
  of 2026-11-27 that the slot B entries of `super` lie on the same sectors as slot A's
  (`system_b` and `odm_a` both start at sector 2048), so slot B had no system of its own
  then either.

So if the phone ends up on slot B: get it into the bootloader's fastboot mode (by hand if
it does not go there itself; the key combination is not in the port's records) and run
`fastboot set_active a`.

### 8.3 OpenHarmony does not come up, or comes up broken

In the order to try:

1. The guard, if it was armed: the phone is in the bootloader by itself within three
   minutes (section 7: it did so three times, on test images of section 10.3).
2. If there is a shell: write the previous image back with `sync_image.py`, with the two
   images swapped, and reboot. **Not run** on the phone in that direction; against the
   stand-in of section 7 it gave the old image back.
3. From the bootloader, without a shell. The bootloader's own fastboot cannot write
   `ohroot_a` or `ohvendor_a`; fastbootd can, and it is in the LineageOS boot image:

   ```sh
   fastboot -s SERIAL flash boot_a BACKUP/boot_a.img        # LineageOS boot image, for its fastbootd
   fastboot -s SERIAL reboot fastboot
   fastboot -s SERIAL -S 32M flash ohvendor_a GOOD-VENDOR.img    # and/or ohroot_a
   fastboot -s SERIAL reboot bootloader
   fastboot -s SERIAL flash boot_a OH-BOOT.img              # the OpenHarmony boot image again
   fastboot -s SERIAL set_active a
   fastboot -s SERIAL reboot
   ```

   [`devmode/apply.py`](../devmode/apply.py) does exactly these steps for one small sparse
   image, with checks before each and with the OpenHarmony boot image put back if a step
   fails. **Done as written** with it once, on 2026-11-28, for the developer-mode block
   (4 KB). With a whole vendor image the sequence was run three times on 2026-11-29, each
   time to put `vendor-bridge8-camera.img` back after a test image of section 10.3 had sent
   the phone to the bootloader: about a minute and a half from the bootloader to the
   OpenHarmony shell. The LineageOS boot image is only used for its recovery here.
   Android is not started, and after section 10 it could not be.

Older images that have run on this phone, newest first:

| System + vendor | What it is | Ran on the phone |
|---|---|---|
| `system-cam1.img` + `vendor-bridge12-venc.img` | video recording and the half turn; the Camera application's recording table still the stock one (a recording is marked "turn 270" where it needs 90), stock `libutils.z.so`, the guard without its second way | 2026-11-30, 00:40 to 01:03, one boot |
| `system-gpu.img` + `vendor-bridge11-layout.img` | OpenHarmony only (section 10), cameras with preview and photos; no encoder, the stock Camera application | 2026-11-29, 19:46, to 2026-11-30, 00:40 |
| `system-gpu.img` + `vendor-bridge5-keep-powered.img` | GPU, with the composer that never powers the panel down: screen off is backlight off only | 2026-11-29, 12:18 to 13:52, one boot |
| `system-gpu.img` + `vendor-bridge4-gpu.img` | GPU, with the composer that powers the panel down and leaves its plane attached: after the first screen-off the glass stays black until a reboot | 2026-11-29, 02:56 to 12:18, two boots |
| `system-llvmpipe.img` + `vendor-bridge3.img` | software rendering (llvmpipe), with the same composer | 2026-11-29, about ten minutes |

The port's notes name `system-llvmpipe.img` + `vendor-bridge4.img` as the software-rendering
pair. `vendor-bridge4.img` itself was never on the phone, only its GPU variant was.

A vendor image built on `vendor-bridge4` or anything older brings the black panel back, and
one built on `vendor-bridge5-keep-powered` never powers the panel down. Every later vendor
image has to start from `vendor-bridge6-plane-detach` or carry its two files
(`lib64/libdisplay_composer_vendor.z.so`, `bin/larry-touchd`).

### 8.4 Back to LineageOS

For a phone that has OpenHarmony beside Android (sections 3 to 9):

```sh
fastboot -s SERIAL flash boot_a BACKUP/boot_a.img
fastboot -s SERIAL set_active a
fastboot -s SERIAL reboot
```

Nothing of LineageOS's own is changed by that install: its logical partitions, its
`userdata` and its vendor boot image are as they were, and the three OpenHarmony partitions
are extra entries in the table.

Status: writing the saved `boot_a` back booted LineageOS twice on 2026-11-28, **before**
OpenHarmony's partitions were created. It was **not run** after that. That LineageOS still
boots with the three extra partitions in `super` follows from the above and was never
tested.

After section 10 there is no LineageOS on the phone to go back to: its system partitions
are deleted and its data erased. Getting it back means installing it again. The capture of
section 2.1 holds its boot image and a copy of `super`; restoring from them was never
tried.

## 9. Limits that were kept, and why

- **Partitions that are never written**: the modem's storage (`modemst1`, `modemst2`, `fsg`,
  `fsc`), the OPLUS copies of it (`oplusdycnvbk`, `oplusstanvbk_a`, `oplusstanvbk_b`) and
  `persist`. They are the only copy of the radio calibration, the phone's identity and the
  sensor calibration. The modem's storage service runs on copies in RAM, so what the modem
  writes is gone at the next boot. The sensor daemon gets a copy of its registry in `/data`,
  made once from `persist` mounted read-only. The phone's driver and firmware partitions
  (`vendor_a`, `odm_a`, `vendor_dlkm_a`, `modem_a`, `bluetooth_a`, `dsp_a`) are mounted
  read-only and nothing here writes them. Section 10 deletes Android's system partitions
  and erases its data: that is its purpose, and it touches none of the partitions of this
  paragraph.
- **The partition table of the boot storage unit** is not written (section 8.1).
- **A new kernel or first stage is not flashed with nobody at the phone.** `fastboot boot`
  does not exist here, so it has to go to `boot_a`. If it hangs there is no shell, the
  guard cannot act (it is a script inside OpenHarmony), and only the keys lead to the
  bootloader. Two boot images were flashed unattended on 2026-11-29, and neither was new:
  the LineageOS boot image of `BACKUP`, each time its fastbootd was needed, and the
  OpenHarmony boot image of section 4.2, whose kernel, ramdisk and mapping program are
  the ones that had been starting the phone all along, without the reporter around them.
- **The C library of the system image is not changed with nobody at the phone.** Every
  program needs it, the guard's last resort included (section 7). It is why the missing
  system call of section 4.3, step 5, was worked around in the one library that could be
  rebuilt and tested beside the running one, and not in the C library, where one change
  would have covered every caller.
- **The kernel does not suspend.** `larry-bridge.sh` takes the wake lock `larry_no_suspend`
  at boot and never releases it. Nothing has shown that this kernel resumes under
  OpenHarmony, and a phone that does not come back needs a hand. Screen off and on is
  therefore not suspend and resume.
- **SELinux is permissive**, with OpenHarmony's policy loaded. Nothing was tested in
  enforcing mode.
- **The sync tool is not an update mechanism.** It writes blocks under a mounted file
  system and depends on a reboot right after. The port has no tested in-system update.

## 10. OpenHarmony only: Android off the phone

Sections 3 to 9 leave LineageOS on the phone, unused. This section takes it off: Android's
system partitions, its data and its boot images go, and OpenHarmony's data move to the
phone's own data partition. It was done on the port's phone on 2026-11-29, from the host,
with nobody touching the phone. **Every step of it destroys something of Android's, and
there is no way back on the phone afterwards** (section 8.4).

### 10.1 What changes

| | Beside Android (sections 3 to 9) | OpenHarmony only |
|---|---|---|
| `boot_a` | OpenHarmony | OpenHarmony |
| `boot_b` | a LineageOS boot image | the same OpenHarmony boot image |
| `/data` | `ohdata_a`: 1.5 GiB inside `super` | `userdata`: 104 GiB. `ohdata_a` stays as a spare |
| the C library and native libraries that the phone's own driver programs are linked against | `system_a`: Android's whole system partition, 1.1 GiB | `ohcompat_a`: an extract of it, 328 MiB |
| `system_a`, `system_ext_a`, `product_a` | Android's | deleted |
| Android's data in `userdata` | untouched | erased |

`super` afterwards, as `larry-lp` prints it on the phone:

| Partition | Byte offset in `super` | Bytes | What |
|---|---|---|---|
| `odm_a` | 1048576 | 578146304 | the phone's own: calibration and configuration of its hardware |
| `vendor_a` | 4898422784 | 383209472 | the phone's own: firmware, hardware libraries, driver daemons |
| `vendor_dlkm_a` | 5281677312 | 10174464 | the phone's own: kernel modules |
| `ohroot_a` | 5292163072 | 2684354560 | OpenHarmony system image |
| `ohvendor_a` | 7976517632 | 209715200 | OpenHarmony vendor image |
| `ohdata_a` | 8186232832 | 1610612736 | the spare for `/data` (section 10.5) |
| `ohcompat_a` | 9796845568 | 343932928 | the compat image (section 10.2) |

About 4 GiB between `odm_a` and `vendor_a` and 2.5 GiB at the end of `super` are free.

What is left of Android: the three driver partitions above and the firmware partitions
(`modem_a`, `bluetooth_a`, `dsp_a`), unchanged and read-only as before; `vendor_boot_a`,
`dtbo_a` and the `vbmeta` partitions, which the bootloader reads; and the 1726 files of the
compat image. No application framework, no runtime, no application: nothing that could
start as Android. The closed driver programs of the phone (the sensor daemon, the camera
library and what they load) are Android programs and still run, inside the root directory
that `larry-android-root.sh` builds for them.

### 10.2 The compat image

```sh
# on Linux as root, with loop devices (a privileged container will do).
# ANDROID_SYSTEM.img: the phone's system_a, all 1179963392 bytes of it
sh ports/larry/compat/build_compat.sh ANDROID_SYSTEM.img WORK/compat.img WORK/compat-files.txt
```

[`compat/build_compat.sh`](../compat/build_compat.sh) copies out of Android's system image
what a native Android program needs to start and nothing else: every entry of Android's
root directory (the mount points and links such a program expects, the directories
empty), and `/system/bin`, `/system/lib64`, `/system/etc` and `/system/usr` in full, with
owner, mode, time and SELinux label as they are. It leaves out the application framework,
the applications, the runtime packages (`apex`), fonts, media and the 32-bit libraries. It
then checks its own work: one archive made from each side, of everything that is not a
symbolic link, has to come out byte for byte the same, and the targets, owners, times and
labels of the links have to be equal.

Status: **done as written**; the copy here is the script that was run. Result: an ext4
image of 343932928 bytes without journal, 1726 files, labelled `ohcompat`. Before it was
flashed it was tried on the running phone in place of the system partition, from a file:
the Android linker resolved the same libraries, from the same paths, for the camera
library, the sensor daemon, the service manager and the other programs of the bridge as it
does on the full system partition. On the phone it has been the base of that root
directory since: sensors and both cameras work on it (section 10.4).

### 10.3 The vendor image for this layout

Seven files of `vendor/stage` make the difference to `vendor-bridge8`:

| File | What it does |
|---|---|
| `bin/larry-lp` | prints where a logical partition lies in `super` ([`vendor/src/larry-lp.c`](../vendor/src/larry-lp.c)); never writes |
| `bin/larry-mounts.sh` | finds the driver partitions by name through `larry-lp`, and mounts `ohcompat_a` under `/vendor/android/system` if there is one, `system_a` if not |
| `bin/larry-android-root.sh` | wording only |
| `etc/fstab.larry` | two lines for `/data`: the spare first, `userdata` over it |
| `bin/larry-data.sh` | runs right after init's mounts and looks which of the two `/data` is |
| `bin/larry-reset` | restarts the phone into the bootloader by the kernel's own call, for the one case where `larry-data.sh` finds no `/data` at all ([`vendor/src/larry-reset.c`](../vendor/src/larry-reset.c)) |
| `etc/init/larry_bridge.cfg` | runs `larry-data.sh` before `larry-mounts.sh` |

```
/dev/block/loop6 /data ext4 nosuid,nodev,noatime wait
/dev/block/by-name/userdata /data ext4 nosuid,nodev,noatime,discard wait
```

How OpenHarmony's init treats these two lines, read from its source and seen on the phone:

- It mounts every line in order and does not look whether something is mounted there
  already. With both mounted, `userdata` is on top and is what `/data` shows; the spare
  sits underneath, where nothing can reach it.
- A line that cannot be mounted is skipped, and the boot goes on.
- Before it mounts an ext4 `/data` it runs `resize2fs -f` and `e2fsck -y` on the device.
  **So this vendor image must not go onto a phone whose `userdata` still holds Android's
  data**: init would let both programs loose on it at every boot. The order of
  section 10.4 erases `userdata` first.
- Right after its own mounts, and before any script of the vendor image runs, init reads
  the access token of every service from a file under `/data`, which it locks for that.

The last point is why the lines have this shape. Three test images ran on the phone:

| `/data` in the test image | What happened |
|---|---|
| no line for `userdata`; `larry-data.sh` mounts it later, or falls back to the spare | init found no token file. Each of 169 services was started without a token, the token service (a critical one) died of it, and init restarted the phone: a loop, well under a minute a round |
| the spare read-only, `userdata` over it | the same loop: init could not lock the token file (`errno 30`, read-only file system) |
| the spare read-write, `userdata` over it | comes up, on the spare while `userdata` is blank and on `userdata` once it holds the data |

The guard of section 7 ended those loops (section 7 has the count), and
`vendor-bridge8-camera.img` went back each time through fastbootd (section 8.3).

### 10.4 The steps, in the order they were done

```sh
export SERIAL=SERIAL BACKUP=BACKUP OH_BOOT=IMAGES/boot-oh7-larry.img COMPAT=WORK/compat.img

# 1. boot_b, the compat partition, Android's data erased
python3 ports/larry/platform/oh_only.py session1 --erase-android-data
hdc -t SERIAL shell 'rm -f /data/larry-guard-armed /data/larry-guard-booted; sync'   # once it is seen to be up

# 2. the vendor image of section 10.3, by the loop of section 7
python3 ports/larry/tools/sync_image.py ohvendor_a OLD.img NEW.img
python3 ports/larry/tools/reboot_oh.py --guard --hold        # watch, then remove the guard file
hdc -t SERIAL shell cat /dev/.larry.log                      # "data: RESCUE: ... holds no ext4 file system"

# 3. the data, from the spare to userdata
hdc -t SERIAL file send ports/larry/tools/move_data.sh /dev/.larry-move.sh
hdc -t SERIAL shell 'nohup sh /dev/.larry-move.sh > /dev/.larry-move.log 2>&1 &'
hdc -t SERIAL shell cat /dev/.larry-move.log                 # until DONE
python3 ports/larry/tools/reboot_oh.py --guard --hold        # /data is userdata now

# 4. Android's system partitions out of super
python3 ports/larry/platform/oh_only.py session2
hdc -t SERIAL shell 'rm -f /data/larry-guard-armed /data/larry-guard-booted; sync'

# 5. check
sh ports/larry/tools/check_drivers.sh
```

1. [`platform/oh_only.py`](../platform/oh_only.py) `session1` leaves OpenHarmony with the
   guard armed, flashes the OpenHarmony boot image to `boot_b`, puts the LineageOS boot
   image on `boot_a` for its fastbootd, creates `ohcompat_a` there and flashes it, erases
   `userdata`, and puts the OpenHarmony boot image back on `boot_a`. Android is not
   started at any point. **It erases Android's data and asks for nothing but its
   argument.** What the phone runs afterwards is unchanged: the vendor image still mounts
   `system_a` and still has `/data` on `ohdata_a`.
2. The new vendor image finds `userdata` blank and comes up on the spare, which is where
   the data were anyway. `larry-data.sh` calls that "rescue" in the boot log.
3. [`tools/move_data.sh`](../tools/move_data.sh) freezes `/data`, copies the spare block
   for block to `userdata`, thaws, checks the copy, grows it to the size of the partition
   and compares it with the live data. It refuses a target that holds any file system.
   After the reboot init mounts `userdata` over the spare.
4. `session2` deletes `system_a`, `system_ext_a` and `product_a` through fastbootd. It
   refuses while there is no `ohcompat_a`.

Status: **done as written** on 2026-11-29 with the working copies of these scripts, which
had the serial number and the paths written into them, in this order and with these
results:

- Session 1 took just under two minutes, from 19:13:29 to 19:15:20. The flash of
  `ohcompat_a` lost the last of its nine pieces to a USB write error once; the script
  stopped there with the phone in fastbootd, the same flash went through at the second
  attempt, and the rest of the session was run by hand with the script's own functions.
  Afterwards the partition was read back on the phone: all 328 MiB equal to the image.
- The vendor image of step 2 is `vendor-bridge11-layout.img`. On the spare the phone ran
  for three and a half minutes: all services up, `check_drivers.sh` as on the boots before.
- The move: 1610612736 bytes in 7.2 seconds, `/data` frozen for 8 seconds; the copy clean
  for `e2fsck`; grown to 27312399 blocks in under a second; 3078 files on both sides, the
  25 picture and video files of the media library among them, and init's token file equal. The
  commands of the check, the growing and the comparison were typed by hand that time;
  `move_data.sh` as it is here does all of it, and ran on the phone afterwards against two
  stand-in images on loop devices, including its three refusals.
- The boot after the move: `/data` on `userdata`, 103 GiB with 613 MiB used, no rescue line.
- Session 2: 72 seconds, from 19:53:51 to 19:55:03.
- After session 2: the DSPs, the modem, the sound card, `wlan0` and all driver hosts as
  before; 15 sensors listed and delivering; the vibrator; a Bluetooth scan with 521
  results; a preview and a photo from each camera through OpenHarmony's camera service
  (`camera/tools/ohcam_test.cpp`); the 25 media files still there. Three plain reboots in a
  row came up, and the slot flags did not change (section 8.1).
- Wi-Fi was only checked as far as the radio: `wlan0` is up and the scans list networks
  on both bands. The one network the phone knows was last joined two hours before
  session 1 and was not among the scan results afterwards, so no connection was made on
  this layout.

Of the copies in this repository: `oh_only.py` takes the serial number, the tools and the
images from the environment and has the new argument; it was run only as far as its
argument check. `move_data.sh`: see above. `larry-lp` and `larry-reset` rebuilt by
`build-ndk.sh`'s commands are bit for bit the two in the phone's image.

For a phone that has no data worth keeping, flashing the empty data image of section 4.4
to `userdata` as well, in the bootloader, and letting init grow it at the first boot,
would do instead of step 3. That was **not run**.

### 10.5 The spare, and what a boot says about its data

`ohdata_a` is not given up. If `userdata` cannot be mounted (erased, damaged beyond what
`e2fsck -y` repairs, or its device node late), the first line of the fstab is what
`/data` shows, and the phone comes up on the data as they were at the move, plus whatever
earlier boots of this kind wrote. It is there so that the phone starts and can be
reached, not as a backup: nothing copies new data to it.

- On `userdata`: `/dev/.larry.log` has no line from `data:`.
- On the spare: the log says `data: RESCUE: ...` with the reason, `/dev/.larry-data-rescue`
  exists, and `/data/log/larry/data-rescue.20.txt`, `.60.txt` and `.150.txt` keep the
  mounts, the processes, the kernel log and the system log at those seconds of the boot.
  `check_drivers.sh` says which of the two it is.
- No `/data` at all: `larry-data.sh` restarts the phone into the bootloader, where a
  computer reaches it.

Status: the boot on the spare is step 2 above, **done** once. The other branches of
`larry-data.sh` (a `userdata` that holds a file system and does not mount, a spare that
cannot be written, no `/data` at all) ran on the phone against stand-ins only: loop
devices, a test directory, and a message in place of the restart. `larry-reset bootloader`
itself was run on the phone, to end a reboot loop from the host (section 7).
