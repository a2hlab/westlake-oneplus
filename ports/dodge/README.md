# OnePlus 13 (`dodge`, SM8750) — OpenHarmony 7.0 Port

OpenHarmony 7.0.0.38 on the **OnePlus 13** (`CPH2653EEA`, codename `dodge`, SoC Qualcomm Snapdragon 8 Elite `SM8750` / `sun`), reusing the shared `fajita` OpenHarmony 7.0 system/vendor build from [`common/`](../../common/README.md) and the Qualcomm DRM/Mesa bring-up patterns from [`ports/larry`](../larry/README.md).

All commands below assume you run them from `ports/dodge/`.

## Status (hardware-verified on `CPH2653EEA`, slot B)

| Subsystem | Status | Notes |
|---|---|---|
| Kernel (GKI `6.6.118-android15-8`) | **Working** | [`kernel/0001-ohos-ipc-and-logging-6.6.patch`](kernel/0001-ohos-ipc-and-logging-6.6.patch) preserves **0/9,098 KMI symbol diffs** against exact Google CI build `15863337` (`android15-6.6-2026-01_r37`); all 600 stock Android modules load cleanly, exposing `/dev/access_token_id`, `/dev/bbox`, and `/dev/binderfs/*`. |
| First-stage boot (`boot_b` + `init_boot_b`) | **Working** | [`platform/dodge-init.c`](platform/dodge-init.c) loads `vendor_boot` `/lib/modules/modules.load.recovery` (505 modules) **with `/proc/cmdline` `<mod>.<param>=<val>` forwarding** to `finit_module()`, parses multi-extent LP v10.2 `super` metadata (slot B), maps 8 Device-Mapper volumes (`ohroot`, `ohvendor`, `ohdata`, `android_system`, `android_vendor`, `android_odm`, `android_system_dlkm`, `android_vendor_dlkm`), switches `a600000.ssusb` to `peripheral`, and execs `/bin/init_early`. |
| USB & root `hdc` | **Working** | Enumerates on `a600000.dwc3` in ~17 s; permanent wake-lock & `/sys/power/state` read-only guard in [`platform/vendor/dodge-bridge.sh`](platform/vendor/dodge-bridge.sh) keeps USB/HDC stable indefinitely. |
| Display (BOE X2 LTPO OLED) | **Working** | Real `qcom,mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd` active at **1440×3168 @ 120 Hz** (hardware VSync locked at `8.24 ms`, backlight via `panel0-backlight`, `71 mm × 158 mm`). Uses [`0009-dodge-dsi-primary-connector.patch`](platform/0009-dodge-dsi-primary-connector.patch), [`0010-dodge-gbm-mmap-dumb-fallback.patch`](platform/0010-dodge-gbm-mmap-dumb-fallback.patch), and [`0011-dodge-sde-spr-init.patch`](platform/0011-dodge-sde-spr-init.patch) (pins DSPP-capable `crtc-0` and programs SM8750 `SDE_SPR_INIT_CFG_V2` for 4:2:2 Pentile AP-SPR natural color output). |
| OpenHarmony 7.0 Desktop & Apps | **Working** | `render_service`, `composer_host`, `allocator_host`, `foundation`, `accountmgr` (user 100 active), `com.ohos.sceneboard` lock screen + home screen, and native OpenHarmony HAPs run hardware-accelerated at 1440×3168 via **Mesa Zink + Turnip Adreno 830 (`msm_kgsl.ko`)**. |
| Touchscreen (Synaptics S3910) | **Working** | Probed on `spi0.0` (`touchpanel`, `23040×50688`), auto-started by `dodge_bridge.cfg` via [`platform/dodge-touchd.c`](platform/dodge-touchd.c) over `/dev/uinput` (`deviceType: 17`) without rebuilding out-of-tree OPLUS touch modules. |
| GPU acceleration (Adreno 830) | **Working** | `msm_kgsl.ko` auto-loaded in `dodge-mounts.sh` (`/dev/kgsl-3d0`, `Adreno830v2`), paired with standalone upstream Mesa `main` Turnip A8xx KGSL ([`platform/build-turnip-a8xx.sh`](platform/build-turnip-a8xx.sh), Vulkan 1.4.370) plugged into Mesa 25.0.7 Zink (`OpenGL ES 3.2`). Verified 100/100 1440×3168 window frames PASS (`0.22 ms` draw, `0.13 ms` swap, `4.29 ms` GPU fence, 0 KGSL faults). |
| Thermal / CPU Governor | **Working** | `dodge-mounts.sh` switches `cpufreq` from bootloader `performance` default to `schedutil`, keeping temperatures low under desktop and app load. |
| Wi-Fi (FastConnect 7900 / WCN7851) | **Working** | PCIe `cnss2.ko` (`peach_v2`, `regdb.bin` + `bdwlan.b0e`) + GKI-signed `rfkill.ko` + `cfg80211.ko` + `ipam.ko` + `qca_cld3_peach_v2.ko` bring up `wlan0` / `p2p0` / `wifi-aware0` without needing the modem or `cnss-daemon`; `wifi_host`, `wpa_host`, `hostapd_host`, and `wifi_manager_service` scan 2.4/5/6 GHz networks directly in OpenHarmony Settings. |
| Persistent RTC / Wall Clock | **Working** | [`platform/dodge-clock.c`](platform/dodge-clock.c) restores `CLOCK_REALTIME` in `pre-init` from PMIC `rtc-pm8xxx` (`/sys/class/rtc/rtc0/since_epoch`) + `/data/vendor/time/ats_2` and watches `TFD_TIMER_CANCEL_ON_SET` as `uid=time` to persist NTP/Settings updates across reboots. |
| Audio (ADSP + AudioReach + Multi-Route + BT A2DP/SCO) | **Working** | Cold-boot brings up ADSP (`remoteproc0`), `pd-mapper`, FastRPC `adsprpcd`/`audioadsprpcd` in a read-only Android chroot ([`dodge-android-root.sh`](platform/vendor/dodge-android-root.sh)), `sun-mtp-snd-card` (44 DAI links, dual Awinic `aw882xx` `0x2308` stereo smart PAs on `MI2S-LPAIF-RX-SECONDARY`, WCD939x analog mics/headset on `CODEC_DMA-LPAIF_RXTX-*`), and in-process AudioReach daemon [`audio/dodge-audiod.c`](audio/dodge-audiod.c) (`LD_PRELOAD=/vendor/lib64/libagm.so`, `PCM_LL_PLAYBACK` + `DEVICEPP_RX_AUDIO_MBDRC` + Device MFC `0xC0000019` 32-bit config). Supports **8 live-verified routes**: Speaker, Earpiece, Wired USB-C Analog Headset, USB-C Digital Audio, BT SCO, Internal Mic, Headset Mic, and USB Mic, plus `a2dp_host` (`-i 2`) and [`audio_policy_config.xml`](platform/vendor/audio_policy_config.xml) / [`audio_volume_config.xml`](platform/vendor/audio_volume_config.xml). Verified audible stereo playback, `-52..0 dB` volume curve, and acoustic mic loopback (`+70 dB` SNR). |
| Battery Gauge (`oplus_chg_v2` / PMIC GLINK) | **Working** | `oplus_chg_v2` exposes real `/sys/class/power_supply/{battery,usb,wireless}` + `ucsi-source-psy-*` once ADSP (`remoteproc0`) boots. [`dodge-bridge.sh`](platform/vendor/dodge-bridge.sh) clears stale mock files and restarts `power_host` once `/sys/class/power_supply/battery/capacity` appears, so `BatteryService` and the status bar report live capacity, voltage, temperature, charging state, and plug type on cold boot. |
| ArkWeb / `nwebspawn` & Web Video | **Working** | Android 15 GKI 6.6 disables `CONFIG_PID_NS`, causing `nwebspawn` `clone(..., CLONE_NEWNET \| CLONE_NEWPID)` to fail with `EINVAL (22)`. [`dodge-mounts.sh`](platform/vendor/dodge-mounts.sh) bind-mounts a sanitized `/system/etc/sandbox/appdata-sandbox.json` without `"pid"` (retaining `CLONE_NEWNET`, mount sandbox, and isolated render UIDs) before `nwebspawn` starts. Verified hardware-accelerated ArkWeb rendering in `ohos.samples.browser1` and live YouTube video + audio playback inside OctoSense. |
| Vibrator / Haptics (`qcom-hv-haptics`) | **Working** | Pure-C [`vibrator/dodge_vibrator.c`](vibrator/dodge_vibrator.c) replaces `/vendor/lib64/libhdi_vibrator.z.so` under stock `libhdi_vibrator_impl.z.so` (`vibrator_host` with `input` GID), driving PMIH010x LRA via Linux `EV_FF` (`FF_CONSTANT` + `FF_GAIN` intensity modulation + preset effects). Verified end-to-end via `OH_Vibrator_PlayVibration`. |
| Bluetooth (`WCN7851` FastConnect 7900 / BT 6.0) | **Working** | In-chroot bionic daemon [`bt/dodge-btd.c`](bt/dodge-btd.c) loads stock Qualcomm `android.hardware.bluetooth@1.0-impl-qti.so` (forked per session with Binder NDK stubs, `BT_CMD_KERNEL_PANIC` `0xBFC1` ioctl guard, and serial-derived deterministic BD_ADDR) to sequence `/dev/btpower`, download Peri/TME-L/BT firmware & NVM over `/dev/ttyHS0`, and relay raw H4 frames over `/dev/dodge_bt.sock` to [`bt/dodge_bt_vendor.c`](bt/dodge_bt_vendor.c) (`libbt_vendor.z.so` -> `blue_host` -> `bluetooth_service`, with 500 ms delayed `initCb`). Verified across consecutive ON → Classic/BLE discovery → OFF cycles. |
| Sensors (Qualcomm SSC/SEE, 15 real sensors) | **Working** | [`dodge-android-root.sh`](platform/vendor/dodge-android-root.sh) copies `/persist/sensors` read-only (`ro,noload`) into chroot tmpfs and `dodge-bridge.sh` starts `sscrpcd sensorspd adsp` before ADSP (`remoteproc0`) boots. Pure-C [`sensors/dodge_sensor.c`](sensors/dodge_sensor.c) replaces `/vendor/lib64/libhdi_sensor.z.so` under stock `libhdi_sensor_impl.z.so` (`sensor_host`), talking directly to QRTR QMI service 400 (`SNS_SERVICE`) via hand-encoded protobufs. Verified all 15 real sensors (`isMockSensor:false`: accelerometer, gyroscope + uncal, magnetometer + uncal, barometer, ambient light, proximity, gravity, linear accel, rotation vector, orientation, game RV, geomagnetic RV, pedometer) streaming live through `SensorService` (`libohsensor.so`). |
| Modem (`remoteproc1` MSS) + GNSS (GPS) + Cellular RIL | **Working** | [`dodge-android-root.sh`](platform/vendor/dodge-android-root.sh) snapshots `modemst1`, `modemst2`, `fsg`, `fsc`, `oplusdycnvbk`, and `oplusstanvbk_b` read-only into 64 MiB tmpfs loop devices (`/dev/rmt_ram`, zero UFS writes) and copies `persist/{rfs,hlos_rfs}` read-only into chroot tmpfs. `dodge_rmt_storage` + `dodge_tftp_server` boot `remoteproc1` (`4080000.remoteproc-mss`). Pure-C [`gnss/dodge_gnss_adapter.c`](gnss/dodge_gnss_adapter.c) (`/vendor/lib64/vendorGnssAdapter.so` -> `location_host` `-i 25`) streams live 1 Hz QMI LOC satellite reports over QRTR; `riladapter_host` (`-i 14`) binds `/vendor/lib64/libril_vendor.z.so` to `/dev/at_mdm0`. |
| NFC (`nxp-nci.ko` SN220) & Ultrasonic Fingerprint | **Working** | `nxp-nci.ko` exposes `/dev/nq-nci` (verified NXP SN220 NCI 2.0 `CORE_RESET` + `CORE_INIT` handshake; note the shared `fajita` OHOS rootfs does not ship `nfc_service` SA). `oplus_bsp_uff_fp_driver` exposes `/dev/fingerprint_dev` with `fingerprint_auth_host` (`-i 24`) active on cold boot. |
| Hardware H.264 Video Encoder (Iris35 VPU `/dev/video33`) | **Working** | `msm_video.ko` exposes Qualcomm Iris35 `/dev/video32` (decoder) and `/dev/video33` (encoder). Zero-kernel-header V4L2 M2M implementation [`venc/dodge_venc.c`](venc/dodge_venc.c) + [`venc/avcenc_ohos.c`](venc/avcenc_ohos.c) installs `/vendor/lib64/passthrough/indirect/libavcenc_ohos.z.so` and also backs camera video recording in the VDI. Verified 1080p encoding at ~6.0 ms/frame (166 fps) with Annex-B SPS/PPS + IDR/P frames and zero kernel errors. |
| Camera (50MP Back Main + 32MP Front, CamX HAL3.7) | **Working** | `camera.ko` + `camera_extension.ko` + `msm-eva.ko` (`/dev/cvp`) load cleanly on cold boot. In-chroot bionic daemon [`camera/android/dodge_camd.c`](camera/android/dodge_camd.c) (built without Android NDK against stock bionic/vendor `.so`s via [`bionic_cam_abi.h`](camera/android/bionic_cam_abi.h) + SnapAlloc [`gralloc_shim.cpp`](camera/android/gralloc_shim.cpp) + private `binderfs` [`binder_env_stub.c`](camera/android/binder_env_stub.c)) loads `/odm/lib64/hw/camera.oemlayer.so`, implements SM8750 HAL3.7 + HAL3.5+ buffer management, and maps client camera `0 -> HAL 2` (Back Main 50MP Sony LYT-808, `4096×3072`) and `1 -> HAL 1` (Front 32MP Sony IMX615, `3280×2464`). OpenHarmony VDI [`camera/vdi/`](camera/vdi/) (`libcamera_host_vdi_impl_1.0.z.so` + `camera_host_config.hcb` + `CameraProfiles.json` bind-mounted at `/sys_prod`) bridges `camera_host` (`uid=3028`) to `@dodge-camd`. Cold-boot verified end-to-end via both `ohcam-test` and the stock `com.ohos.camera` app: 29.5 fps 1440×1080 preview, saved `4096×3072` back and `3280×2464` front JPEGs, and 1080p hardware H.264 MP4 video recording with audio via Iris35 `/dev/video33` plus Gallery thumbnails. |
| Power / Screen-Off & Suspend | **Working** | Screen-off (`power-shell suspend`) blanks BOE X2 OLED and puts Synaptics S3910 into low-power gesture mode (`0x09`); wakeup (`power-shell wakeup`) restores natural AP-SPR colors, backlight, and touch cleanly. Kernel `pm_test=freezer` verified clean freeze/thaw across all daemons (2 ms). Default `dodge_no_suspend` wake lock keeps USB/HDC reliable on-cable (on VBUS `a600000.dwc3` also returns `-EBUSY` in `prepare`); touch `/data/dodge-allow-suspend` to opt into off-cable kernel `mem` suspend without reflashing. |

## Known issues

- None for the subsystems marked **Working** above. Note that the shared `fajita` OpenHarmony 7.0 system image does not ship the higher-level `nfc_service` SA, so NFC is verified at the kernel/NCI 2.0 transport level (`/dev/nq-nci`).

## Key differences from OnePlus Nord N30 (`ports/larry`)

1. **Android Boot Header v4 split + GKI 6.6.118:** The OnePlus 13 uses separate `boot_b` (kernel only) and `init_boot_b` (legacy-LZ4 ramdisk only) partitions, plus a 514-module `vendor_boot_b` ramdisk. [`platform/build_boot_v4.py`](platform/build_boot_v4.py) packs both v4 images cleanly while preserving stock OS version and `cmdline`.
2. **Kernel module parameter forwarding from `/proc/cmdline`:** Linux `finit_module()` does not automatically apply `/proc/cmdline` `<module>.<param>=<val>` tokens to out-of-tree `.ko` modules. `dodge-init.c` implements Android `libmodprobe`-style matching so `msm_drm.ko` receives ABL's `dsi_display0=qcom,mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd:...` (instead of falling back to a 1080×2400 dummy panel) and `oplus_bsp_tp_custom.ko` receives `synaptics-s3910`.
3. **Multi-extent `super` volumes & mixed filesystems:** Slot B logical partitions span up to 30 linear extents with EROFS (`vendor_b`, `odm_b`, `system_dlkm_b`) and ext4 (`vendor_dlkm_b`, `ohroot_b`, `ohvendor_b`, `ohdata_b`). `dodge-init.c` builds multi-target `dm-linear` tables directly via `/dev/mapper/control`.
4. **SM8750 USB peripheral switch:** `/sys/class/udc/a600000.dwc3` only registers after writing `"peripheral"` to `/sys/bus/platform/devices/a600000.ssusb/mode`.
5. **SM8750 `msm_drm` multi-connector, `GbmMmap`, and Pentile AP-SPR quirks:**
   - `msm_drm` exposes `DP-1`, `DSI-1`, `Virtual-1`, and `Virtual-2`. [`platform/0009-dodge-dsi-primary-connector.patch`](platform/0009-dodge-dsi-primary-connector.patch) filters `DrmDevice::FindAllConnector` to connected `DRM_MODE_CONNECTOR_DSI` so `DSI-1` owns `displayId=0` and CRTC pipe 0, and adds a monotonic 60 Hz fallback when `drmWaitVBlank` fails during CMD-mode idle.
   - On SM8750 Linux 6.6 `msm_drm`, direct `mmap()` on a dumb-buffer `prime_fd` returns `EINVAL`. [`platform/0010-dodge-gbm-mmap-dumb-fallback.patch`](platform/0010-dodge-gbm-mmap-dumb-fallback.patch) falls back in `GbmMmap()` to `drmPrimeFDToHandle()` → `DRM_IOCTL_MODE_MAP_DUMB` → `mmap()` → `DRM_IOCTL_GEM_CLOSE` on `/dev/dri/renderD128`.
   - BOE X2 (`AA569_P_3_A0019`) is a 4:2:2 Pentile AP-SPR panel (`qcom,spr-pack-type = "pentile"`, `qcom,src-chroma-format = 1`), and only `crtc-0` exposes Qualcomm DSPP/SPR properties (`SDE_SPR_INIT_CFG_V2`). Without programming SPR, colors shift heavily toward magenta/green. [`platform/0011-dodge-sde-spr-init.patch`](platform/0011-dodge-sde-spr-init.patch) pins `DrmDevice::FindAllCrtc` to SPR-capable CRTCs and commits the 304-byte `SDE_SPR_INIT_CFG_V2` blob (`2DAvg`, `YYGM`, `PhaseInc=8`, `PhaseRepeat=2`, PBA enabled) so `msm_drm` programs DSPP0 (`0x6a400`) and DSPP1 (`0x6b400`) on boot and across idle power collapse.
6. **Synaptics S3910 zero-range input axes:** Stock `touchpanel` reports `[0..0]` for `ABS_PRESSURE`, `ABS_MT_WIDTH_MAJOR`, `ABS_MT_TOOL_TYPE`, and `ABS_MT_PRESSURE`, causing libinput to skip it. [`platform/dodge-touchd.c`](platform/dodge-touchd.c) grabs `touchpanel` and re-emits clean protocol-B multitouch events through `/dev/uinput` (and forwards `notify_panel_blank=1` on DPMS resume). An out-of-tree kernel source patch is also included at [`kernel/0002-synaptics-tcm-axis-ranges.patch`](kernel/0002-synaptics-tcm-axis-ranges.patch).
7. **SM8750 PCIe Wi-Fi 7 (`WCN7851` / `peach_v2`) & GKI `rfkill.ko`:** Because `CONFIG_MODULE_SIG_PROTECT=y` rejects Google-signed `system_dlkm/rfkill.ko` (`rfkill_alloc` is a protected symbol), `adapt_images.py --rfkill-ko` installs the `rfkill.ko` signed by our own GKI build into `/vendor/lib/modules/rfkill.ko`. `dodge-mounts.sh` merges `odm/etc/wifi/peach` (`regdb.bin`, `bdwlan.b0e`) with `firmware_mnt/image/peach` (`amss20.bin`) and symlinks `WCNSS_qcom_cfg.ini`; `dodge-bridge.sh` loads `cnss2.ko`, triggers `/sys/kernel/cnss/fs_ready`, loads `rfkill`/`cfg80211`/`ipam`/`qca_cld3_peach_v2`, and brings up `wlan0` for `wifi_host`/`wpa_host`/`wifi_manager_service`.
8. **Pre-init `/dev/access_token_id` race, `syncexec`, & A/B slot retry counter:** On SM8750, OpenHarmony `init` can fork `boot`-mode services (`samgr`, `appspawn`) a few milliseconds before `ueventd` creates `/dev/access_token_id`, leaving `samgr` without a native AccessToken (`callingTokenId=5555`) so `SAFWK` rejects dynamic multi-SA loading (`WifiScan` / `DhcpClient`) and `device_manager` fails permission checks. `init.dodge.cfg` waits synchronously for `/dev/access_token_id` and `/dev/bbox` in `pre-init` and reloads native tokens, while `dodge_bridge.cfg` uses `syncexec` for `dodge-mounts.sh` so `/vendor/android/*` and `/dev/kgsl-3d0` are ready before `mksandbox` and `dodge-bridge.sh`. `dodge-bridge.sh` also runs `post_boot_setup` after settling past 40 s to apply OLED brightness/timeout and guard `StorageDaemon` / `OsAccount 100`. Because OpenHarmony does not invoke Android `bootctl`, ABL decrements `slot-retry-count:b` on every reboot; run `fastboot set_active b` (included in `flash_dodge.py --phase boot`) to refresh it back to `7`.
9. **SM8750 AudioReach without Binder/HIDL + Device MFC (`0xC0000019`) + OnePlus 13 Volume Curves:** Qualcomm AudioReach (`sun-mtp-snd-card`) routes audio through ADSP SPF graphs configured via `libagm.so` + TinyALSA plugin card 100 rather than direct ALSA PCMs. Loading `frpc-adsprpc.ko` and the SM8750 audio DLKMs before starting `pd-mapper`, `adsprpcd`, `audioadsprpcd`, and `remoteproc0` lets ADSP `audio_pd` load its dynamic DSP modules from `/vendor/dsp/adsp/`. Running [`audio/dodge-audiod.c`](audio/dodge-audiod.c) inside the read-only Android chroot with `LD_PRELOAD=/vendor/lib64/libagm.so` places `libagm.so` in bionic's global symbol group so `libagm_mixer_plugin.so` and `libagm_pcm_plugin.so` resolve `agm_*` directly in-process instead of calling binder-backed `libagmclient.so`. In the `PCM_LL_PLAYBACK` + `DEVICEPP_RX_AUDIO_MBDRC` (`0xA100000E` + `0xAC000002`, `ikv=1`) ACDB graph, `configure_mfc()` MUST be called on the Device MFC module (`tag 0xC0000019`, `48000 Hz / 2 ch / 32-bit`) right after `connect_agm_audio_intf_to_stream()` so audio reaches `MI2S-LPAIF-RX-SECONDARY` and engages both `aw882xx` Class-D smart PAs (`reg:0x01=0x0311`/`0x2311`, preserving factory `Music` profile `init_volume` stereo balance `0x40`/`0x30` with `aw_dev_{0,1}_volume=0`). OpenHarmony's `audio_host` (`libaudio_primary_impl_vendor.z.so`) streams PCM over `/dev/dodge_audio.sock` through our minimal 4-symbol [`dodge_audio_render.c`](audio/dodge_audio_render.c) and [`dodge_audio_capture.c`](audio/dodge_audio_capture.c) adapters, while [`platform/vendor/audio_volume_config.xml`](platform/vendor/audio_volume_config.xml) (installed at `/vendor/etc/audio/audio_volume_config.xml`, resolved ahead of `/system/etc/audio/` via OHOS `config_policy` `/chipset` precedence) replaces OH7's flat `-27..0 dB` generic speaker table with OnePlus 13's stock `-52..0 dB` (`MUSIC`) / `-52..-2.5 dB` (`RING`) / `-64..-5.0 dB` (`ALARM`) curves.
10. **ArkWeb `nwebspawn` without `CONFIG_PID_NS`:** Stock Android 15 GKI 6.6 omits `CONFIG_PID_NS`, while OpenHarmony 7's `libappspawn_sandbox.z.so` bypasses `const.sandbox.pidns.support` in `nwebspawn` mode and requests `sandboxNsFlags=0x60000000` (`CLONE_NEWNET | CLONE_NEWPID`) from `/system/etc/sandbox/appdata-sandbox.json` (`__internal__.com.ohos.render` / `__internal__.com.ohos.gpu`), failing every WebView renderer fork with `EINVAL (22)`. Rather than breaking GKI KMI with a `CONFIG_PID_NS` kernel rebuild, [`dodge-mounts.sh`](platform/vendor/dodge-mounts.sh) bind-mounts a sanitized copy without `"pid"` over `/system/etc/sandbox/appdata-sandbox.json` in `pre-init` (keeping `CLONE_NEWNET`, mount namespace isolation, and isolated render UIDs).
11. **Battery gauge vs. ADSP (`qti_pmic_glink`) startup race:** On SM8750, `oplus_chg_v2` registers `/sys/class/power_supply/battery` via `qti_pmic_glink` only after ADSP (`remoteproc0`) boots (~2 s after `power_host` starts). OpenHarmony 7's `PowerSupplyProvider::InitBatteryPath()` checks `/sys/class/power_supply/battery` once at startup and otherwise permanently locks onto mock files under `/data/service/el0/battery` (`11%`, `4123456 uV`). [`dodge-bridge.sh`](platform/vendor/dodge-bridge.sh) waits for `/sys/class/power_supply/battery/capacity` after ADSP starts, removes any stale mock directories, and restarts `power_host` once if it is not yet bound to the real sysfs device.
12. **SM8750 Camera HAL3.7 (`camera.oemlayer.so`) + SnapAlloc + HAL Buffer Management without Android NDK:** On SM8750 Android 15, `camera.qcom.so` expects OPLUS's wrapper `/odm/lib64/hw/camera.oemlayer.so` and uses an extended HAL3.7 ABI (`HMI` `init` at `+0x148`, `camera3_device_ops_t::process_capture_request` at `+40`, `flush` at `+64`, 40-byte `camera3_stream_buffer_t`, mandatory HAL3.5+ `request_stream_buffers`/`return_stream_buffers` callbacks with `&null_handle` in `process_capture_request()`), plus Qualcomm SnapAlloc (`GrallocSnapHelper::Allocate` + `Import`) so CamX's `InternalZSLYuv2Jpeg` finds a registered `SnapHandle` via `QtiMapper5` for `HAL_PIXEL_FORMAT_BLOB` JPEG output. Inside a private `unshare -m` + private `binderfs` mount namespace, `dodge-camd` spawns private `servicemanager`, `vndservicemanager`, and `vendor.qti.hardware.display.allocator-service` preloaded with [`binder_env_stub.c`](camera/android/binder_env_stub.c) (serving `/system|/vendor|/odm/build.prop` and guarding `OLooper::pollOnce` / SELinux / VINTF), mapping client cameras `0 -> HAL 2` (Back Main 50MP) and `1 -> HAL 1` (Front 32MP) to avoid OPLUS's proprietary `MultiCameraPlugin` session vendor tags on logical camera `0`.

## Layout

```
ports/dodge/
  model.sh                        Board constants (codename, slot B, panel, UDC, touch)
  device.json                     Measured stock CPH2653EEA baseline
  sources.json                    Pinned Google GKI 6.6.118 & reference commit hashes
  layout-verified.json            Offline-verified stock slot B super layout
  RECOVERY.md                     Backup & restore procedures (slot B safety rules)
  kernel/
    0001-ohos-ipc-and-logging-6.6.patch   OpenHarmony AccessToken/HiLog/HiEvent/Binder for GKI 6.6 (0 KMI diffs)
    0002-synaptics-tcm-axis-ranges.patch  Reference touch axis fix for OPLUS syna_tcm2.c
    ohos-dodge.fragment                   Kconfig fragment for GKI build
    manifest_15863337.xml                 Exact Google CI build 15863337 manifest
    build-dodge-kernel.sh                 Reproducible GKI + KMI-verified kernel build script
  audio/
    dodge_audio_proto.h           Unix socket IPC protocol (/dev/dodge_audio.sock, 8 routes)
    dodge-audiod.c                In-process AudioReach/AGM daemon (runs in read-only Android chroot)
    dodge_audio_render.c          OpenHarmony 7.0 libaudio_render_adapter.z.so (speaker/earpiece/headset/USB/BT SCO)
    dodge_audio_capture.c         OpenHarmony 7.0 libaudio_capture_adapter.z.so (WCD939x/headset/USB mics)
    build-audio.sh                Builds dodge-audiod + render/capture adapters with OHOS native Clang
  vibrator/
    dodge_vibrator.c              OpenHarmony 7.0 libhdi_vibrator.z.so (qcom-hv-haptics EV_FF LRA driver)
    build-vibrator.sh             Builds libhdi_vibrator.z.so locally with OHOS native Clang
  bt/
    dodge_bt_proto.h              Unix socket H4 handshake protocol (/dev/dodge_bt.sock)
    dodge-btd.c                   In-chroot WCN7851 Bluetooth daemon (stock QTI HAL + panic ioctl guard)
    dodge-btd.map                 Version script exporting Binder NDK ServiceManager stubs
    dodge_bt_vendor.c             OpenHarmony 7.0 libbt_vendor.z.so (BLUETOOTH_VENDOR_LIB_INTERFACE)
    build-bt.sh                   Builds dodge-btd + libbt_vendor.z.so locally with OHOS native Clang
  sensors/
    dodge_sensor.c                OpenHarmony 7.0 libhdi_sensor.z.so (zero-dep QRTR QMI 400 SSC client)
    build-sensors.sh              Builds libhdi_sensor.z.so locally with OHOS native Clang
  gnss/
    dodge_gnss_adapter.c          OpenHarmony 7.0 vendorGnssAdapter.so (QRTR QMI LOC GNSS client)
    build-gnss.sh                 Builds vendorGnssAdapter.so locally with OHOS native Clang
  venc/
    dodge_venc.h, dodge_venc.c    Self-contained V4L2 M2M Qualcomm Iris35 H.264 encoder (/dev/video33)
    avcenc_ohos.c                 OpenHarmony 7.0 libavcenc_ohos.z.so plugin (InitEncoder/EncodeProcess/ReleaseEncoder)
    build-venc.sh                 Builds libavcenc_ohos.z.so locally with OHOS native Clang
  camera/
    proto/camd_proto.h            Abstract SOCK_SEQPACKET IPC protocol (@dodge-camd)
    client/camd_client.{h,c}      Shared C client for camera_host VDI & camd-test
    android/                      dodge_camd.c, camprobe.c, bionic_cam_abi.h, gralloc_shim.cpp, hal_env.c, binder_env_stub.c, thermal_stub.c, cvface_stub.c
    vdi/                          OpenHarmony libcamera_host_vdi_impl_1.0.z.so C++ VDI + build_vdi.py
    config/camera_host_config.hcs HDF VDI configuration (compiled to camera_host_config.hcb)
    vendor/                       dodge-camd.sh, dodge-camera-host.sh, sys_prod/etc/camera/CameraProfiles.json
    tools/                        camd_test.c, ohcam_test.cpp, build_ohcam.py
    build-camd.sh                 Builds dodge-camd, camprobe, camd-test, and stubs locally with OHOS native Clang
  platform/
    dodge-init.c                  PID 1 first-stage init (modules + cmdline params + LP DM + binderfs + USB)
    dodge-probe.c                 90 s self-returning USB-ACM diagnostic init for bring-up
    dodge-touchd.c                Userspace uinput bridge for Synaptics S3910 + display resume helper
    dodge-clock.c                 Persistent wall-clock helper over read-only PMIC rtc-pm8xxx
    build-first-stage.sh          Builds inspect-dodge (host) + init-dodge, dodge-touchd & dodge-clock (ARM64 OHOS)
    build-turnip-a8xx.sh          Builds standalone upstream Mesa Turnip A8xx KGSL Vulkan ICD (Adreno 830)
    build_boot_v4.py              Android Boot v4 packer/unpacker & OHOS CPIO ramdisk rewriter
    rebuild_display_libs.py       Rebuilds patched libdisplay_composer_vendor.z.so & libdisplay_buffer_vendor.z.so
    0009-dodge-dsi-primary-connector.patch
    0010-dodge-gbm-mmap-dumb-fallback.patch
    0011-dodge-sde-spr-init.patch
    adapt_images.py               Adapts fajita system.img & vendor.img for dodge
    super_plan.py                 Offline super partition space planner
    flash_dodge.py                Guarded fastboot/fastbootd flasher (never touches protected partitions)
    vendor/                       dodge_bridge.cfg, dodge-bridge.sh, dodge-mounts.sh, dodge-android-root.sh, audio_volume_config.xml, audio_policy_config.xml
  inventory.py, capture.py, inspect_boot.py, layout.py, kernel_inputs.py, backup_calibration.py
  test_*.py                       50+ offline unit tests
```

## Build overview

1. **Back up the phone first** (see [`RECOVERY.md`](RECOVERY.md)): capture stock `boot_b`, `init_boot_b`, `vendor_boot_b`, `dtbo_b`, `vbmeta*`, `super`, plus `persist`, `modemst1`, `modemst2`, `fsg` into `private/` (git-ignored).
2. **Build the OHOS GKI 6.6.118 kernel** on Linux:
   ```sh
   bash kernel/build-dodge-kernel.sh
   ```
3. **Build OpenHarmony 7.0 (`out/fajita`)** and **Mesa 25.0.7 (`msm_drm`)** using [`ports/enchilada/scripts`](../enchilada/scripts) and [`ports/larry/gpu/build-gpu.sh`](../larry/gpu/build-gpu.sh).
4. **Rebuild the patched display HAL libraries** on the Linux build server:
   ```sh
   python3 platform/rebuild_display_libs.py \
     --oh-root ~/oh70/src \
     --patches-dir ../larry/platform \
     --extra-patch platform/0009-dodge-dsi-primary-connector.patch \
     --extra-patch platform/0010-dodge-gbm-mmap-dumb-fallback.patch \
     --extra-patch platform/0011-dodge-sde-spr-init.patch \
     --out ./out/display-libs
   ```
5. **Build first-stage helpers and AudioReach bridge** (requires OpenHarmony native Clang SDK, plus stock `libc.so`/`libdl.so`/`libagm.so`/`libagmmixer.so`/`libtinyalsa.so` pulled from slot B for `dodge-audiod`):
   ```sh
   OHOS_NATIVE_SDK=/path/to/ohos-sdk/native bash platform/build-first-stage.sh
   OHOS_NDK=/path/to/ohos-sdk/native BIONIC_LIB_DIR=/path/to/bionic_libs bash audio/build-audio.sh
   ```
6. **Adapt images & pack Boot v4 pair:** use `platform/adapt_images.py` (passing `--audiod`, `--audio-render-so`, `--audio-capture-so` alongside the display/touch/clock/Turnip/rfkill outputs) and `platform/build_boot_v4.py`, then flash slot B (`ohroot_b`, `ohvendor_b`, `ohdata_b`, `boot_b`, `init_boot_b`) via `fastbootd` / `fastboot` (remember: entering `fastbootd` requires stock `init_boot_b.img` flashed temporarily in `init_boot_b`, then restoring `init_boot-oh7-dodge.img` in bootloader before rebooting).

> **Slot safety:** On `CPH2653EEA` with `slot-unbootable:a: yes`, **never** switch active slot to A, and never modify `persist`, `modemst1`, `modemst2`, `fsg`, `system_b`, `odm_b`, `vendor_b`, `vendor_dlkm_b`, `system_dlkm_b`, `recovery_b`, `vendor_boot_b`, `dtbo_b`, `vbmeta*`, or `userdata`.

## Local verification

```sh
python3 -B -m unittest discover -s . -p 'test_*.py' -v
```
