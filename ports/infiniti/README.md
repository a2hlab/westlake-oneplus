# OnePlus 15 (`infiniti`, SM8850) — OpenHarmony 7.0 Port

OpenHarmony 7.0.0.38 on the **OnePlus 15** (`CPH2747` / `OP611FL1`, codename `infiniti`, SoC Qualcomm Snapdragon 8 Elite Gen 5 `SM8850` / `canoe`), reusing the shared `fajita` OpenHarmony 7.0 system/vendor build from [`common/`](../../common/README.md) and the Qualcomm DRM/Mesa/Android-bridge architecture.

All commands below assume you run them from `ports/infiniti/`.

## Status (cold-boot verified on `CPH2747_16.0.10.601(EX01)`, slot A)

| Subsystem | Status | Notes |
|---|---|---|
| Kernel (GKI `6.12.58-android16-6`) | **Working** | [`kernel/0001-ohos-ipc-and-logging-6.12.patch`](kernel/0001-ohos-ipc-and-logging-6.12.patch) builds against exact Google CI build `15898589` (`common-android16-6.12-2025-12`, commit `925a103d123c`, 4 KiB pages) using `ANDROID_KABI_USE(7, 8)` with **0 KMI diffs**; all stock Android 16 DLKMs load cleanly, exposing `/dev/access_token_id`, `/dev/bbox`, and `/dev/binderfs/*`. |
| First-stage boot (`boot_a` + `init_boot_a`) | **Working** | [`platform/infiniti-init.c`](platform/infiniti-init.c) loads `vendor_boot_a` `/lib/modules/modules.load.recovery` with `/proc/cmdline` `<mod>.<param>=<val>` forwarding, parses multi-extent LP v10.2 `super` metadata on slot A, maps 8 Device-Mapper volumes (`ohroot`, `ohvendor`, `ohdata`, `android_system`, `android_vendor`, `android_odm`, `android_system_dlkm`, `android_vendor_dlkm`) with Android slot A untouched, switches `a600000.ssusb` to `peripheral`, and execs `/bin/init_early`. [`platform/build_boot_v4.py`](platform/build_boot_v4.py) preserves stock AVB0/AVBf footers for the unlocked CN→Global ABL. |
| USB & root `hdc` | **Working** | Enumerates on `a600000.dwc3` with developer mode pre-enabled; permanent wake-lock & `/sys/power/state` guard in [`platform/vendor/infiniti-bridge.sh`](platform/vendor/infiniti-bridge.sh) keeps USB/HDC stable indefinitely alongside a 40-second crash-loop breaker. |
| Display (BOE LTPO OLED + AP-SPR) | **Working** | `qcom,mdss_dsi_panel_AD296_P_3_A0020_dsc_cmd` active at **1272×2772 @ 120 Hz** (60/90/120/144/165 Hz modes, `card0-DSI-1`, `panel0-backlight`). Uses [`0009`](platform/0009-infiniti-dsi-primary-connector.patch), [`0010`](platform/0010-infiniti-gbm-mmap-dumb-fallback.patch), and [`0011`](platform/0011-infiniti-sde-spr-init.patch) to program `SDE_SPR_INIT_CFG_V2` (`prop 273` on CRTC 212) for natural true-color Pentile output. |
| GPU acceleration (Adreno 840v2) | **Working** | `msm_kgsl.ko` (`/dev/kgsl-3d0`, `Adreno840v2`, KGSL `chip_id=0x44050a31`, 18 MiB GMEM, 3 slices / 6 CCU) paired with upstream Mesa Turnip A840 ([`platform/build-turnip-a840.sh`](platform/build-turnip-a840.sh)) and Mesa 25.0.7 Zink overlaid into `/system/lib64/` via `adapt_images.py --mesa-zink-dir`. Verified **0 KGSL faults** across desktop, ArkWeb/YouTube, and native OpenHarmony HAPs. |
| Touchscreen (Synaptics S3910 + OPLUS HBP5) | **Working** | OnePlus 15 uses host-based touch (`oplus_hbp_core` + `oplus_bsp_tp_hbp_syna_s3910`). [`platform/vendor/infiniti-hbp5.sh`](platform/vendor/infiniti-hbp5.sh) launches `/odm/bin/hw/vendor-oplus-hardware-touch-V2-hbp5-service` inside a private mount+binderfs namespace preloaded with [`platform/infiniti_hbp_shim.c`](platform/infiniti_hbp_shim.c) (`libinfiniti_hbp_shim.so`, 0% idle CPU), feeding [`platform/infiniti-touchd.c`](platform/infiniti-touchd.c) (`/dev/uinput`, `20351×44351`). |
| Thermal / CPU Governor | **Working** | `infiniti-mounts.sh` switches `cpufreq` to `schedutil` (`34–37°C` idle). |
| Wi-Fi 7 (FastConnect 7900 / WCN7851) | **Working** | `cnss2.ko` + GKI-signed `rfkill.ko` + `cfg80211.ko` + `qca_cld3_peach_v2.ko` auto-connect `wlan0` on cold boot (~14.5 s). |
| Audio & Mic (SM8850 AudioReach + dual `tfa986x`) | **Working** | [`audio/dodge-audiod.c`](audio/dodge-audiod.c) runs inside the read-only Android chroot (`LD_PRELOAD=/vendor/lib64/libagm.so`) targeting `canoe-mtp-snd-card` (`MI2S-LPAIF-RX-PRIMARY`, 32-bit / 48 kHz, dual NXP `tfa986x` `0-0034` & `0-0035`, `TFA_CHIP_SELECTOR=3`, `TFA Profile=speaker/receiver`, `TFA_CHECK_FEEDBACK=Off`, WCD939x mic). Verified live through `audio_host` (`libaudio_render_adapter.z.so` + `libaudio_capture_adapter.z.so`), ArkWeb YouTube playback, and calibrated speaker volume curves ([`audio_volume_config.xml`](platform/vendor/audio_volume_config.xml)). |
| Camera (Back Main + Front + CDSP JPEG) | **Working** | [`camera/`](camera/) hosts `/odm/lib64/hw/camera.oemlayer.v2.so` inside a private mount+binderfs namespace (`infiniti-camd.sh`) paired with `infiniti_cdsprpcd` (`remoteproc-cdsp`) for SM8850 CamX hardware JPEG encoding and `libcamera_host_vdi_impl_1.0.z.so`. End-to-end `ohcam-test` through OpenHarmony `camera_service`: Back Main (`lcam001`) `1920×1080` preview @ **25.0 fps** + `4096×3072` JPEG (602 ms); Front (`lcam002`) `1920×1080` preview @ **28.6 fps** + `3280×2464` JPEG (505 ms). |
| Hardware H.264 Video Encoder (Iris) | **Working** | [`venc/`](venc/) (`libavcenc_ohos.z.so`) drives `/dev/video33` (`camera_host:vcodec 0666`), encoding 30× 1080p frames in 158 ms (**190 fps**). |
| Battery Gauge (`oplus_chg_v2`) | **Working** | `BatteryService` SA 3302 auto-binds to real `/sys/class/power_supply/battery` after ADSP (`remoteproc-adsp`) comes up (e.g. `100%`, `4.52 V`, `28°C`, `7300 mAh`). |
| Sensors (Qualcomm SSC/SEE) | **Working** | [`sensors/dodge_sensor.c`](sensors/dodge_sensor.c) (`libhdi_sensor.z.so`) exposes all **15 real Qualcomm SSC sensors** (`Qualcomm SSC (infiniti)`) via `sscrpcd` + `remoteproc-adsp`. |
| Bluetooth (WCN7851) | **Working** | [`bt/`](bt/) (`infiniti-btd` + `libbt_vendor.z.so` over `/dev/dodge_bt.sock`) passes `EnableBt` (BR+BLE), `StartBtDiscovery`, `CancelBtDiscovery`, and `DisableBt`. |
| Vibrator (`qcom-hv-haptics`) | **Working** | [`vibrator/dodge_vibrator.c`](vibrator/dodge_vibrator.c) (`libhdi_vibrator.z.so`). |
| Modem & GNSS (`remoteproc-mss`) | **Working** | `rmt_storage` + `tftp_server` + `remoteproc-mss` (`running`), `/dev/at_mdm0` (`ATI` OK), and [`gnss/dodge_gnss_adapter.c`](gnss/dodge_gnss_adapter.c) (`vendorGnssAdapter.so`, QMI LOC service 16). |
| NFC (`/dev/nq-nci`) | **Working** | NCI 2.0 `CORE_RESET` + `CORE_INIT` verified (`29 B INIT_RSP`). |
| ArkWeb / OctoSense Home | **Working** | `infiniti-mounts.sh` strips `"pid"` from `appdata-sandbox.json` (GKI 6.12 omits `CONFIG_PID_NS`); OctoSense Home and YouTube playback run smoothly with touch, natural colors, and speaker audio. |

> **Slot safety:** On this `CPH2747` unit, **Slot A (`_a`) is active and bootable** while **Slot B (`_b`) is unbootable**. **Never** switch active slot to B, and never modify Android slot A logical partitions or factory calibration partitions. See [`RECOVERY.md`](RECOVERY.md).

## Key SM8850 (`infiniti`) Engineering Notes

1. **Zero-KMI-diff GKI `6.12.58` patch:** `0001-ohos-ipc-and-logging-6.12.patch` places OHOS `access_token` fields (`token`, `ftoken`) in `task_struct`'s `ANDROID_KABI_RESERVE(7, 8)` slots so every stock Android 16 `.ko` module loads without ABI mismatch.
2. **AVB footer preservation on CN→Global ABL:** `build_boot_v4.py` copies the stock partition size, `AVB0` block, and updated `AVBf` footer into `boot-oh7-infiniti.img` and `init_boot-oh7-infiniti.img` so Qualcomm ABL's `avb_slot_verify()` boots them cleanly.
3. **Mesa 25.0.7 Zink system-lib overlay:** `fajita`'s stock `/system/lib64/libEGL_mesa.so` (Mesa 25.0.1, compiled without Zink) shadows `/vendor/lib64/chipsetsdk/` and causes `render_service` to crash in `RenderContextGL::SetUpGpuContext`. `adapt_images.py --mesa-zink-dir` overlays Mesa 25.0.7 Zink (`libEGL_mesa.so`, `libGLESv1_CM.so.1.1.0`, `libGLESv2.so.2.0.0`, `libgallium_dri.so`) into `/system/lib64/`.
4. **OPLUS HBP5 host-based touch at 0% idle CPU:** Unlike OnePlus 13, OnePlus 15 runs touch firmware processing in userspace (`vendor-oplus-hardware-touch-V2-hbp5-service`). Without `libinfiniti_hbp_shim.so`, its main thread spins at 100% CPU in `ABinderProcess_joinThreadPool()` when Android's `servicemanager` is absent; preloading the 15-line `pause()` shim keeps idle CPU at 0% while all 5 worker threads process `/dev/hbp0` touch frames natively.
5. **SM8850 AudioReach + dual NXP `tfa986x`:** Uses `MI2S-LPAIF-RX-PRIMARY` at **32-bit** (24-bit fails with `-EIO` per `/odm/etc/backend_conf.xml`), loads `oplus_typec_switch_i2c.ko` + `wcd_usbss_i2c.ko` before `machine_dlkm.ko`, and programs `TFA_CHIP_SELECTOR=3` (speaker) / `1` (earpiece), `TFA Profile=speaker` / `receiver`, and `TFA_CHECK_FEEDBACK=Off`.
6. **SM8850 CamX JPEG requires CDSP:** Loading `leds-qcom-flash.ko` + `smmu_proxy_dlkm.ko` before `camera.ko` brings up `/odm/lib64/hw/camera.oemlayer.v2.so`, while `infiniti_cdsprpcd` + `remoteproc-cdsp` (`running`) is mandatory for CamX hardware JPEG still capture.
7. **Dynamic `remoteproc` numbering:** `infiniti-bridge.sh` resolves `adsp`, `mss`, and `cdsp` by `/sys/class/remoteproc/remoteproc*/name` (`remoteproc2`, `remoteproc3`, `remoteproc4` under OH7 cold boot).

## Layout

```
ports/infiniti/
  model.sh                        Board constants (codename, slot A, panel, UDC, touch)
  device.json                     Measured stock CPH2747 baseline (no private IDs)
  sources.json                    Exact GKI 6.12.58 (build 15898589) & Mesa pins
  RECOVERY.md                     Slot-A safety rules, ABL fastboot quirks, stock recovery
  test_phase1.py                  Offline unit tests (boot v4, AVB, super, configs, XML/JSON)
  kernel/                         GKI 6.12.58 OHOS patch, config fragment, manifest, builder
  platform/                       infiniti-init, touchd, hbp5 shim, clock, Turnip A840,
                                  boot/super/image tooling, display patches 0009-0011, vendor/
  audio/                          SM8850 AudioReach tfa986x daemon + OHOS render/capture adapters
  bt/                             WCN7851 Bluetooth daemon + OHOS libbt_vendor
  camera/                         SM8850 CamX daemon, stubs, VDI impl, CameraProfiles.json, tests
  gnss/                           QMI LOC GNSS vendor adapter
  sensors/                        Qualcomm SSC/SEE 15-sensor HAL
  venc/                           Iris hardware H.264 encoder plugin (/dev/video33)
  vibrator/                       qcom-hv-haptics vibrator HAL
```

## Local verification

```sh
python3 -B -m unittest discover -s . -p 'test_*.py' -v
```
