#!/usr/bin/env python3
"""Offline unit tests for OnePlus 15 (infiniti / CPH2747 / SM8850, slot A) port."""
import json
import struct
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "platform"))

import adapt_images
import build_boot_v4
import flash_infiniti
import super_plan


class TestInfinitiPhase1(unittest.TestCase):
    def test_device_and_sources_json_hygiene(self):
        dev = json.loads((ROOT / "device.json").read_text())
        src = json.loads((ROOT / "sources.json").read_text())
        self.assertEqual(dev["codename"], "infiniti")
        self.assertEqual(dev["product"], "CPH2747")
        self.assertEqual(dev["soc"], "SM8850")
        self.assertEqual(dev["active_slot"], "_a")
        self.assertTrue(dev["slot_a_bootable"])
        self.assertFalse(dev["slot_b_bootable"])
        self.assertEqual(dev["gpu"]["kgsl_chip_id"], "0x44050a31")
        self.assertEqual(src["gki"]["build_id"], "15898589")
        self.assertTrue(src["gki"]["exact_byte_match"])

    def test_boot_v4_roundtrip_and_avb_footer(self):
        kernel = b"K" * 8192
        img = build_boot_v4.build_boot_v4(kernel=kernel, os_version=0x200001A9, cmdline="hardware=infiniti")
        parsed = build_boot_v4.parse_boot_v4(img)
        self.assertEqual(parsed["header_version"], 4)
        self.assertEqual(parsed["kernel"], kernel)
        self.assertEqual(parsed["ramdisk"], b"")
        self.assertEqual(parsed["cmdline"], "hardware=infiniti")

        ramdisk = build_boot_v4.LZ4_LEGACY_MAGIC + b"R" * 4096
        init_img = build_boot_v4.build_boot_v4(ramdisk=ramdisk, os_version=0x200001A9)
        parsed_init = build_boot_v4.parse_boot_v4(init_img)
        self.assertEqual(parsed_init["kernel"], b"")
        self.assertEqual(parsed_init["ramdisk"], ramdisk)

        # Synthetic stock image with AVB0 block + AVBf footer
        stock = bytearray(65536)
        stock[: len(init_img)] = init_img
        vbmeta_off = 32768
        vbmeta_blob = b"AVB0" + b"\x01" * 252
        stock[vbmeta_off : vbmeta_off + len(vbmeta_blob)] = vbmeta_blob
        struct.pack_into(">4sIIQQQ", stock, len(stock) - 64, b"AVBf", 1, 0, len(init_img), vbmeta_off, len(vbmeta_blob))
        patched = build_boot_v4.attach_avb_footer_from_stock(init_img, bytes(stock))
        self.assertEqual(len(patched), len(stock))
        self.assertEqual(patched[-64:-60], b"AVBf")
        magic, _maj, _min, orig_sz, off, sz = struct.unpack_from(">4sIIQQQ", patched, len(patched) - 64)
        self.assertEqual(magic, b"AVBf")
        self.assertEqual(orig_sz, build_boot_v4.page_align(len(init_img)))
        self.assertEqual(patched[off : off + sz], vbmeta_blob)

    def test_super_plan_preserves_android_slot_a(self):
        sample_lpdump = """
  Name: system_a
  Group: qti_dynamic_partitions_a
  Extents:
    0 .. 1569351 linear super 18391040
  Name: vendor_a
  Group: qti_dynamic_partitions_a
  Extents:
    0 .. 887303 linear super 21852160
  Name: odm_a
  Group: qti_dynamic_partitions_a
  Extents:
    0 .. 5506463 linear super 12869632
  Name: system_dlkm_a
  Group: qti_dynamic_partitions_a
  Extents:
    0 .. 28879 linear super 19961856
  Name: vendor_dlkm_a
  Group: qti_dynamic_partitions_a
  Extents:
    0 .. 286623 linear super 22740992
"""
        parts = super_plan.parse_lpdump_sizes(sample_lpdump)
        plan = super_plan.build_plan(parts)
        self.assertGreater(plan["dualboot_headroom_bytes"], 1024 * 1024 * 1024)
        self.assertIn("ohroot_a", plan["ohos_target_partitions"])
        self.assertIn("ohvendor_a", plan["ohos_target_partitions"])
        self.assertIn("ohdata_a", plan["ohos_target_partitions"])

    def test_flasher_slot_a_guards(self):
        for p in ("system_a", "vendor_a", "odm_a", "vendor_boot_a", "persist", "modemst1", "modemst2", "userdata"):
            self.assertIn(p, flash_infiniti.PROTECTED_PARTS)
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            paths = {}
            for _, fname in flash_infiniti.SUPER_IMAGES:
                f = d / fname
                f.write_bytes(b"\0" * 4096)
                paths[fname] = f
            for fname in ("boot-oh7-infiniti.img", "init_boot-oh7-infiniti.img", "boot_a.img", "init_boot_a.img"):
                f = d / fname
                f.write_bytes(b"\0" * 4096)
                paths[fname] = f
                paths[f"stock:{fname}"] = f

            plan = flash_infiniti.build_super_plan("SERIAL", paths)
            flat = [" ".join(cmd) for cmd, _ in plan]
            # Never deletes any stock Android partition
            for line in flat:
                if "delete-logical-partition" in line:
                    self.assertTrue(any(oh in line for oh in ("ohroot_a", "ohvendor_a", "ohdata_a")))
            boot_cmds = flash_infiniti.build_boot_plan("SERIAL", paths, ram_boot=True)
            self.assertIn(["fastboot", "-s", "SERIAL", "set_active", "a"], boot_cmds)
            self.assertNotIn(["fastboot", "-s", "SERIAL", "set_active", "b"], boot_cmds)

    def test_adapt_images_configs_and_zink(self):
        cfg = json.loads(adapt_images.build_infiniti_init_cfg())
        self.assertIn("/vendor/etc/init.infiniti.usb.cfg", cfg["import"])
        para = adapt_images.build_infiniti_product_para()
        self.assertIn("const.build.product=infiniti", para)
        self.assertIn("const.product.model=CPH2747", para)
        self.assertIn("const.distributed_file_property.enabled=false", para)

        stripped = json.loads(
            adapt_images.strip_softpipe_graphic_cfg(
                json.dumps(
                    {
                        "jobs": [
                            {
                                "name": "boot",
                                "cmds": [
                                    "export LIBGL_ALWAYS_SOFTWARE 1",
                                    "export GALLIUM_DRIVER softpipe",
                                    "start render_service",
                                ],
                            }
                        ]
                    }
                )
            )
        )
        self.assertEqual(stripped["jobs"][0]["cmds"], ["start render_service"])
        self.assertIn("libEGL_mesa.so", adapt_images.MESA_ZINK_SYSTEM_LIBS)
        self.assertIn("libgallium_dri.so", adapt_images.MESA_ZINK_SYSTEM_LIBS)

    def test_bridge_cfg_hbp5_audio_and_camera_configs(self):
        bridge_cfg = json.loads((ROOT / "platform/vendor/infiniti_bridge.cfg").read_text())
        svc_names = {s["name"] for s in bridge_cfg["services"]}
        for req in (
            "infiniti_bridge",
            "infiniti_touchd",
            "infiniti_hbp5",
            "infiniti_clock",
            "infiniti_adsprpcd",
            "infiniti_audioadsprpcd",
            "infiniti_sscrpcd",
            "infiniti_cdsprpcd",
            "infiniti_audiod",
            "infiniti_btd",
            "infiniti_rmt_storage",
            "infiniti_tftp_server",
            "infiniti_camd",
        ):
            self.assertIn(req, svc_names)

        self.assertTrue((ROOT / "platform/infiniti_hbp_shim.c").is_file())
        self.assertTrue((ROOT / "platform/vendor/infiniti-hbp5.sh").is_file())
        self.assertTrue((ROOT / "camera/vendor/bin/infiniti-camd.sh").is_file())
        self.assertTrue((ROOT / "camera/vendor/bin/infiniti-camera-host.sh").is_file())

        cam_profiles = json.loads((ROOT / "camera/vendor/sys_prod/etc/camera/CameraProfiles.json").read_text())
        self.assertIsInstance(cam_profiles, dict)

        for xml_name in ("audio_policy_config.xml", "audio_volume_config.xml"):
            ET.fromstring((ROOT / "platform/vendor" / xml_name).read_text())

    def test_kernel_patch_and_manifest_exist(self):
        patch = (ROOT / "kernel/0001-ohos-ipc-and-logging-6.12.patch").read_text()
        self.assertIn("ANDROID_KABI_USE(7, u64 token);", patch)
        self.assertIn("ANDROID_KABI_USE(8, u64 ftoken);", patch)
        self.assertIn("BINDER_GET_SENDER_INFO", patch)
        manifest = (ROOT / "kernel/manifest_15898589.xml").read_text()
        self.assertIn("925a103d123c30a84577f29e1573376aacbde94b", manifest)


if __name__ == "__main__":
    unittest.main()
