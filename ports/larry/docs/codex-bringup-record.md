# Nord N30 5G: record of the first bring-up (Codex session, 2026-11-27 and 28)

This is the record that the first bring-up session (Codex) kept in `ports/larry/README.md`.
It was moved here on 2026-11-29, when that file became the model's entry page. Below the
line the text is as that session wrote it; only the relative links were changed so that they
work from `docs/`. "This directory" in it means `ports/larry`.

Read it as history. What it calls open has moved on since:

| The record says | Now (2026-11-29) |
|---|---|
| "At this point taps and swipes did not respond." | touch works with the kernel patch `0002` that the record describes; see the status table in [`../README.md`](../README.md) |
| "Physical HDC access remains unverified"; `non developer mode, hdcd does not start` was seen in a virtual boot only | with developer mode forced on in the system image ([`../devmode/`](../devmode)) the hdc root shell came up on the phone; the vendor image already carried the USB configuration that is now [`../vendor/stage/etc/init.larry.usb.cfg`](../vendor/stage/etc/init.larry.usb.cfg) |
| after the display has been off, the power key lights nothing: "The operator still saw a black panel" | seen again, then explained and fixed in the composer: it now takes its planes off the display controller when it powers the panel down. Measured by the host through the touch sensor, not yet seen by a person ([`../README.md`](../README.md), known issue 1) |
| "GPU enumeration and rendering with the physical Adreno 619 still require an N30." | the Adreno 619 renders the system's screens through Mesa zink and Turnip/KGSL ([`notes/gpu.md`](notes/gpu.md)) |
| "Runtime loading and peripheral operation still require hardware verification." | the phone's own vendor modules load under this kernel, and the hardware in the status table works through them ([`../vendor/`](../vendor), [`BINARIES.md`](BINARIES.md)) |
| "Permanent boot success for slot A remains unverified." | still so ([`FLASHING.md`](FLASHING.md), recovery) |
| "The port has no verified in-system OTA for that layout." | still so; [`../tools/sync_image.py`](../tools/sync_image.py) is a development tool, not an update mechanism |
| "Westlake app launch is pending." | still pending: not tried on this phone |

The step-by-step procedure is in [`FLASHING.md`](FLASHING.md).

---

## OpenHarmony 7 on the OnePlus Nord N30 5G (as recorded on 2026-11-28)

The CPH2513 booted native OpenHarmony 7.0.0.38 from slot A on its board kernel. USB boot logs captured both stages of OH init, a successful security policy load, and the launch of samgr, appspawn, foundation and render_service. The first system image rebooted after render_service crashed. The owner saw the desktop on one boot. The faster build subsequently showed the boot animation followed by a black screen. Touch, reliable display wake and Westlake app launch still need hardware verification.

## Hardware evidence

| Item | Measured on CPH2513 |
|---|---|
| Android baseline | `24.0-20261017-NIGHTLY-larry`, active slot A |
| Kernel | `5.4.302-qgki-g410239fbcdd6`, AArch64, built with Android Clang 22.0.2 (r596125) |
| Boot format | Android boot header v3, separate `vendor_boot` and `dtbo`. Both installed ramdisks use legacy LZ4. The `holi` bootloader reports unlocked and rejects `fastboot boot` with `unknown command` |
| USB | Physical UDC `4e00000.dwc3`, built-in USB ACM gadget support, also registers a dummy UDC |
| Linux userspace | The Westlake platform loader ran this port’s Linux-built diagnostic under LineageOS. The public Oniro loader also ran its release Toybox on the handset |
| Kernel interfaces | Android Binder is present. The captured LineageOS kernel did not expose `/dev/access_token_id`, `/dev/hilog` or `/dev/hievent` |
| Storage | Virtual A/B with a shared 12 GiB `super`. The active and inactive metadata reference overlapping sectors |

In this capture, inactive `system_b` and active `odm_a` both start at sector 2048 of `super`. An inactive-slot flash can therefore affect the running system. The OnePlus 6 (SDM845) boot and flash scripts in [`ports/enchilada`](../../enchilada) use a different kernel and partition layout.

## Capture the installed OS

Run from the repository root, with an authorized ADB connection and root access to the CPH2513. Use a private directory outside the repository. Replace `SERIAL` with the identifier from `adb devices`.

```sh
python3 ports/larry/capture-recovery.py --serial SERIAL ../private/larry-backup
```

The capture reads both copies of `boot`, `vendor_boot`, `dtbo`, `vbmeta`, `vbmeta_system` and `vbmeta_vendor`, plus the entire physical `super`. It records both logical partition tables and checks each local image against the source byte count and SHA-256 digest. The hashes in `SHA256SUMS.raw` describe uncompressed bytes, including for `super.img.gz`. The capture covers the installed OS partitions. Personal data, modem and calibration partitions are outside its scope. Restoring the saved active boot partition has been verified by booting LineageOS and hashing the restored partition on the phone. Restoration of the full capture remains untested.

## Build the diagnostic on macOS

The tested setup uses Python 3.9, bsdtar, the lz4 CLI, and the DevEco OpenHarmony native SDK for API 26. The build takes its kernel and v3 header from the captured active boot image. The compiler produces an ARM64 executable that uses the selected OpenHarmony musl loader. The packager reads the compression signatures of the captured boot and vendor ramdisks, uses the matching format, and checks that their combined stream decompresses to the expected bytes. It verifies the source hashes, repacked kernel, header fields and new ramdisk contents. [Android vendor boot layout](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions#bootloader-support)

```sh
mkdir -p ../larry-inputs
git clone https://android.googlesource.com/platform/system/tools/mkbootimg ../larry-inputs/mkbootimg
git -C ../larry-inputs/mkbootimg checkout --detach d2bb0af5ba6d3198a3e99529c97eda1be0b5a093
curl -fL https://github.com/eclipse-oniro4openharmony/device_board_oniro/releases/download/v7.0.4/oniro_emulator_arm64.zip -o ../larry-inputs/oniro_emulator_arm64.zip
(cd ../larry-inputs && echo '9703b89d4befebfb4fb4add4bc5b9b1d1393414ff570d7597b31eea42a55e469  oniro_emulator_arm64.zip' | shasum -a 256 -c -) &&
  unzip -p ../larry-inputs/oniro_emulator_arm64.zip images/ramdisk.img > ../larry-inputs/ramdisk.img
python3 ports/larry/build-probe.py \
  --backup ../private/larry-backup \
  --native-sdk /Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/native \
  --mkbootimg-dir ../larry-inputs/mkbootimg \
  --runtime-ramdisk ../larry-inputs/ramdisk.img \
  --out ../artifacts/larry
```

The outputs are `init` and `boot-larry-probe.img`. If the latter reaches PID 1 and binds the physical USB controller, the host should enumerate a serial device that prints `Westlake N30 early-boot probe`, the architecture and the kernel release every two seconds. Init starts a 90-second timer to reboot into the bootloader for restoration. If startup fails before init, manual fastboot entry can be necessary. The PID 1 code mounts only in-memory or kernel filesystems and opens no block devices. This diagnostic ends before native OH init. The native platform installation below uses a separate boot image.

To use the Westlake OH 7.0 platform runtime, supply its `out/fajita/packages/phone/images/ramdisk.img` to `--runtime-ramdisk` and pass the source build's SHA-256 using `--runtime-sha256`. The tested platform ramdisk digest is `9974fbf5adb5e566c96ac0f2f573ea8a0f6d9637355b5c472e50dee5d28d5087`. The archive supplies the ARM64 musl loader. The diagnostic uses libc alone. The platform's Toybox requires additional system libraries and is omitted from the probe. To compile on the Linux builder, set `sdk` to the platform tree's `prebuilts/ohos-sdk/linux/26.0.0/native` and run the command below. Copy the resulting executable back and substitute `--compiled-init /path/to/init` for `--native-sdk` when packaging against the private capture.

```sh
"$sdk/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$sdk/sysroot" \
  -fPIE -pie -Os -Wall -Wextra -Werror ports/larry/probe-init.c -o init
```

An earlier gzip diagnostic reached PID 1 in QEMU with the generic ramdisk alone. When flashed to the N30, it produced no USB heartbeat. Inspection found that the phone's vendor ramdisk uses legacy LZ4. The corrected LZ4 diagnostic reached PID 1 in ARM64 QEMU using the actual captured vendor ramdisk directly concatenated with the new generic ramdisk. Its console logged `Westlake N30 early-boot probe: starting on 6.6.101` using the Oniro emulator kernel. On 2026-11-28 the corrected image (SHA-256 `e8480afb92b832f880f70834fb2a27c83e5311dea058c32b831577ff391aefcf`) booted on the CPH2513 after a temporary flash to `boot_a`. The Mac received `Westlake N30 early-boot probe | aarch64 | 5.4.302-qgki-g410239fbcdd6` from the physical USB port 28 seconds after reboot.

## Kernel integration

The board kernel builds from LineageOS commit `410239fbcdd647b66eca7011b9c3053e52cf1d9d` and the captured device configuration using Android Clang r596125. [The kernel patch](../kernel/0001-ohos-ipc-and-logging.patch) adds the access-token driver, Binder token transport, hilog and hievent. It consumes two reserved task-structure fields. All 2,694 exported kernel symbol-version references from the 39 captured vendor modules match the new kernel. The other 589 references match exports from peer modules. Runtime loading and peripheral operation still require hardware verification.

## Native platform installation

The native build keeps the captured v3 vendor boot, DTB and DTBO. The [boot packager](../platform/build-boot.py) installs the new board kernel and adds a small partition mapper before the original OH `/bin/init_early`. The mapper verifies both metadata checksums, sector boundaries, exclusive allocation and filesystem identities. It takes loop minor numbers from sysfs because the board supplies `loop.max_part=7`, and provides the Binder devices through binderfs. OpenHarmony then mounts its root and vendor filesystems, switches root and mounts its own writable data volume.

The installation uses three new logical partitions in the active slot A metadata. Their names are `ohroot_a`, `ohvendor_a` and `ohdata_a`. The original Android userdata volume is outside these images. The [vendor build](../platform/build-vendor.py) selects N30 board settings and both names that the OH hardware parameter can resolve on this phone. The [system adaptation](../platform/adapt-system.sh) removes four reference-board modem service configurations. The [fastboot installer](../platform/flash-platform.py) checks the target and snapshot state, writes the three filesystems in userspace fastboot and installs the OH boot image on the already-active slot in bootloader fastboot. It preserves an initialized OH data volume on subsequent installs.

On the physical CPH2513, the first native build started foundation and render_service, then rebooted after the renderer failed during EGL setup. The repaired display service obtains the primary DRM device before the buffer allocator opens it. On this 5.4 kernel an unprivileged display service that already holds DRM master can use its existing file descriptor. The [display patch](../platform/0001-open-n30-drm-card.patch) uses that descriptor. Hardware logs subsequently showed SceneBoard registering screen 0 at 1080 × 2400. The connector still reported disabled during that test.

The [Mesa patch](../platform/0002-mesa-n30-software-display.patch) targets Oniro’s Mesa 25.0.7 source, commit `4b39f422c9ff3fc9ecf3d7afb5cd06b28911bc7a`. It selects the KMS software renderer on the N30 when the actual DRM driver reports dumb-buffer and PRIME import/export support. Mesa and the buffer allocator open the render node for software rendering and PRIME buffer exchange. The compositor owns the primary node for scanout. The vendor EGL implementation belongs in `/vendor/lib64/chipsetsdk` alongside the matching Gallium library. [Oniro ARM64 Mesa build provenance](https://github.com/eclipse-oniro4openharmony/device_soc_oniro/blob/OpenHarmony-7.0-Release/emulator/hardware/gpu/arm64/PROVENANCE.md)

The [plane geometry patch](../platform/0003-drm-plane-geometry.patch) sets the pixel destination and 16.16 source rectangles. The [N30 display driver patch](../platform/0004-n30-render-node-and-panel.patch) selects the hardware render node for buffer allocation and uses the N30 backlight and DRM power controls. Apply the three display driver patches in numerical order to the OpenHarmony device sources. Apply the Mesa patch in the separate Mesa checkout.

On the CPH2513 test device, the connector was enabled in all four samples from 5 to 34 seconds after native startup. Both DRM snapshots showed the internal DSI connector bound to CRTC 80 and the primary plane scanning out framebuffer 34 at 1080 × 2400. SceneBoard created a screen-lock window. The owner then saw the OpenHarmony boot animation and reached the desktop on the physical panel. At this point taps and swipes did not respond. Westlake app launch is pending.

The original OEM kernel registered the N30 touchscreen as `touchpanel` with both contact width and pressure ranging from zero to zero. OpenHarmony opened the physical button devices and skipped the touchscreen. The [touchscreen patch](../kernel/0002-touchpanel-axis-ranges.patch) advertises the ranges produced by the existing driver. The repaired kernel keeps the original release string and module symbol CRCs. On this phone, the OpenHarmony input service then opened the controller at `/dev/input/event2`. Event numbers can change between devices.

### Rendering speed

The OnePlus 6 uses Mesa Freedreno on Adreno 630 with the MSM DRM kernel driver. The CPH2513 board kernel enables KGSL for Adreno 619. Mesa 25.0.7 lists the 619 and provides a KGSL backend for Turnip (Vulkan). The N30 OpenHarmony EGL compositor currently uses KMS software rendering.

For the N30 vendor image that already uses `kms_swrast` and the matching system image with LLVM-enabled Gallium, run `python3 platform/tune-renderer.py vendor.img vendor-fast.img` from this directory on Linux with e2fsprogs installed. This selects llvmpipe with four workers. A virtual OpenHarmony boot started four llvmpipe workers in both RenderService and bootanimation. On the test image the virtual kernel reported a permissive SELinux decision for RenderService's JIT. Enforcing configurations need separate validation.

In three ARM64 Linux host runs using the handset's OpenHarmony graphics libraries, a 1080 × 2400 offscreen surface and seven decoded 800 × 800 frames from the shipped boot animation, median steady-state upload and draw time fell from 25.07 ms to 2.38 ms. Rendered pixel readback matched the source frame. The median first-frame time including initialization increased from 43 ms to 77 ms. Physical boot-to-desktop time and touch latency need measurement on the N30.

In one matched virtual boot per configuration, OpenHarmony reported the animation finished at 62.05 seconds with softpipe and 53.63 seconds with llvmpipe. Both runs used a fresh snapshot of the same data volume.

A separate ARM64 Turnip build from Mesa commit `4b39f422c9ff3fc9ecf3d7afb5cd06b28911bc7a` enables both MSM and KGSL. The OpenHarmony Vulkan loader found its vendor ICD manifest, opened the driver, created a Vulkan instance and attempted to open `/dev/kgsl-3d0`. GPU enumeration and rendering with the physical Adreno 619 still require an N30. The CPU-rendered image and the experimental Vulkan vendor image can be tested independently.

### Display after the boot animation

On the N30, a serial trace first saw both boot-complete flags at about 33 seconds of kernel uptime. SceneBoard and RenderService stayed alive through the three-minute capture. The screen power state changed, the power key generated interrupts and the kernel reported zero completed suspends. The diagnostic held a suspend blocker for the first 75 seconds. The board driver returns a constant zero from its backlight readback, including in samples taken while the boot animation was running.

The N30 display patch keeps the last framebuffer on screen until its replacement is accepted, propagates failed frame submissions to the renderer and clears the pending mode after a successful modeset. On a simulated DRM device, the original driver logic submitted 121 modesets for 121 frames. The patched logic submitted one. After three consecutive rejected frames, the patched driver preserved the original framebuffer and reported all three errors. An ARM64 OpenHarmony test of the linked vendor library also verified the lifetime of the shared buffer handle across two imports and an allocation failure. On the CPH2513 with the updated vendor image, the scanout was active at 1080 × 2400 when OH reported boot complete at 33 seconds. The same framebuffer remained bound during the subsequent idle blank. After a physical power-key press, the kernel reported active scanout again with a new framebuffer and a backlight request of 1589/4095. The operator still saw a black panel, and the next sample showed the screen off. Visible wake and touch remain unresolved. [Display patch](../platform/0005-preserve-active-scanout.patch)

A subsequent three-minute USB capture on the CPH2513 first observed boot completion at 33.50 seconds of kernel uptime. At that time CRTC 80 was scanning out at 1080 × 2400. The diagnostic saw the connector switch to Off 44 seconds after sampling began. Both native graphics processes were still running at the last sample, at 183.26 seconds of uptime. No power-key interrupts or completed suspends were recorded in that run.

Four attempts to read DCS power mode returned zero. The Oplus private register-read helper skips the NT36672C panel name used by the 22821 board definition, and its sysfs caller exposes a zero-initialized buffer. These readings cannot establish whether the panel was lit. The first graphics-log snapshot contained one failed DRM atomic commit and one error each from EGL buffer-age and damage-region queries. The capture counted those messages without recording their timestamps or error codes, so their relationship to the black screen is unknown.

The diagnostic USB serial port and HDC use the same physical controller, `4e00000.dwc3`. The serial port publishes boot logs. On a subsequent boot, OH reported boot completion by 35.55 seconds of uptime. The monitor saw `hdcd` at 183.98 seconds, but the OH gadget had no controller bound in that sample. macOS saw the diagnostic port disconnect and did not see HDC connect over the next 55 seconds. A candidate boot image retries the existing HDC binding if OH has selected HDC and prepared its endpoints. Its binding decisions have been checked in simulation. Physical HDC access remains unverified.

The CPH2513 bootloader subsequently reported slot B active, slot A unbootable, and zero retries left on A. Slot B was marked successful. Flashing the revised diagnostic to `boot_a` and selecting A restored its retry count to seven before reboot. On this run OH reported boot completion by 33.78 seconds of kernel uptime. Permanent boot success for slot A remains unverified.

The first sample showing the display off was at 48.38 seconds. The driver logged an atomic commit failure with `EINVAL` at 51.879 seconds. The OH wake client issued its request at 63 seconds. The connector still reported Off at 66.70 seconds and all later samples through 183.59 seconds. HDC was selected and enabled throughout its checks, but the daemon never reported FunctionFS ready and its two data endpoints were absent at each check. The Mac saw the diagnostic port disconnect and no HDC device appeared during capture.

An isolated boot of the N30 OH system and vendor snapshot reproduced the missing HDC endpoints with FunctionFS and a virtual USB controller enabled. OH mounted FunctionFS and created its control endpoint. The HDC daemon then exited with code 255 and logged `non developer mode, hdcd does not start`. The physical capture did not include the developer-mode value or that daemon log, so this explanation has only been confirmed in the virtual boot.

The SceneBoard package in the installed N30 system contains a lock-screen request for a 10,000 ms screen-off timeout. Its Ark bytecode loads `0x2710` and passes that value to `setScreenOffTime` when the lock-screen override is selected. The earlier handset trace did not log the caller of the timeout.

The N30 comparison system sets `const.power.boot_display_grace_ms` to 120000. This optional PowerMgr change defers the first automatic idle dim until at least 120 seconds of monotonic uptime. Once that deadline has passed, PowerMgr schedules the configured idle timeout normally. Explicit power-button actions and the lock screen continue through their existing handlers. An ARM64 timer replay checked 100 combinations, including ordinary and disabled timeouts and the grace-period boundary. In separate virtual boots, the comparison system loaded the new parameter and started PowerMgr. Visible output and wake on the physical panel still require a handset test of this configuration. [PowerMgr patch](../platform/0006-boot-display-grace.patch)

### Backlight diagnosis

The handset's saved slot-A overlay contains the 22821 NT36672C panel definition. It selects DCS brightness control and requests a wait for the first frame transfer when the DSI bridge comes on. The overlay also contains other panels. The early USB capture did not identify the selected panel node. In the vendor kernel the bridge calls the encoder wait, then proceeds to enable brightness updates regardless of that wait's return value. [Panel definition](https://github.com/LineageOS/android_kernel_oneplus_sm6375/blob/410239fbcdd647b66eca7011b9c3053e52cf1d9d/arch/arm64/boot/dts/vendor/qcom/display/dsi-panel-oplus22821-nt36672c-tianma-fhd-video.dtsi#L294-L310) · [Bridge enable](https://github.com/LineageOS/android_kernel_oneplus_sm6375/blob/410239fbcdd647b66eca7011b9c3053e52cf1d9d/techpack/display/msm/sde/sde_connector.c#L1214-L1253)

An ARM64 replay exercised the original `dsi_display_set_backlight` with controlled panel and clock responses. With a request of 1589, a panel I/O error of −5 and a successful clock shutdown, the function returned 0. The compiled handset kernel calls the panel setter and then the clock setter in that order. The Oplus brightness helper passes command 0x51 to DSI. The observed OH brightness request therefore leaves the panel transfer result unknown. A candidate boot image records the requested level, the level passed to the panel, the DCS helper result and the outer result with kernel timestamps. An isolated ARM64 guest validated argument and signed return capture. Physical DSI events and the black-screen cause still need a handset capture. [Vendor brightness setter](https://github.com/LineageOS/android_kernel_oneplus_sm6375/blob/410239fbcdd647b66eca7011b9c3053e52cf1d9d/techpack/display/msm/dsi/dsi_display.c#L236-L345)

The next physical capture identified the LCD as NT36672C and the selected DSI display as the 22821 Tianma variant. All ten trace hooks registered. At 7.174 seconds the driver passed brightness 930 to the DCS helper and received success. At 36.368 seconds SceneBoard changed the idle timeout from 180000 to 10000 ms. The power-service timer fired at 46.390 seconds. At 48.709 seconds the bridge turned off and submitted brightness zero, and the DCS helper returned success at 48.712 seconds. This establishes the cause of the first automatic blank on this boot. Only the diagnostic boot image was installed for the measurement. The 120-second PowerMgr change was still an offline candidate.

The operator pressed the power key and reported a black screen five seconds later. The power IRQ count rose from zero to two. The DSI bridge enabled at 177.953 seconds. Its brightness writes of 144 and 1429 both reached the OEM DCS helper, with success returns at 177.959 and 177.978 seconds. At 183.57 seconds the CRTC was active at 1080 × 2400, scanning framebuffer 37, the same ID recorded before sleep. A framebuffer can be reused with different contents. This capture established that the key and brightness write reached the driver. It did not measure emitted light or establish which image the panel displayed.

The 120-second PowerMgr image subsequently booted on the CPH2513 from slot A. The small sparse update completed in fastbootd. A read-only check on the handset hashed all 2,684,354,560 bytes of the mapped OH root volume and returned SHA-256 `d711d5bc69b17b0c472f1dcdc4234ed6ab9a7f650a13e595d8ca2b915291896e`, matching the full reference image. OH reported boot completion by 34.75 seconds and the grace parameter read 120000. With zero power-key interrupts before the automatic blank, scanout was active at 114.40 seconds. The panel bridge switched off at 122.053 seconds, compared with 48.709 seconds on the preceding boot. The operator saw the boot animation followed immediately by a black screen and saw no clock or desktop during the extended interval. A later short press of the power key also left the screen black. The panel timer explains the later automatic power-off. The first visible failure occurred during the transition out of the animation.

On the next comparison boot, the system service configuration set `GALLIUM_DRIVER=softpipe` for RenderService. Bootanimation and SceneBoard inherited the vendor default of `llvmpipe`. The guest and handset both reported the two different startup environments for RenderService and bootanimation. The N30 read back the full root volume with SHA-256 `fc50072a9dac301aacb7c342a435e5eee16347960b6813a2636d061a9789516f`. The owner saw the boot animation, a black interval, the desktop, and then black again without touching the phone. Boot completion was first observed at 70.48 seconds. Between the samples at 114.35 and 134.45 seconds, the process IDs for RenderService, foundation, the composer and SceneBoard all changed. The installed RenderService restart job resets foundation, allocator and composer. The driver disabled the display bridge at 117.002 seconds, enabled it at 117.701 seconds, and disabled it again at 136.928 seconds. Power-key and touch-contact counts remained zero through 184.98 seconds. The cause of the service restart still needs an exit status or a matching fault report.

### Updates from running OpenHarmony

The currently installed system includes `write_updater` and the updater service. The package command records an update request in `misc`. An N30 updater must then apply the payload to this port's logical volumes. The current first stage opens `ohroot_a` and the OH vendor volume as read-only loop devices, and opens the OH data volume for writing. The port has no verified in-system OTA for that layout. The last handset capture did not reach a working HDC data connection. The diagnostic USB serial implementation only sends boot reports to the host. [First-stage volume mapping](../platform/larry-init.c)

## Source references

- The N30 kernel source matches the revision reported by the installed kernel. [LineageOS SM6375 kernel](https://github.com/LineageOS/android_kernel_oneplus_sm6375/tree/410239fbcdd647b66eca7011b9c3053e52cf1d9d)
- The N30's Halium 16 port documents the vendor ramdisk and hardware adaptation. Its Android vendor baseline differs from the LineageOS capture. [Ubuntu Touch for larry](https://github.com/Warden2048/ubports-larry/tree/8fca75d492efc2d79281c04763caac3d0b476132)
- The public release provides an alternative AArch64 musl interpreter and the emulator kernel used for the PID 1 test. [Eclipse Oniro v7.0.4](https://github.com/eclipse-oniro4openharmony/device_board_oniro/releases/tag/v7.0.4)
- The full platform build uses Linux x86-64 host tools and calls for about 300 GB of free space. The OnePlus 6 implementation supplies the reference for Westlake's eventual app-launch test. [Build host requirements](../../enchilada/README.md#what-you-need) · [Westlake on the OnePlus 6](https://github.com/a2hlab/westlake-oneplus/blob/main/common/westlake/README.md)
