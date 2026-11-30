# Binaries of the Nord N30 port

This repository holds text only: no image, executable, library, firmware file or vendor
blob is committed. This page lists every binary the port puts on the phone, the source it
is built from, the script that builds it and what that build needs from outside the
repository. Sections 5 and 6 list what the port uses from the phone itself without copying
it, and what was left out of the repository; section 7 is the camera layer, and section 8
what came on 2026-11-30: the video encoder, and three files of the system image.

Paths are relative to `ports/larry/` unless they start with `common/`.

The hashes are the first 12 hex digits of the SHA-256 of the file inside the vendor image.
Those of sections 1 and 2 are from `vendor-bridge6-plane-detach.img` (SHA-256
`692ff288…ab904f`; images are kept outside the repository): all but the composer's were
read from the image before it (`vendor-bridge5-keep-powered.img`, `4cfb90be…1bb266`), from
which that one was made by replacing the composer library alone.
`vendor-bridge8-camera.img` (`f2451509…6d9a77`) is that image with the camera layer of
section 7: 17 entries differ, and none of them is a file of the tables in sections 1 to 3.
`vendor-bridge11-layout.img` (`67385e77…6ae132`) adds the seven files of
[`FLASHING.md`](FLASHING.md), section 10.3: two of them are binaries, `larry-lp` and
`larry-reset` in the table of section 1, with the hashes of that image. The image on the
phone now, `vendor-bridge13-guard.img` (`ec2542eb…9c87a56`), differs from it in seven
files: the camera driver and daemon (section 7, with their hashes of now), the encoder
library (section 8), and four text files that are in this repository as they are in the
image (`larry-bridge.sh`, `larry-guard.sh`, `larry-camera-host.sh`, `ueventd.config`).

**Rebuilt: identical** means: built on 2026-11-29 from a copy of this directory with the
scripts as committed (OpenHarmony native SDK 26.0.0.105, API 26, clang 15.0.4, on macOS)
and compared byte for byte with the file in that image. The NDK builds were run a second
time from the committed layout (`ports/larry` beside `common`), with the same result. The
composer was rebuilt on the build machine, with the OpenHarmony tree's own compiler.

## What the builds need

| Variable | What it names | Used by |
|---|---|---|
| `OHOS_NDK` | an OpenHarmony native SDK: the directory with `llvm/` and `sysroot/` | `build-ndk.sh` and every script it calls |
| `OH_ROOT` | the OpenHarmony 7.0 source tree whose `out/fajita` holds the finished build (the OnePlus 6 product: see [`common/README.md`](../../../common/README.md)) | `audio/build_adapter.py`, `sensors/build_oh.py`, `misc/build_oh.py`, `bt/ohtest/build_ohtest.py`, `platform/build_composer.py`, `gpu/build-gpu.sh`, `camera/vdi/build_vdi.py`, `camera/tools/build_ohcam.py`, `system/c_utils/build_utils.py`; the NDK builds read two directories of it (next rows); `venc/build.sh` reads one header of it and calls the tree `OH_SRC` |
| `KERNEL_SRC` | the phone's kernel source (the revision is in [`codex-bringup-record.md`](codex-bringup-record.md)) | `bridge/qcom-daemons/build.sh`: `drivers/net/wireless/ath/ath10k/qmi_wlfw_v01.[ch]`; `venc/build.sh` and `camera/vdi/build_vdi.py`: two interface headers of the video driver under `techpack/video/include/uapi/vidc/media/` |
| `QCOM_SRC` | optional, default `$OH_ROOT/device/soc/qualcomm/sm8150/systemability`: the sources of `qrtr`, `pd-mapper`, `rmtfs` and `tqftpserv` as the OpenHarmony tree carries them | `bridge/qcom-daemons/build.sh`, `gnss/build.sh`, `build-ndk.sh` |
| `ATH10K_SRC` | optional, default `$KERNEL_SRC/drivers/net/wireless/ath/ath10k` | `bridge/qcom-daemons/build.sh` |
| `GNSS_HDI_INCLUDE` | optional, default `$OH_ROOT/drivers/peripheral/location/gnss/hdi_service` (one header, `location_vendor_lib.h`) | `gnss/build.sh` |

`./build-ndk.sh` runs every build that needs only the NDK and those three source
directories. The five builds that compile against the finished OpenHarmony build run where
that tree is; each script's first lines say how. The camera layer has builds of its own,
with needs of their own (section 7), and so have the encoder and the rebuilt system
library (section 8).

## 1. The bridge layer of the vendor image

`vendor/stage-binaries.sh` copies the files below from the build outputs into
`vendor/stage/`; `vendor/build_vendor.py BASE.img OUT.img` writes everything in
`vendor/stage/` into a copy of the base vendor image. The scripts and configuration files
of the same layer are text and are in `vendor/stage/` already.

| In the image | Bytes | SHA-256 | Built from | Built by | Rebuilt |
|---|---|---|---|---|---|
| `/vendor/bin/pd-mapper` | 36032 | `8b1112749806` | `$QCOM_SRC/pd-mapper` with `bridge/qcom-daemons/larry/pd-mapper-jsn-dirs.patch`, plus `larry/linebuf.c` | `bridge/qcom-daemons/build.sh` | **differs**, see below |
| `/vendor/bin/rmtfs` | 29968 | `fd895b57d865` | `$QCOM_SRC/rmtfs` (`rmtfs.c`, `qmi_rmtfs.c`, `util.c`) with `larry/rmtfs_sharedmem_uio.c`, `rmtfs_rproc_subsys.c`, `rmtfs_storage.c` in place of the upstream files of those three parts | same | identical |
| `/vendor/bin/tqftpserv` | 22240 | `9c144057b7a5` | `$QCOM_SRC/tqftpserv/tqftpserv.c` through `larry/make_tqftpserv.py`, plus `larry/tqftpserv_translate.c` | same | identical |
| `/vendor/bin/larry-wlfw` | 33016 | `dd5d45f5a38e` | `bridge/qcom-daemons/wlfw/larry-wlfw.c`, `$ATH10K_SRC/qmi_wlfw_v01.c` | same | identical |
| `/vendor/bin/qrtr-lookup` | 18664 | `25178b46662d` | `$QCOM_SRC/qrtr/src/lookup.c` | same | identical |
| `/vendor/bin/larry-touchd` | 16992 | `12b57792ac98` | `vendor/src/larry-touchd.c` | `build-ndk.sh` | identical |
| `/vendor/bin/larry-lp` | 17744 | `b5ef1a1811ce` | `vendor/src/larry-lp.c`, `platform/metadata_format.h` | `build-ndk.sh` | identical |
| `/vendor/bin/larry-reset` | 14296 | `58c77778ec98` | `vendor/src/larry-reset.c` | `build-ndk.sh` | identical |
| `/vendor/bin/larry-clock` | 11504 | `8d5691193437` | `misc/timekeep/larry_clock.c` | `misc/build_ndk.sh` | identical |
| `/vendor/bin/loc-probe` | 17160 | `46e364dcba1c` | `gnss/loc-probe.c` | `gnss/build.sh` | identical |
| `/vendor/bin/ssc-probe` | 20000 | `1e94272453a9` | `sensors/ssc-probe.c` | `build-ndk.sh` | identical |
| `/vendor/bin/at-probe` | 7304 | `d1469920dd84` | `telephony/at-probe.c` | `build-ndk.sh` | identical |
| `/vendor/bin/qmi-probe` | 15048 | `e4a77b7a9354` | `telephony/qmi-probe.c` | `build-ndk.sh` | identical |
| `/vendor/lib64/libbt_vendor.z.so` | 23496 | `0ad45c9c1324` | `bt/src/` | `bt/build.sh` | identical |
| `/vendor/lib64/vendorGnssAdapter.so` | 12016 | `3bf9b0e0fbef` | the OnePlus 6 adapter out of `common/patches/oh/device/soc/qualcomm/0004-sdm845-gnss-vendor-adapter.patch`, changed by `gnss/make_adapter.py` | `gnss/build.sh` | identical |
| `/vendor/lib64/libaudio_render_adapter.z.so` | 80320 | `ebd812683ff5` | OpenHarmony's ALSA adapter with the three changes in `audio/build_adapter.py`, plus `audio/hooks/` | `audio/build_adapter.py` (needs `OH_ROOT`) | not rebuilt |
| `/vendor/lib64/libaudio_capture_adapter.z.so` | 78136 | `c342b01ddb9a` | same | same | not rebuilt |
| `/vendor/lib64/libhdi_sensor_impl.z.so` | 34840 | `1cffcaf38b96` | `sensors/larry_sensor_vdi.cpp` | `sensors/build_oh.py` (needs `OH_ROOT`) | not rebuilt |
| `/vendor/lib64/libhdi_vibrator_impl.z.so` | 17864 | `dedb5a12f39f` | `misc/vibrator/larry_vibrator_vdi.cpp` | `misc/build_oh.py` (needs `OH_ROOT`) | not rebuilt |
| `/vendor/lib64/libdisplay_composer_vendor.z.so` | 149008 | `e54397874d25` | the tree's `device/soc/qualcomm/sdm845/hardware/display/src/display_device` with `platform/` patches 0001, 0003, 0004, 0005, 0007 and 0008 | `platform/build_composer.py` (needs `OH_ROOT` and the recorded build commands, see the script) | identical |

Notes on this table:

- **`pd-mapper`**: the file in the image is an earlier build of the same patched source,
  without `larry/linebuf.c` (which only makes the daemon's log lines appear at once) and not
  stripped. Building that variant gives the image's file bit for bit. `build.sh` as
  committed gives the later variant (23096 bytes, with `linebuf.c`, stripped), identical to
  the last build of the port's working directory; that build was never put into an image.
- **"Not rebuilt"**: the two audio adapters, the sensor library and the vibrator library
  need the finished OpenHarmony build, which the check on macOS did not have. Their three
  build scripts were only changed to take the tree from `OH_ROOT` instead of a fixed path,
  and were not run again after that change.
- **The composer**: `platform/build_composer.py` as committed was run on the build machine
  on 2026-11-29, with the tree, the recorded commands and sources that carry patches 0001,
  0003, 0004, 0005, 0007 and 0008. It gives the library on the phone (SHA-256
  `e54397874d257abb210a213c69ce1ca897d847e91035f3b90bcd6228e2f4b04c`, 149008 bytes). With
  the sources as they were before `0008`, the same recipe gave the library of the
  preceding vendor image (`2a5da570…407c9d`, 147752 bytes), and with the sources before
  `0007` the library of the one before that (`6ffdd9b0…e4b172`), bit for bit. The patch
  `0007` applies with zero fuzz to its sources, and `platform/keep_powered.py` regenerates
  it byte for byte from them; `0008` applies on top with zero fuzz and gives the sources
  that were built. The recorded commands are not in the repository
  ([`FLASHING.md`](FLASHING.md), section 4.6).
- The sources of the four Qualcomm daemons are not copied here: they are read from the
  OpenHarmony tree at build time, and only the N30's own files and the one patch are in
  `bridge/qcom-daemons/`.

Check of the whole layer: `vendor/stage/` was filled from the rebuilt binaries (and, for
the five that need the OpenHarmony build, the port's own builds), `vendor/build_vendor.py`
was run on the base
vendor image of the port, the GPU files of section 2 were added, and the result was
compared with the image on the phone file by file: 360 entries on both sides; content
differs in two files (`bin/pd-mapper` as above, and one comment line in
`bin/larry-guard.sh` that named the tool's old path); type, mode, owner, link target and
SELinux label are the same for every entry.

## 2. Graphics libraries (in both images)

Built by `gpu/build-gpu.sh` from the Mesa fork and commit named in the script plus
`gpu/patches/0001` … `0027`, where the OpenHarmony tree is (it needs the tree's compiler
and a few libraries to link against). `gpu/make-stage.sh` lays its output out for
`common/tools/patch_image.py`.

| In the vendor image | In the system image | Bytes | SHA-256 |
|---|---|---|---|
| `/vendor/lib64/chipsetsdk/libEGL.so.1.0.0` | `/system/lib64/libEGL_mesa.so` | 359208 | `7652070542a9` |
| `/vendor/lib64/chipsetsdk/libGLESv1_CM.so.1.1.0` | `/system/lib64/libGLESv1_CM.so.1.1.0` | 28144 | `dc073f2eed8d` |
| `/vendor/lib64/chipsetsdk/libGLESv2.so.2.0.0` | `/system/lib64/libGLESv2.so.2.0.0` | 65280 | `fec4cbb8678f` |
| `/vendor/lib64/chipsetsdk/libgallium_dri.so` | `/system/lib64/libgallium_dri.so` | 15317600 | `f64aac87b132` |
| `/vendor/lib64/chipsetsdk/libvulkan_freedreno.so` | `/system/lib64/libvulkan_freedreno.so` | 9593456 | `c250ea37a882` |

Not rebuilt in this check. The port's own notes ([`notes/gpu.md`](notes/gpu.md)) record a
from-scratch run of the script: same source tree hash and compile commands, the three small
libraries bit-identical, `libgallium_dri.so` and `libvulkan_freedreno.so` different in the
embedded commit id and in the output order of Mesa's code generators, and the rebuilt set
passed the on-phone tests. `gpu/make-stage.sh` on these five files gives exactly the two
stage trees the port used, and `patch_image.py` with them on the software-rendering system
image gives an image whose 6287 entries all equal the system image on the phone in content,
mode, owner, link target and label (the image files themselves are not bit-identical:
debugfs stamps the time on what it writes).

## 3. In the images, but made by no script in this repository

These were built or installed by hand during the first bring-up (the Codex session). The
patches are here; the builds were made outside the OpenHarmony tree with commands recorded
from its build, and those recipes are not in the repository.

| File | What it is | Needed? |
|---|---|---|
| `/vendor/lib64/passthrough/libdisplay_buffer_vendor.z.so` (23960 bytes, `41aaf8698676`) | the buffer allocator, rebuilt with the `display_gralloc` parts of `platform/` patches 0001 and 0004 | not tested without it |
| `/vendor/lib64/chipsetsdk/` and its six links | came with the software-rendering Mesa build | yes; `gpu/add-vendor-dir.sh` now creates it (same modes, owners, labels) |
| `/system/lib64/libpowermgrservice.z.so` and one line in `/system/etc/param/powermgr.para` (`const.power.boot_display_grace_ms = 120000`) | power manager rebuilt with `platform/0006-boot-display-grace.patch` | not tested without it |
| `/system/lib64/dri/` with three links to `../libgallium_dri.so` | left from the software-rendering Mesa install | not tested without it |
| the software-rendering Mesa build itself (`platform/0002-mesa-n30-software-display.patch`) | in the fallback image pair only; the GPU libraries of section 2 replace all of its files | only for the fallback pair |
| `init` in the boot image's ramdisk (75696 bytes) | a build of the first stage that also reports the boot over USB; its source is not here. `platform/larry-init.c` builds the plain one (26216 bytes), which was in the boot image of the first install, and nothing was seen of that boot | not tested without it: see [`FLASHING.md`](FLASHING.md), section 4.2 |
| the kernel `Image` in the boot image | the phone's kernel source with `kernel/0001` and `kernel/0002` | yes; built by hand |

How far the scripts here get without them was measured on 2026-11-29. Starting from the
system and vendor image of the first install, and using only scripts of this repository
(`vendor/build_vendor.py`, `gpu/add-vendor-dir.sh`, `devmode/make_delta.py`,
`common/tools/patch_image.py`):

- vendor image: all 360 entries of the phone's image are there with the same labels;
  content differs in `libdisplay_buffer_vendor.z.so`, `bin/pd-mapper` and the comment in
  `bin/larry-guard.sh`; the mode differs on three files (`etc/init.larry.cfg`,
  `chipsetsdk/libEGL.so.1.0.0`, `libdisplay_buffer_vendor.z.so`);
- system image: content differs in `powermgr.para` and `libpowermgrservice.z.so`, the
  `dri/` directory is missing, and `libEGL_mesa.so` has mode 644 instead of 755.

A phone with exactly these differences has not been booted.

About the two starting images. The system image of the first install is what
`platform/adapt-system.sh` gives: the script as committed, run again on 2026-11-29 on a
copy of the build's system image, produced the same image file by file. The vendor image
of the first install was made by an earlier version of `platform/build-vendor.py`: it has
two driver hosts where the script now keeps six, and no backlight lines in
`init.larry.cfg`. The bridge layer and the GPU stage replace both of those files, so this
does not change the result above. The script as committed was not run in this check (it
needs the package directory of the OpenHarmony build).

## 4. Test tools (sent to `/data/local/tmp` by `tools/push_test_tools.sh`, not in any image)

| Tool | Source | Built by |
|---|---|---|
| `sensor-client` | `sensors/sensor-client.c` | `build-ndk.sh` |
| `as-token`, `vibtest`, `tap` | `misc/tests/as_token.c`, `vibtest.c`, `tap.c` | `misc/build_ndk.sh` |
| `larry-bttool`, `runas`, stub `libhilog.so` | `bt/src/` | `bt/build.sh` |
| `gnss-probe`, `location-client` | `gnss/gnss-probe.cpp`, `gnss/location-client.c` | `gnss/build.sh` |
| `ohplay` | `audio/test/ohplay.c` | `build-ndk.sh` |
| `fbdump`, `kgsl_probe` | `common/tools/fbdump.c`, `tools/kgsl_probe.c` | `build-ndk.sh` (the tools under `common/tools` through `common/tools/build.sh`, into `common/tools/out/`) |
| `fbstat`, `jpgstat` | `common/tools/fbstat.c`, `common/tools/jpgstat.c` | `build-ndk.sh` (`jpgstat` only with `JPEG_INCLUDE` and `JPEG_LIB` set: the headers of the tree's libjpeg-turbo and a copy of the phone's `libturbojpeg.z.so`) |
| `fbglyph` | `common/tools/fbglyph.c` | `build-ndk.sh` |
| `venc-probe`, `avcenc-test`, `oh-venc-test`, `mp4stat` | `venc/venc-probe.c`, `avcenc-test.c`, `oh-venc-test.c`, `mp4stat.c`, the first two with `venc/larry_venc.c` | `venc/build.sh` (section 8) |
| `faccprobe` | `system/c_utils/faccprobe.c` | `build-ndk.sh` |
| `rmtest` | `system/c_utils/rmtest.cpp` | `system/c_utils/build_utils.py` (needs `OH_ROOT`; section 8) |
| nine GPU tests | `gpu/tests/*.c` | `gpu/tests/build-tests.sh` |
| `larry-btohtest` | `bt/ohtest/larry-btohtest.cpp` | `bt/ohtest/build_ohtest.py` (needs `OH_ROOT`) |
| `oh-settime`, the two VDI harnesses | `misc/tests/oh_settime.cpp`, `misc/tests/vdi_harness.cpp`, `sensors/sensor_vdi_harness.cpp` | `misc/build_oh.py`, `sensors/build_oh.py` (need `OH_ROOT`) |
| six key-event files | generated | `misc/tests/mkkeys.py` |

All tools in the first seven rows were rebuilt and are identical to the ones used on the
phone. The three rows that need `OH_ROOT` were not rebuilt. `fbstat` and `jpgstat` came
with the camera work; built from the copies here with the commands of `build-ndk.sh`, both
are identical to the ones used on the phone. So are `fbglyph`, `faccprobe` and the four
encoder tools, built from the copies here on 2026-11-30: they are the files on the phone
now (the `venc-probe` of the first tests was an earlier build; the one from here was sent
and run again, 60 pictures of 1920 × 1080 at 16 ms each). `rmtest` on the phone is the
output of `build_utils.py` on the build machine.

## 5. The phone's own files, used where they are

Nothing of the stock system is copied into this repository, and nothing of it into the
system or vendor image. `vendor/stage/bin/larry-mounts.sh` mounts the phone's own
partitions read-only at boot, and the drivers, firmware and Android libraries are used
from there:

| Mounted at | Partition | Used for |
|---|---|---|
| `/vendor/android/vendor_dlkm` | `vendor_dlkm_a` (in `super`) | the vendor kernel modules |
| `/vendor/android/vendor` | `vendor_a` (in `super`) | Android HAL libraries and their configuration |
| `/vendor/android/vendor/firmware_mnt` | `modem_a` | DSP, modem and Wi-Fi firmware |
| `/vendor/android/vendor/bt_firmware` | `bluetooth_a` | Bluetooth firmware |
| `/vendor/android/vendor/dsp` | `dsp_a` | DSP-side libraries |
| `/vendor/android/odm` | `odm_a` (in `super`) | board firmware and configuration |
| `/vendor/android/system` | `ohcompat_a` (in `super`); `system_a` on a phone that still has Android | Android's C library, linker and native libraries for the Android daemons that are run |
| `/vendor/android/firmware` | a memory file system of links | the one firmware search path given to the kernel |

The script finds the four `super` partitions by name, through `/vendor/bin/larry-lp`
(until `vendor-bridge8` it held their byte ranges as numbers, those of the phone the port
was made on). `common/tools/lp_extents.py` prints the same table on the host from a copy of the
start of `super` (see [`FLASHING.md`](FLASHING.md)).

`ohcompat_a` is the one place where files of the stock system are copied: the compat image
is an extract of the phone's own `system_a`, 1726 files in 328 MiB, made by
[`compat/build_compat.sh`](../compat/build_compat.sh) for the step that takes Android off
the phone (`FLASHING.md`, section 10.2). It is built from the phone's partition, by its
owner, and is not in this repository.

## 6. Left out of the repository

From the port's working directory (358 files) 140 were carried over, as they were or with
host names, paths and the phone's serial number replaced by parameters. Not carried over:

- 77 executables and libraries (54 MiB): every build output listed above, the copies of
  them in the stage directories, and three files taken from the phone's OpenHarmony image
  or from the tree for reference;
- two test tones (`.wav`), six generated key-event files, the archive of the upstream
  daemon sources, two disk images of the developer-mode test (12 GiB);
- 118 files that are copies of upstream sources (the four Qualcomm daemons, the two ath10k
  files, OpenHarmony's audio adapter and Bluetooth header files, the OnePlus 6 GNSS adapter
  and its header): the builds read them from where they come from;
- two generated sources (`tqftpserv.c`, the N30 GNSS adapter): the generators are here;
- 10 other files: duplicates of configuration files that are in `vendor/stage/`, two
  superseded shell prototypes of the bridge, a combined GPU diff that repeats patches
  0002–0027, an earlier copy of `init.larry.cfg`, and the script that booted the image in
  a virtual machine (it needs a kernel and ramdisk that are not here).

## 7. The camera layer

Added to the vendor image after everything above ([`FLASHING.md`](FLASHING.md), section
4.9; [`../camera/README.md`](../camera/README.md) for what the parts do). `camera/stage.sh`
lays these files out and `common/tools/patch_image.py` writes them into a copy of the
vendor image. The hashes are of the files in the image that is on the phone now,
`vendor-bridge13-guard.img`. Five of the seven are as they were in
`vendor-bridge8-camera.img`; the daemon and the driver library were replaced on 2026-11-30
(there: 36720 bytes, `4d5cf7a6a32a`, and 93264 bytes, `39d99a736e11`).

| In the image | Bytes | SHA-256 | Built from | Built by |
|---|---|---|---|---|
| `/vendor/bin/larry-camd` | 37168 | `5eedef20824b` | `camera/android/larry_camd.c`, `gralloc_shim.cpp`, `hal_env.c`, `camera/proto/camd_proto.h` | `camera/build.sh` (for Android) |
| `/vendor/lib64/android-camera/libthermalclient.so` | 6184 | `32ed0d64202d` | `camera/android/thermal_stub.c` | same |
| `/vendor/lib64/android-camera/libcvface_api.so` | 9568 | `b89234a5d6e5` | `camera/android/cvface_stub.c` | same |
| `/vendor/lib64/android-camera/libcvface_fd_api.so` | 9568 | `4b0fd1acaa92` | the same source under the other library name | same |
| `/vendor/lib64/libcamera_host_vdi_impl_1.0.z.so` | 126544 | `365830e783ae` | `camera/vdi/*.cpp`, `camera/client/camd_client.c`, `venc/larry_venc.c` | `camera/vdi/build_vdi.py` (needs `OH_ROOT` and `KERNEL_SRC`) |
| `/vendor/etc/hdfconfig/camera_host_config.hcb` | 101 | `61d632f556e0` | `camera/config/camera_host_config.hcs` | `camera/stage.sh`, with hc-gen |
| `/vendor/etc/init/hdf_devhost.cfg` | 7242 | `ebe143b52668` | `vendor/stage/etc/init/hdf_devhost.cfg` and `camera/vendor/etc/init/camera_host.service.json` | `camera/stage.sh` |

Text files of the layer, copied as they are: `/vendor/bin/larry-camd.sh`,
`/vendor/bin/larry-camera-host.sh`, `/vendor/etc/init/larry_camera.cfg`,
`/vendor/sys_prod/etc/camera/CameraProfiles.json` (from `camera/vendor/`), and the two
files of the bridge layer that changed with it, `/vendor/bin/larry-bridge.sh` and
`/vendor/etc/param/product_larry.para` (from `vendor/stage/`).

The three stand-in libraries hold no code of the libraries whose names they carry: every
function in them returns at once (`thermal_stub.c`, `cvface_stub.c`). They are bound over
the phone's files in the camera daemon's own mount namespace; nothing on the phone's
partitions is replaced.

**What the builds need from outside the repository.** `camera/build.sh` looks in
`camera/deps/` (git-ignored) unless the variables say otherwise:

| Variable | What it names | In the port |
|---|---|---|
| `LLVM` | a clang that has the aarch64 Android target | the one of the OpenHarmony native SDK |
| `ANDROID_SYSROOT` | the sysroot of an Android NDK, for the C library and start files of API 29 | NDK 27.3.13750724 |
| `ANDROID_HAL_INCLUDE` | Android's camera HAL headers: `hardware/` (`camera3.h`, `camera_common.h`, `hardware.h`, `gralloc.h`, `fb.h`), `system/` (`camera_metadata.h` and its tag files, `camera.h`, `graphics*.h`), `cutils/` (`native_handle.h`, `compiler.h`) | 17 files from the Android source |
| `PHONE_LIB` | three libraries copied from the phone, to link against only: `libgralloccore.so` and `libgrallocutils.so` (the phone's `/vendor/lib64`) and `libcamera_metadata.so` (its `/system/lib64`) | read from the Android partitions as LineageOS has them |
| `OHOS_NDK` | the OpenHarmony native SDK, for `camd-test` and `asuser` | as in the table at the top |
| `HCGEN` (`camera/stage.sh`) | OpenHarmony's HDF configuration compiler | built on the development host from `drivers/hdf_core/framework/tools/hc-gen` of the tree |

`gralloc_shim.cpp` writes out the few declarations of Qualcomm's display HAL that it uses,
so no header of that HAL is needed.

**Rebuilt?** The driver library, yes: `build_vdi.py` run from the copy here on 2026-11-30,
on the build machine, gives the library on the phone except for the 16 bytes of its build
identifier (offset 0x30c), which covers the name of the directory it is built in. The
daemon and the three stand-ins, no: the sources here equal, byte for byte, those the
binaries in the image were built from in the port's working directory. The last step was
run from the copy here for the image of 2026-11-29: `camera/stage.sh` on those binaries
gives the stage that image was made from, byte for byte, and `patch_image.py` with it
gives `vendor-bridge8-camera.img`, entry for entry. The two files of 2026-11-30 went into
the image from a stage made by hand.

**Left out of the repository**, from the camera's working directory: the build outputs,
the two stage trees, and `deps/` (36 MiB: the Android NDK sysroot, the HAL headers, the
three libraries from the phone, hc-gen with a copy of its source, and reference copies of
OpenHarmony and Qualcomm files that no build reads).

**Test programs of the camera** (sent by hand to `/data/local/tmp/camera`, in no image):

| Tool | Source | Built by |
|---|---|---|
| `camd-test` | `camera/tools/camd_test.c`, `camera/client/camd_client.c` | `camera/build.sh` |
| `asuser` | `camera/tools/asuser.c` | `camera/build.sh`; rebuilt from the copy here: identical |
| `camprobe` | `camera/android/camprobe.c` | `camera/build.sh camprobe` (for Android; run through `camera/android/camrun.sh`) |
| `ohcam-test` | `camera/tools/ohcam_test.cpp` | `camera/tools/build_ohcam.py` (needs `OH_ROOT`) |

**The phone's own files the cameras use where they are**, besides those of section 5: the
kernel module `camera.ko` (`vendor_dlkm`), the camera library `/vendor/lib64/hw/camera.qcom.so`
with everything it loads from the phone's `vendor` and `odm` partitions (sensor modules,
tuning data, image-processing libraries), the allocator code `libgralloccore.so`, and
`/vendor/bin/vndservicemanager`. All run inside the Android root directory, from the
partitions LineageOS uses, read-only.

## 8. The video encoder, and three files of the system image

All of 2026-11-30. [`../venc/README.md`](../venc/README.md),
[`../system/README.md`](../system/README.md) and [`../camera/README.md`](../camera/README.md)
say what they are for.

| In the image | Bytes | SHA-256 | Built from | Built by | Rebuilt |
|---|---|---|---|---|---|
| `/vendor/lib64/passthrough/indirect/libavcenc_ohos.z.so` | 27416 | `5d1db0141888` | `venc/avcenc_ohos.c`, `venc/larry_venc.c` | `venc/build.sh` | identical, from the copy here |
| `/system/lib64/chipset-sdk-sp/libutils.z.so` | 226936 | `5eac1ea1be49` | the 22 objects of the OpenHarmony build's own library, one of them compiled again from `commonlibrary/c_utils/base/src/directory_ex.cpp` with `system/c_utils/remove-without-faccessat2.patch` | `system/c_utils/build_utils.py` (needs `OH_ROOT`) | the file in the image is this script's output |
| `/system/app/com.ohos.camera/Camera.hap` | 11516264 | `4369512a940b` | the build's own package (11516268 bytes, `506be282745f`) with 10 places of its compiled code changed | `camera/app/patch_camera_app.py`, then OpenHarmony's signing tool | see below |
| `/system/app/com.ohos.camera/cameraPicker.hap` | 12565564 | `27dfb7868cd9` | the build's own package (12565568 bytes, `c9011de77580`) with 8 places changed | same | see below |

**What these builds need from outside the repository.**

| Build | Needs |
|---|---|
| `venc/build.sh` | `OHOS_SDK` (the native SDK, as `OHOS_NDK` above), `KERNEL_SRC` (two headers of the video driver, `msm_vidc_utils.h` and `msm_media_info.h`), `OH_SRC` (the OpenHarmony tree: one header, `AvcEnc_Typedef.h`). None of the three headers is copied here |
| `system/c_utils/build_utils.py` | `OH_ROOT` and the finished build in it (`OH_OUT`, when the tree holds more than one): the tree's compiler, the build's recorded commands and its 22 objects of the library; `patch` and `xz` on the machine. It writes under its own `work/` only |
| `camera/app/patch_camera_app.py` | Python, and the two packages from the build's system image (`system/app/com.ohos.camera/`) |
| signing the packages | an OpenHarmony SDK's `toolchains/lib/hap-sign-tool.jar` with the sample key store beside it (`OpenHarmony.p12`, the key the open-source applications are signed with), and Java |

**Rebuilt?**

- The encoder library: built from the copy here on the development host, identical to
  the file in the image.
- `libutils.z.so`: before it makes the patched library, the script makes the build's own
  one again and compares: the object and the unstripped library are the build's byte for
  byte, and so is the stripped library outside its packed symbol table, which another
  version of `xz` packs 8 bytes longer (unpacked, the table is the same). The script here
  is the one that made the file in the image.
- The Camera packages: `patch_camera_app.py` run from the copy here on the build's two
  packages gives the unsigned packages that were signed for the image, byte for byte, and
  it refuses a package it does not know. A signed package is not reproducible to the
  byte: signing the same input again gives another signature. The tool's own checks and
  `hap-sign-tool.jar verify-app` on the result are what there is.

**Left out of the repository:** the two Camera packages in every state (the build's, the
patched ones, the signed ones), the rebuilt `libutils.z.so` and the build's own, the three
headers named above, and OpenHarmony's `directory_ex.cpp`. The repository has the tools,
the patch and the build scripts.
