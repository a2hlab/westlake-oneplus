# OnePlus 15 (`infiniti`, SM8850) — OpenHarmony 7.0 Port

OpenHarmony 7.0.0.38 bring-up for the **OnePlus 15** (`CPH2747` / `OP611FL1`, codename `infiniti`, SoC Qualcomm Snapdragon 8 Elite Gen 5 `SM8850` / `canoe`), reusing the shared `fajita` OpenHarmony 7.0 build from [`common/`](../../common/README.md) and the SM8750 bring-up architecture from OnePlus 13 (`ports/dodge`).

## Baseline Hardware Inventory (Slot A, `CPH2747_16.0.10.601(EX01)`)

| Subsystem | Measured Hardware | Bring-Up Status |
|---|---|---|
| Kernel (GKI `6.12.58-android16-6`) | Exact Google CI build `15898589` (`common-android16-6.12-2025-12`, commit `925a103d123c`, 4 KiB pages, byte-for-byte match) | Patch `0001-ohos-ipc-and-logging-6.12.patch` ready (preserves `ANDROID_KABI_RESERVE(7,8)` for 0 KMI diffs); awaiting Linux build |
| Boot & `super` Layout | Boot v4 split (`boot_a` + `init_boot_a` + `vendor_boot_a`, 466 `modules.load.recovery`); `super` = 18.91 GiB (6.88 GiB free with Android slot A untouched) | `infiniti-init` compiled & offline-verified against live `super` LP v10.2 & `vendor_boot_a` (469 modules + cmdline forwarding) |
| Display | BOE `qcom,mdss_dsi_panel_AD296_P_3_A0020_dsc_cmd` (`1272×2772` @ 60–165 Hz, `card0-DSI-1`, `panel0-backlight`, `qcom,spr-pack-type = pentile`) | Patches `0009`–`0011` (DSI primary connector, dumb-mmap fallback, AP-SPR init) ported |
| GPU | `Adreno840v2` (`/dev/kgsl-3d0`, measured KGSL `chip_id=0x44050a31`, 18 MiB GMEM, 3 slices / 6 CCU) | `build-turnip-a840.sh` ready (adds 32-bit KGSL `0x44050A31` to upstream Mesa `a840`) |
| Touch | Synaptics `synaptics-s3910` (`touchpanel`, `20351×44351`, zero-range axes) | `infiniti-touchd` compiled |
| USB | `a600000.ssusb` / `a600000.dwc3` | Wired in `infiniti-init` |
| Wi-Fi & BT | FastConnect 7900 (`cnss2` + `qca_cld3_peach_v2`, `CONFIG_MODULE_SIG_PROTECT=y`), `/dev/btpower` + `/dev/ttyHS0` + `android.hardware.bluetooth@1.0-impl-qti.so` | Scripts prepared; needs GKI-signed `rfkill.ko` |
| Audio | `canoe-mtp-snd-card` + `/vendor/lib64/libagm.so` + `wcd939x` + dual `tfa98xx` PAs | Pending first OH7 boot |
| Remoteprocs / Modem / GNSS / Sensors | `remoteproc2` = ADSP, `remoteproc3` = MSS, `persist` + `modemst1/2` + `fsg/fsc` + `mdm1oemnvbktmp` | Dynamic `remoteproc` discovery wired in `infiniti-bridge.sh` |
| Battery / Vibrator / Clock / NFC / FP / Video / Camera | `oplus_chg_v2`, `qcom-hv-haptics`, `rtc-pm8xxx`, `/dev/nq-nci`, `/dev/fingerprint_dev`, `/dev/video32` & `/dev/video33`, `camera.oemlayer.v2.so` + `camera.qcom.sm8850.so` | Pending first OH7 boot |

> **Slot safety:** On this `CPH2747` unit, **Slot A (`_a`) is active and bootable** while **Slot B (`_b`) is unbootable**. **Never** switch active slot to B, and never modify Android slot A logical partitions or factory calibration partitions. See [`RECOVERY.md`](RECOVERY.md).

## Local verification

```sh
python3 -B -m unittest discover -s . -p 'test_*.py' -v
```
