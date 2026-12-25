"""Tests for OnePlus 13 (dodge) Phase 1 OpenHarmony 7 kernel patches and boot/super tools."""
import gzip
import json
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "platform"))
import build_boot_v4  # noqa: E402
import super_plan  # noqa: E402
import backup_calibration  # noqa: E402
import adapt_images  # noqa: E402
import rebuild_display_libs  # noqa: E402
import flash_dodge  # noqa: E402

PATCH_IPC = ROOT / "kernel/0001-ohos-ipc-and-logging-6.6.patch"
PATCH_TOUCH = ROOT / "kernel/0002-synaptics-tcm-axis-ranges.patch"
FRAGMENT = ROOT / "kernel/ohos-dodge.fragment"
BUILD_SCRIPT = ROOT / "kernel/build-dodge-kernel.sh"
ACK_SRC = ROOT / "private/source-check/ack"
SYNA_SRC = ROOT / "private/source-check/syna_tcm2.c"
BACKUP_DIR = ROOT / "private/CPH2653-16.0.10.600-b"
INSPECT_BIN = ROOT / "platform/out/inspect-dodge"


def run_git(cwd, *args):
    return subprocess.run(
        ["git", "-C", str(cwd), *args],
        env={"GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null", "PATH": "/usr/bin:/bin:/opt/homebrew/bin"},
        check=True,
        capture_output=True,
        text=True,
    )


def make_cpio_entry(name: str, mode: int, data: bytes) -> bytes:
    raw_name = name.encode("utf-8") + b"\0"
    fields = [0, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(raw_name), 0]
    out = bytearray(b"070701" + b"".join(f"{f:08x}".encode("ascii") for f in fields) + raw_name)
    out.extend(bytes(-len(out) % 4))
    out.extend(data)
    out.extend(bytes(-len(out) % 4))
    return bytes(out)


class Phase1KernelTests(unittest.TestCase):
    def test_fragment_enables_required_ohos_configs(self):
        text = FRAGMENT.read_text()
        for line in (
            "CONFIG_ACCESS_TOKENID=y",
            "CONFIG_HILOG=y",
            "CONFIG_HIEVENT=y",
            "CONFIG_HILOG_BUFFER_SIZE=4096",
            "CONFIG_BBOX_BUFFER_SIZE=2048",
        ):
            self.assertIn(line, text)

    def test_ipc_patch_preserves_gki_kabi_and_linux66_apis(self):
        patch = PATCH_IPC.read_text()
        self.assertIn("ANDROID_KABI_USE(7, u64 token);", patch)
        self.assertIn("ANDROID_KABI_USE(8, u64 ftoken);", patch)
        self.assertIn("class_create(HIEVENT_DEV_NAME);", patch)
        self.assertIn("iter_iov(from)", patch)
        self.assertIn("static __poll_t hievent_poll", patch)
        self.assertIn("BINDER_GET_SENDER_INFO", patch)
        self.assertIn("NWEBSPAWN_UID", patch)
        self.assertNotIn("char msg[0];", patch)

    def test_build_script_syntax(self):
        subprocess.run(["bash", "-n", str(BUILD_SCRIPT)], check=True)

    @unittest.skipUnless(ACK_SRC.is_dir(), "requires local exact Linux 6.6.118 source-check tree")
    def test_ipc_patch_applies_cleanly_to_exact_linux_6_6_118(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / "common"
            shutil.copytree(ACK_SRC, work, ignore=shutil.ignore_patterns(".git"))
            run_git(work, "init", "-q")
            run_git(work, "apply", "--check", str(PATCH_IPC))
            run_git(work, "apply", str(PATCH_IPC))
            run_git(work, "apply", "--reverse", "--check", str(PATCH_IPC))

    @unittest.skipUnless(SYNA_SRC.is_file(), "requires local syna_tcm2.c source-check file")
    def test_touch_patch_applies_cleanly_to_syna_tcm2(self):
        rel = "vendor/oplus/kernel/touchpanel/synaptics_hbp/syna_tcm2.c"
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / "modules"
            dest = work / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(SYNA_SRC, dest)
            run_git(work, "init", "-q")
            run_git(work, "apply", "--check", str(PATCH_TOUCH))
            run_git(work, "apply", str(PATCH_TOUCH))
            run_git(work, "apply", "--reverse", "--check", str(PATCH_TOUCH))


class Phase1BootAndSuperTests(unittest.TestCase):
    def test_boot_v4_roundtrip_synthetic(self):
        kernel = b"K" * 12345
        boot_img = build_boot_v4.build_boot_v4(kernel=kernel, os_version=0x1234, cmdline="hardware=dodge")
        parsed = build_boot_v4.parse_boot_v4(boot_img)
        self.assertEqual(parsed["kernel"], kernel)
        self.assertEqual(parsed["ramdisk"], b"")
        self.assertEqual(parsed["os_version"], 0x1234)
        self.assertEqual(parsed["cmdline"], "hardware=dodge")

        ramdisk = build_boot_v4.LZ4_LEGACY_MAGIC + b"R" * 4097
        init_img = build_boot_v4.build_boot_v4(ramdisk=ramdisk, os_version=0x1e0001a9, cmdline="")
        parsed_init = build_boot_v4.parse_boot_v4(init_img)
        self.assertEqual(parsed_init["kernel"], b"")
        self.assertEqual(parsed_init["ramdisk"], ramdisk)
        self.assertEqual(parsed_init["os_version"], 0x1e0001a9)

    def test_cpio_rewrite_replaces_init_fstab_and_strips_firmware(self):
        orig = b"".join([
            make_cpio_entry("init", stat.S_IFREG | 0o755, b"OLD_INIT"),
            make_cpio_entry("etc/fstab.required", stat.S_IFREG | 0o644, b"OLD_FSTAB"),
            make_cpio_entry("lib/firmware/dummy.bin", stat.S_IFREG | 0o644, b"FW"),
            make_cpio_entry("bin/init_early", stat.S_IFREG | 0o755, b"OHOS_INIT"),
            make_cpio_entry("TRAILER!!!", 0, b""),
        ])
        rewritten = build_boot_v4.rewrite_ohos_cpio(orig, b"NEW_DODGE_INIT")
        self.assertIn(b"NEW_DODGE_INIT", rewritten)
        self.assertNotIn(b"OLD_INIT", rewritten)
        self.assertIn(b"/dev/block/mapper/ohroot /usr ext4", rewritten)
        self.assertNotIn(b"lib/firmware/dummy.bin", rewritten)
        self.assertIn(b"OHOS_INIT", rewritten)

    @unittest.skipUnless((BACKUP_DIR / "boot_b.img").is_file(), "requires local OnePlus 13 backup")
    def test_boot_v4_parses_real_captured_images(self):
        boot = build_boot_v4.parse_boot_v4((BACKUP_DIR / "boot_b.img").read_bytes())
        init_boot = build_boot_v4.parse_boot_v4((BACKUP_DIR / "init_boot_b.img").read_bytes())
        self.assertEqual(len(boot["kernel"]), 36801024)
        self.assertEqual(len(boot["ramdisk"]), 0)
        self.assertEqual(len(init_boot["kernel"]), 0)
        self.assertEqual(init_boot["ramdisk"][:4], build_boot_v4.LZ4_LEGACY_MAGIC)

    @unittest.skipUnless(
        INSPECT_BIN.is_file() and (BACKUP_DIR / "super-parts/000.img.gz").is_file(),
        "requires built inspect-dodge and local OnePlus 13 super capture",
    )
    def test_inspect_dodge_matches_verified_super_layout(self):
        expected = json.loads((ROOT / "layout-verified.json").read_text())
        with gzip.open(BACKUP_DIR / "super-parts/000.img.gz", "rb") as src, tempfile.NamedTemporaryFile() as head:
            head.write(src.read(1024 * 1024))
            head.flush()
            out = subprocess.check_output(
                [str(INSPECT_BIN), "--inspect", head.name, "--slot", "1"], text=True
            )
        for name in ("vendor_b", "odm_b", "system_dlkm_b", "vendor_dlkm_b"):
            info = expected[name]
            self.assertIn(f"({name}) extents={info['extents']} ", out)
            self.assertIn(f"({info['bytes']} bytes)", out)

    def test_vendor_scripts_syntax_and_cfg_json(self):
        for rel in (
            "model.sh",
            "platform/vendor/dodge-mounts.sh",
            "platform/vendor/dodge-bridge.sh",
            "platform/vendor/dodge-android-root.sh",
            "camera/vendor/bin/dodge-camd.sh",
            "camera/vendor/bin/dodge-camera-host.sh",
        ):
            subprocess.run(["sh", "-n", str(ROOT / rel)], check=True)
        for rel in (
            "audio/build-audio.sh",
            "vibrator/build-vibrator.sh",
            "bt/build-bt.sh",
            "sensors/build-sensors.sh",
            "gnss/build-gnss.sh",
            "venc/build-venc.sh",
            "camera/build-camd.sh",
        ):
            subprocess.run(["bash", "-n", str(ROOT / rel)], check=True)
        cfg = json.loads((ROOT / "platform/vendor/dodge_bridge.cfg").read_text())
        self.assertEqual(cfg["jobs"][0]["name"], "pre-init")
        self.assertEqual(cfg["services"][0]["name"], "dodge_bridge")

    @unittest.skipUnless((BACKUP_DIR / "lpdump-1.txt").is_file(), "requires local OnePlus 13 lpdump-1.txt")
    def test_super_plan_matches_captured_layout(self):
        parts = super_plan.parse_lpdump_sizes((BACKUP_DIR / "lpdump-1.txt").read_text())
        plan = super_plan.build_plan(parts)
        self.assertEqual(len(plan["idle_cow_partitions"]), 5)
        self.assertGreater(plan["idle_cow_total_bytes"], 2700 * 1024 * 1024)
        self.assertGreater(plan["ohos_primary_headroom_bytes"], 4800 * 1024 * 1024)

    @unittest.skipUnless(
        (BACKUP_DIR / "calibration/calibration-receipt.json").is_file(),
        "requires local OnePlus 13 calibration backup",
    )
    def test_calibration_backup_offline_verification(self):
        records = backup_calibration.verify_offline(BACKUP_DIR / "calibration")
        self.assertEqual(
            [r["partition"] for r in records],
            ["persist", "modemst1", "modemst2", "fsg"],
        )

    @unittest.skipUnless(
        INSPECT_BIN.is_file() and (BACKUP_DIR / "vendor_boot_b.img").is_file() and shutil.which("lz4"),
        "requires built inspect-dodge, lz4, and local OnePlus 13 vendor_boot_b.img",
    )
    def test_inspect_dodge_resolves_real_vendor_boot_first_stage_modules(self):
        import struct

        d = (BACKUP_DIR / "vendor_boot_b.img").read_bytes()
        _, page, _, _, vram_size = struct.unpack_from("<5I", d, 8)
        hdr_size = struct.unpack_from("<I", d, 2096)[0]
        vram_off = ((hdr_size + page - 1) // page) * page
        cpio = subprocess.check_output(["lz4", "-d", "-c"], input=d[vram_off : vram_off + vram_size])

        wanted = {
            "lib/modules/modules.load",
            "lib/modules/modules.dep",
            "lib/modules/modules.softdep",
            "lib/modules/modules.blocklist",
        }
        extracted = {}
        pos = 0
        while pos + 110 <= len(cpio) and cpio[pos : pos + 6] == b"070701":
            fields = [int(cpio[pos + i : pos + i + 8], 16) for i in range(6, 110, 8)]
            ns, fs = fields[11], fields[6]
            ne = pos + 110 + ns
            name = cpio[pos + 110 : ne - 1].decode("utf-8", "replace")
            ds = (ne + 3) & ~3
            if name in wanted:
                extracted[name] = cpio[ds : ds + fs]
            pos = (ds + fs + 3) & ~3
            if name == "TRAILER!!!":
                break
        self.assertEqual(set(extracted), wanted)

        with tempfile.TemporaryDirectory() as td:
            mod_dir = Path(td)
            for rel, payload in extracted.items():
                (mod_dir / Path(rel).name).write_bytes(payload)
            out = subprocess.check_output(
                [str(INSPECT_BIN), "--inspect-modules", str(mod_dir)], text=True
            )

        loaded = [line.split("load: ", 1)[1] for line in out.splitlines() if line.startswith("load: ")]
        self.assertGreaterEqual(len(loaded), 150)
        for req in ("gcc-sun.ko", "pinctrl-sun.ko", "phy-qcom-ufs-qmp-v4-sun.ko", "ufs_qcom.ko", "dwc3-msm.ko"):
            self.assertIn(req, loaded)
        # Verify USB PHYs and pre-softdeps load before their consumers.
        self.assertLess(loaded.index("phy-msm-snps-eusb2.ko"), loaded.index("dwc3-msm.ko"))
        self.assertLess(loaded.index("phy-msm-ssusb-qmp.ko"), loaded.index("dwc3-msm.ko"))
        self.assertLess(loaded.index("phy-generic.ko"), loaded.index("dwc3-msm.ko"))
        self.assertLess(loaded.index("qcom-pdc.ko"), loaded.index("pinctrl-msm.ko"))
        self.assertLess(loaded.index("clk-qcom.ko"), loaded.index("ufs_qcom.ko"))
        # Verify blocklisted modules are never scheduled.
        self.assertNotIn("dummy_hcd.ko", loaded)
        self.assertNotIn("lkdtm.ko", loaded)


class Phase1ImageAdaptationTests(unittest.TestCase):
    def test_devmode_hdc_para_preserves_exact_byte_length(self):
        orig = (
            b"# Copyright (c) 2024 Huawei Device Co., Ltd.\n"
            b"# Licensed under the Apache License, Version 2.0 (the \"License\");\n"
            b"# extra comment padding to represent real hdc.para file length in OHOS 7.0\n"
            b"# more header comment text so the devmode header fits comfortably inside original bytes\n"
            b"persist.hdc.mode=usb\n"
            b"persist.hdc.port=0\n"
        )
        patched = adapt_images.build_devmode_hdc_para(orig)
        self.assertEqual(len(patched), len(orig))
        self.assertIn(b"const.security.developermode.state=true\n", patched)
        self.assertIn(b"persist.hdc.mode=usb\n", patched)
        self.assertIn(b"persist.hdc.port=0\n", patched)

    def test_dodge_vendor_configs_and_hdi_host_filter(self):
        cfg = json.loads(adapt_images.build_dodge_init_cfg())
        self.assertIn("/vendor/etc/init.dodge.usb.cfg", cfg["import"])
        self.assertNotIn("/vendor/etc/init/dodge_bridge.cfg", cfg["import"])
        self.assertIn("/dev/block/mapper/ohdata /data ext4", adapt_images.build_dodge_fstab())

        prod = adapt_images.build_dodge_product_para()
        self.assertIn("const.build.product=dodge\n", prod)
        self.assertIn("const.distributed_file_property.enabled=false\n", prod)

        usb = adapt_images.build_dodge_usb_cfg(
            '{"jobs":[{"name":"boot","cmds":["write /config/usb_gadget/g1/UDC a600000.dwc3","write /serial A8HEV4DG4D5DH002083"]}]}'
        )
        self.assertIn("a600000.dwc3", usb)
        self.assertIn("${ohos.boot.sn}", usb)
        self.assertNotIn("A8HEV4DG4D5DH002083", usb)

        sample_hdf = json.dumps({
            "services": [
                {"name": n, "gid": [n]}
                for n in (
                    "composer_host", "allocator_host", "input_user_host",
                    "pin_auth_host", "user_auth_host", "power_host",
                    "audio_host", "a2dp_host", "wifi_host", "wpa_host",
                    "hostapd_host", "vibrator_host", "blue_host",
                    "sensor_host", "location_host", "riladapter_host",
                    "fingerprint_auth_host", "camera_host",
                    "unused_dummy_host",
                )
            ]
        })
        filtered = json.loads(adapt_images.filter_hdf_devhost(sample_hdf))
        self.assertEqual({s["name"] for s in filtered["services"]}, adapt_images.REQUIRED_HDI_HOSTS)
        vib = next(s for s in filtered["services"] if s["name"] == "vibrator_host")
        self.assertIn("input", vib["gid"])
        cam = next(s for s in filtered["services"] if s["name"] == "camera_host")
        self.assertEqual(cam["path"][1], "/vendor/bin/dodge-camera-host.sh")
        for g in ("uhdf_driver", "vendor_mpp_driver", "vcodec"):
            self.assertIn(g, cam["gid"])

    def test_rebuild_display_libs_ninja_target_parser(self):
        ninja = "build lib.unstripped/vendor/libdisplay_composer_vendor.z.so: solink foo.o\n"
        self.assertEqual(
            rebuild_display_libs.extract_link_target(ninja, "libdisplay_composer_vendor.z.so"),
            "lib.unstripped/vendor/libdisplay_composer_vendor.z.so",
        )

    def test_flash_dodge_never_deletes_protected_partitions(self):
        for p in flash_dodge.DELETE_LOGICAL_PARTS:
            self.assertNotIn(p, flash_dodge.PROTECTED_PARTS)
        self.assertIn("odm_b", flash_dodge.PROTECTED_PARTS)
        self.assertIn("vendor_b", flash_dodge.PROTECTED_PARTS)
        self.assertIn("vendor_dlkm_b", flash_dodge.PROTECTED_PARTS)
        self.assertIn("system_dlkm_b", flash_dodge.PROTECTED_PARTS)
        self.assertIn("persist", flash_dodge.PROTECTED_PARTS)
        self.assertIn("recovery_b", flash_dodge.PROTECTED_PARTS)

    def test_dodge_display_patches_and_touch_bridge(self):
        p9 = (ROOT / "platform/0009-dodge-dsi-primary-connector.patch").read_text()
        self.assertIn("DRM_MODE_CONNECTOR_DSI", p9)
        self.assertIn("CLOCK_MONOTONIC", p9)

        p10 = (ROOT / "platform/0010-dodge-gbm-mmap-dumb-fallback.patch").read_text()
        self.assertIn("drmPrimeFDToHandle", p10)
        self.assertIn("DRM_IOCTL_MODE_MAP_DUMB", p10)
        self.assertIn("DRM_IOCTL_GEM_CLOSE", p10)

        p11 = (ROOT / "platform/0011-dodge-sde-spr-init.patch").read_text()
        self.assertIn("SDE_SPR_INIT_CFG_V2", p11)
        self.assertIn("sizeof(DrmMsmSprInitCfgV2) == 304", p11)
        self.assertIn("MarkSprDirty", p11)

        for wifi_cfg in (
            "/system/etc/init/wifi_standard.cfg",
            "/system/etc/init/wifi_hal_service.cfg",
            "/system/profile/wifi_manager_service.json",
        ):
            self.assertNotIn(wifi_cfg, adapt_images.FAJITA_MODEM_CFGS)
        for wifi_host in ("wifi_host", "wpa_host", "hostapd_host"):
            self.assertIn(wifi_host, adapt_images.REQUIRED_HDI_HOSTS)

        bridge = (ROOT / "platform/vendor/dodge-bridge.sh").read_text()
        self.assertIn("StorageDaemon", bridge)
        self.assertIn("acm switch -i 100", bridge)
        self.assertIn("power-shell display -s 180", bridge)
        self.assertIn("qca_cld3_peach_v2.ko", bridge)
        self.assertIn("/vendor/lib/modules/rfkill.ko", bridge)
        mounts = (ROOT / "platform/vendor/dodge-mounts.sh").read_text()
        self.assertIn("WCNSS_qcom_cfg.ini", mounts)

        touchd = (ROOT / "platform/dodge-touchd.c").read_text()
        self.assertIn("dodge-touchscreen", touchd)
        self.assertIn("notify_panel_blank", touchd)
        clock_src = (ROOT / "platform/dodge-clock.c").read_text()
        self.assertIn("/sys/class/rtc/rtc0/since_epoch", clock_src)
        self.assertIn("/data/vendor/time/ats_2", clock_src)
        self.assertIn("TFD_TIMER_CANCEL_ON_SET", clock_src)
        subprocess.run(["bash", "-n", str(ROOT / "platform/build-first-stage.sh")], check=True)
        subprocess.run(["bash", "-n", str(ROOT / "platform/build-turnip-a8xx.sh")], check=True)
        cfg = json.loads((ROOT / "platform/vendor/dodge_bridge.cfg").read_text())
        self.assertIn("dodge_touchd", {s["name"] for s in cfg["services"]})
        self.assertIn("dodge_clock", {s["name"] for s in cfg["services"]})
        self.assertIn("syncexec /vendor/bin/dodge-clock restore", cfg["jobs"][0]["cmds"])
        self.assertIn("syncexec /system/bin/sh /vendor/bin/dodge-mounts.sh", cfg["jobs"][0]["cmds"])
        init_cfg = json.loads(adapt_images.build_dodge_init_cfg())
        pre_cmds = next(j["cmds"] for j in init_cfg["jobs"] if j["name"] == "pre-init")
        self.assertIn("export MESA_LOADER_DRIVER_OVERRIDE zink", pre_cmds)
        self.assertIn("wait /dev/access_token_id 5", pre_cmds)
        self.assertIn("load_access_token_id ", pre_cmds)

        sample_gcfg = json.dumps(
            {
                "jobs": [
                    {
                        "name": "init",
                        "cmds": [
                            "export LIBGL_ALWAYS_SOFTWARE 1",
                            "export GALLIUM_DRIVER softpipe",
                            "mkdir /data/system 0771 system system",
                        ],
                    }
                ],
                "services": [{"name": "render_service"}],
            }
        )
        cleaned = json.loads(adapt_images.strip_softpipe_graphic_cfg(sample_gcfg))
        self.assertEqual(cleaned["jobs"][0]["cmds"], ["mkdir /data/system 0771 system system"])
        self.assertEqual(cleaned["services"][0]["name"], "render_service")

    def test_audio_reach_bridge_and_android_chroot(self):
        self.assertIn("audio_host", adapt_images.REQUIRED_HDI_HOSTS)
        self.assertIn("android/system", adapt_images.ANDROID_MOUNT_DIRS)

        init_src = (ROOT / "platform/dodge-init.c").read_text()
        self.assertIn('"android_system"', init_src)

        mounts = (ROOT / "platform/vendor/dodge-mounts.sh").read_text()
        self.assertIn("mount_dm system       android_system      erofs ro", mounts)
        self.assertIn("mount -o bind \"$F\" /lib/firmware", mounts)
        self.assertIn("/vendor/bin/dodge-android-root.sh up", mounts)
        self.assertIn("SANDBOX_CFG=/system/etc/sandbox/appdata-sandbox.json", mounts)
        self.assertIn("mount -o bind /dev/appdata-sandbox.json \"$SANDBOX_CFG\"", mounts)

        aroot = (ROOT / "platform/vendor/dodge-android-root.sh").read_text()
        self.assertIn("/apex/com.android.runtime/bin/linker64", aroot)
        self.assertIn("dodge-audiod", aroot)
        self.assertIn('cp "/vendor/bin/$bin" "$R/data/local/tmp/$bin"', aroot)

        cfg = json.loads((ROOT / "platform/vendor/dodge_bridge.cfg").read_text())
        svcs = {s["name"]: s for s in cfg["services"]}
        for name in ("dodge_pd_mapper", "dodge_adsprpcd", "dodge_audioadsprpcd", "dodge_audiod"):
            self.assertIn(name, svcs)
        self.assertIn("LD_PRELOAD=/vendor/lib64/libagm.so", svcs["dodge_audiod"]["path"])

        bridge = (ROOT / "platform/vendor/dodge-bridge.sh").read_text()
        for tok in (
            "bring_up_audio()",
            "frpc-adsprpc.ko",
            "oplus_audio_aw882xx.ko",
            "swr_dmic_dlkm.ko",
            "machine_dlkm.ko",
            "/sys/class/remoteproc/remoteproc0/state",
            "/dev/dodge_audio.sock",
            "refresh_battery_host()",
            "/sys/class/power_supply/battery/capacity",
            "service_control stop power_host",
            "service_control start power_host",
        ):
            self.assertIn(tok, bridge)

        proto = (ROOT / "audio/dodge_audio_proto.h").read_text()
        self.assertIn('"/dev/dodge_audio.sock"', proto)
        self.assertIn("DODGE_AUDIO_RATE        48000u", proto)

        audiod = (ROOT / "audio/dodge-audiod.c").read_text()
        for tok in (
            '"MI2S-LPAIF-RX-SECONDARY"',
            '"CODEC_DMA-LPAIF_RXTX-TX-3"',
            "0xA100000Eu",
            "0xAC000002u",
            "0xC0000019u",
            "configure_mfc(",
            "aw_dev_0_switch",
            "aw_dev_1_switch",
        ):
            self.assertIn(tok, audiod)

        render = (ROOT / "audio/dodge_audio_render.c").read_text()
        capture = (ROOT / "audio/dodge_audio_capture.c").read_text()
        for sym in ("AudioBindService", "AudioCloseService", "AudioGetAllCardInfo"):
            self.assertIn(sym, render)
            self.assertIn(sym, capture)
        self.assertIn("AudioInterfaceLibModeRender", render)
        self.assertIn("AudioInterfaceLibModeCapture", capture)

    def test_audio_volume_config_curves_and_install(self):
        import xml.etree.ElementTree as ET

        xml_path = ROOT / "platform/vendor/audio_volume_config.xml"
        root = ET.fromstring(xml_path.read_text())
        self.assertEqual(root.tag, "audio_volume_config")

        by_type = {el.attrib["type"]: el for el in root.findall("volume_type")}
        required_types = {
            "VOICE_CALL",
            "MUSIC",
            "RING",
            "VOICE_ASSISTANT",
            "ALARM",
            "ACCESSIBILITY",
            "ULTRASONIC",
            "APP",
        }
        self.assertTrue(required_types.issubset(by_type))

        for vtype, el in by_type.items():
            curves = {c.attrib["deviceClass"]: c for c in el.findall("volumecurve")}
            self.assertTrue({"earpiece", "speaker", "headset"}.issubset(curves), vtype)
            for dev_cls, curve in curves.items():
                pts = [(int(p.attrib["idx"]), int(p.attrib["decibel"])) for p in curve.findall("point")]
                self.assertGreaterEqual(len(pts), 4, f"{vtype}/{dev_cls}")
                self.assertEqual(pts[0][0], 0, f"{vtype}/{dev_cls}")
                self.assertEqual(pts[-1][0], 100, f"{vtype}/{dev_cls}")
                for (i0, d0), (i1, d1) in zip(pts, pts[1:]):
                    self.assertLess(i0, i1, f"{vtype}/{dev_cls}")
                    self.assertLessEqual(d0, d1, f"{vtype}/{dev_cls}")
                    self.assertLessEqual(d1, 0, f"{vtype}/{dev_cls}")

        def speaker_pts(vtype: str) -> dict[int, int]:
            el = by_type[vtype]
            spk = next(c for c in el.findall("volumecurve") if c.attrib["deviceClass"] == "speaker")
            return {int(p.attrib["idx"]): int(p.attrib["decibel"]) for p in spk.findall("point")}

        music_spk = speaker_pts("MUSIC")
        ring_spk = speaker_pts("RING")
        alarm_spk = speaker_pts("ALARM")
        self.assertLessEqual(music_spk[6], -5000)
        self.assertEqual(music_spk[100], 0)
        self.assertLessEqual(ring_spk[6], -5000)
        self.assertLess(ring_spk[100], 0)
        self.assertLessEqual(alarm_spk[0], -6000)
        self.assertLess(alarm_spk[100], 0)

        adapt_src = (ROOT / "platform/adapt_images.py").read_text()
        self.assertIn('"/etc/audio/audio_volume_config.xml"', adapt_src)

    def test_vibrator_bluetooth_and_sensors_hal_integration(self):
        for host in ("vibrator_host", "blue_host", "sensor_host"):
            self.assertIn(host, adapt_images.REQUIRED_HDI_HOSTS)

        aroot = (ROOT / "platform/vendor/dodge-android-root.sh").read_text()
        self.assertIn("mount -t ext4 -o ro,noload /dev/block/by-name/persist", aroot)
        self.assertIn("dodge-btd", aroot)
        self.assertIn("data/vendor/bluetooth/fw", aroot)

        cfg = json.loads((ROOT / "platform/vendor/dodge_bridge.cfg").read_text())
        svcs = {s["name"]: s for s in cfg["services"]}
        self.assertIn("dodge_sscrpcd", svcs)
        self.assertIn("dodge_btd", svcs)
        self.assertIn("LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/odm/lib64", svcs["dodge_sscrpcd"]["path"])

        bridge = (ROOT / "platform/vendor/dodge-bridge.sh").read_text()
        self.assertIn("start_svc dodge_sscrpcd sscrpcd", bridge)
        self.assertIn("start_svc dodge_btd dodge-btd", bridge)
        self.assertLess(bridge.index("dodge_sscrpcd"), bridge.index("remoteproc0/state"))

        vib = (ROOT / "vibrator/dodge_vibrator.c").read_text()
        for tok in ("NewVibratorInterfaceInstance", "FreeVibratorInterfaceInstance", "qcom-hv-haptics", "FF_CONSTANT", "FF_GAIN"):
            self.assertIn(tok, vib)

        btd = (ROOT / "bt/dodge-btd.c").read_text()
        for tok in ("BT_CMD_KERNEL_PANIC", "0xBFC1u", "AServiceManager_waitForService@@LIBBINDER_NDK31", "/dev/dodge_bt.sock"):
            self.assertIn(tok, btd)
        btv = (ROOT / "bt/dodge_bt_vendor.c").read_text()
        self.assertIn("BLUETOOTH_VENDOR_LIB_INTERFACE", btv)
        self.assertIn("INIT_REPORT_DELAY_MS 500", btv)

        sns = (ROOT / "sensors/dodge_sensor.c").read_text()
        for tok in ("NewSensorInterfaceInstance", "FreeSensorInterfaceInstance", "SensorDevRegisterDump", "AF_QIPCRTR", "SNS_SERVICE"):
            self.assertIn(tok, sns)

        adapt_src = (ROOT / "platform/adapt_images.py").read_text()
        for tok in ('"/lib64/libhdi_vibrator.z.so"', '"/lib64/libbt_vendor.z.so"', '"/lib64/libhdi_sensor.z.so"', '"/bin/dodge-btd"'):
            self.assertIn(tok, adapt_src)

    def test_audio_routes_modem_gnss_ril_nfc_fp_venc_camera_and_power(self):
        import xml.etree.ElementTree as ET

        # 1. Multi-route audio policy + protocol
        pol = ET.fromstring((ROOT / "platform/vendor/audio_policy_config.xml").read_text())
        self.assertEqual(pol.tag, "audioPolicyConfiguration")
        self.assertIn("a2dp_host", adapt_images.REQUIRED_HDI_HOSTS)
        aud_proto = (ROOT / "audio/dodge_audio_proto.h").read_text()
        for tok in (
            "DODGE_PLAY_EARPIECE",
            "DODGE_PLAY_HEADSET",
            "DODGE_PLAY_USB",
            "DODGE_PLAY_BT_SCO",
            "DODGE_CAP_HEADSET_MIC",
            "DODGE_CAP_USB_MIC",
            "DODGE_CAP_BT_SCO_MIC",
        ):
            self.assertIn(tok, aud_proto)

        # 2. RAM-backed modem, GNSS, RIL, NFC, fingerprint, Iris35 H.264 encoder
        for host in ("location_host", "riladapter_host", "fingerprint_auth_host", "camera_host"):
            self.assertIn(host, adapt_images.REQUIRED_HDI_HOSTS)
        prod = adapt_images.build_dodge_product_para()
        self.assertIn("const.sys.radio.vendorlib.path=/vendor/lib64/libril_vendor.z.so\n", prod)
        self.assertIn("const.telephony.ril.attty.path=/dev/at_mdm0\n", prod)

        aroot = (ROOT / "platform/vendor/dodge-android-root.sh").read_text()
        for tok in ("/dev/rmt_ram", "modemst1", "oplusstanvbk_b", "rfs hlos_rfs camera fingerprint"):
            self.assertIn(tok, aroot)

        cfg = json.loads((ROOT / "platform/vendor/dodge_bridge.cfg").read_text())
        svcs = {s["name"]: s for s in cfg["services"]}
        for name in ("dodge_rmt_storage", "dodge_tftp_server", "dodge_camd"):
            self.assertIn(name, svcs)

        bridge = (ROOT / "platform/vendor/dodge-bridge.sh").read_text()
        for tok in (
            "bring_up_modem()",
            "remoteproc1/state",
            "chown root:riladapter_host /dev/at_mdm0",
            "bring_up_peripherals()",
            "nxp-nci.ko",
            "msm_video.ko",
            "camera.ko",
            "camera_extension.ko",
            "msm-eva.ko",
            "chown camera_host:vcodec /dev/video33",
            "mount -o bind /vendor/sys_prod /sys_prod",
            "/data/dodge-allow-suspend",
        ):
            self.assertIn(tok, bridge)

        gnss = (ROOT / "gnss/dodge_gnss_adapter.c").read_text()
        self.assertIn("GnssVendorInterface", gnss)
        venc = (ROOT / "venc/dodge_venc.c").read_text()
        self.assertIn("/dev/video33", venc)
        avc = (ROOT / "venc/avcenc_ohos.c").read_text()
        for sym in ("InitEncoder", "EncodeProcess", "ReleaseEncoder"):
            self.assertIn(sym, avc)

        # 3. Camera daemon, SnapAlloc shim, VDI, profiles, and adapt_images wiring
        camd = (ROOT / "camera/android/dodge_camd.c").read_text()
        for tok in (
            "/odm/lib64/hw/camera.oemlayer.so",
            "on_request_stream_buffers",
            "on_return_stream_buffers",
            "vendor.qti.hardware.display.allocator-service",
        ):
            self.assertIn(tok, camd)
        gr = (ROOT / "camera/android/gralloc_shim.cpp").read_text()
        self.assertIn("GrallocSnapHelper", gr)
        vdi = (ROOT / "camera/vdi/dodge_camera_vdi.cpp").read_text()
        self.assertIn("HDF_VDI_INIT(g_dodgeCameraVdi)", vdi)
        profs = json.loads((ROOT / "camera/vendor/sys_prod/etc/camera/CameraProfiles.json").read_text())
        self.assertEqual(profs["version"], "v2")
        self.assertEqual(len(profs["cameraCapability"]), 2)

        adapt_src = (ROOT / "platform/adapt_images.py").read_text()
        for tok in (
            '"/etc/audio/audio_policy_config.xml"',
            '"/lib64/vendorGnssAdapter.so"',
            '"/lib64/passthrough/indirect/libavcenc_ohos.z.so"',
            '"/lib64/libcamera_host_vdi_impl_1.0.z.so"',
            '"/etc/hdfconfig/camera_host_config.hcb"',
            '"/bin/dodge-camd"',
            '"/bin/dodge-camd.sh"',
            '"/bin/dodge-camera-host.sh"',
            '"/sys_prod/etc/camera/CameraProfiles.json"',
        ):
            self.assertIn(tok, adapt_src)

    @unittest.skipUnless(INSPECT_BIN.is_file(), "requires built inspect-dodge")
    def test_inspect_dodge_forwards_cmdline_module_params(self):
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            mdir = td_p / "mods"
            mdir.mkdir()
            (mdir / "modules.load").write_text("msm_drm.ko\noplus_bsp_tp_custom.ko\npci-msm-drv.ko\n")
            (mdir / "modules.dep").write_text(
                "/lib/modules/msm_drm.ko:\n"
                "/lib/modules/oplus_bsp_tp_custom.ko:\n"
                "/lib/modules/pci-msm-drv.ko:\n"
            )
            cmd = td_p / "cmdline"
            cmd.write_text(
                "hardware=dodge pci-msm-drv.pcie_sm_regs=0x1D07000,0x1 "
                "msm_drm.dsi_display0=qcom,mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd: "
                "oplus_bsp_tp_custom.dsi_display0=mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd:synaptics-s3910\n"
            )
            out = subprocess.check_output(
                [str(INSPECT_BIN), "--inspect-modules", str(mdir), "--cmdline", str(cmd)],
                text=True,
            )
        self.assertIn("load: msm_drm.ko params=dsi_display0=qcom,mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd:", out)
        self.assertIn("load: oplus_bsp_tp_custom.ko params=dsi_display0=mdss_dsi_panel_AA569_P_3_A0019_dsc_cmd:synaptics-s3910", out)
        self.assertIn("load: pci-msm-drv.ko params=pcie_sm_regs=0x1D07000,0x1", out)


if __name__ == "__main__":
    unittest.main()
