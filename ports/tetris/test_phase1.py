#!/usr/bin/env python3
"""Offline unit tests for CMF Phone 1 (tetris / A015 / MT6878, slot A) port."""
import json
import struct
import sys
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "platform"))

import adapt_images
import build_boot_v4
import super_tail_install


class TestTetrisPhase1(unittest.TestCase):
    def test_device_and_sources_json_hygiene(self):
        dev = json.loads((ROOT / "device.json").read_text())
        src = json.loads((ROOT / "sources.json").read_text())
        self.assertEqual(dev["codename"], "tetris")
        self.assertEqual(dev["model_number"], "A015")
        self.assertEqual(dev["soc"], "MT6878")
        self.assertEqual(dev["active_slot"], "_a")
        self.assertTrue(dev["slot_a_bootable"])
        self.assertFalse(dev["slot_b_bootable"])
        self.assertEqual(dev["super_bytes"], 9663676416)
        self.assertEqual(dev["usb"]["udc"], "11201000.usb0")
        self.assertEqual(dev["display"]["backlight"], "/sys/class/leds/lcd-backlight")
        self.assertEqual(src["gki"]["build_id"], "15242664")

    def test_boot_v4_roundtrip_and_avb_footer(self):
        kernel = build_boot_v4.LZ4_LEGACY_MAGIC + b"K" * 8192
        img = build_boot_v4.build_boot_v4(kernel=kernel, os_version=0, cmdline="hardware=tetris")
        parsed = build_boot_v4.parse_boot_v4(img)
        self.assertEqual(parsed["header_version"], 4)
        self.assertEqual(parsed["kernel"], kernel)
        self.assertEqual(parsed["ramdisk"], b"")
        self.assertEqual(parsed["cmdline"], "hardware=tetris")

        ramdisk = build_boot_v4.LZ4_LEGACY_MAGIC + b"R" * 4096
        init_img = build_boot_v4.build_boot_v4(ramdisk=ramdisk, os_version=0)
        parsed_init = build_boot_v4.parse_boot_v4(init_img)
        self.assertEqual(parsed_init["kernel"], b"")
        self.assertEqual(parsed_init["ramdisk"], ramdisk)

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

    def test_super_tail_constants(self):
        self.assertEqual(super_tail_install.TETRIS_SUPER_BYTES, 9663676416)
        self.assertGreaterEqual(super_tail_install.TETRIS_MIN_TAIL_SECTOR, 11706048)

    def test_adapt_images_configs(self):
        cfg = json.loads(adapt_images.build_tetris_init_cfg(use_zink=False))
        self.assertIn("/vendor/etc/init.tetris.usb.cfg", cfg["import"])
        self.assertNotIn("export MESA_LOADER_DRIVER_OVERRIDE zink", cfg["jobs"][0]["cmds"])
        cfg_z = json.loads(adapt_images.build_tetris_init_cfg(use_zink=True))
        self.assertIn("export MESA_LOADER_DRIVER_OVERRIDE zink", cfg_z["jobs"][0]["cmds"])

        para = adapt_images.build_tetris_product_para()
        self.assertIn("const.build.product=tetris", para)
        self.assertIn("const.product.model=A015", para)
        self.assertIn("const.distributed_file_property.enabled=false", para)

        usb = json.loads(
            adapt_images.build_tetris_usb_cfg(
                json.dumps(
                    {
                        "jobs": [
                            {
                                "name": "boot",
                                "cmds": [
                                    "write /config/usb_gadget/g1/strings/0x409/serialnumber A8HEV4DG4D5DH002083",
                                    "write /config/usb_gadget/g1/strings/0x409/manufacturer QCOM",
                                    "setparam sys.usb.controller a600000.dwc3",
                                ],
                            }
                        ]
                    }
                )
            )
        )
        cmds = usb["jobs"][0]["cmds"]
        self.assertIn("setparam sys.usb.controller 11201000.usb0", cmds)
        self.assertIn("write /config/usb_gadget/g1/strings/0x409/manufacturer Nothing", cmds)
        self.assertIn("write /config/usb_gadget/g1/strings/0x409/serialnumber TETRIS0000000001", cmds)

    def test_bridge_cfg_and_xml_valid(self):
        bridge_cfg = json.loads((ROOT / "platform/vendor/tetris_bridge.cfg").read_text())
        svc_names = {s["name"] for s in bridge_cfg["services"]}
        self.assertIn("tetris_bridge", svc_names)
        self.assertIn("tetris_clock", svc_names)
        for xml_name in ("audio_policy_config.xml", "audio_volume_config.xml"):
            ET.fromstring((ROOT / "platform/vendor" / xml_name).read_text())

    def test_kernel_patch_and_manifest_exist(self):
        patch = (ROOT / "kernel/0001-ohos-ipc-and-logging-6.1.patch").read_text()
        self.assertIn("ANDROID_KABI_USE(7, u64 token);", patch)
        self.assertIn("ANDROID_KABI_USE(8, u64 ftoken);", patch)
        self.assertIn("BINDER_GET_SENDER_INFO", patch)
        manifest = (ROOT / "kernel/manifest_15242664.xml").read_text()
        self.assertIn("65896c4edca1614fb2844dc27399c9347d28f86d", manifest)

    def test_erofs_preload_and_mali_vdiv_shim(self):
        self.assertEqual(build_boot_v4.DEFAULT_FSTAB_REQUIRED, build_boot_v4.FSTAB_REQUIRED_EXT4)
        self.assertIn(b"/dev/block/mapper/ohroot /usr ext4 ro,noload wait,required\n", build_boot_v4.DEFAULT_FSTAB_REQUIRED)
        preload = (ROOT / "platform/tetris_erofs_preload.c").read_text()
        self.assertIn('"erofs"', preload)
        self.assertIn('unsetenv("LD_PRELOAD")', preload)
        shim = (ROOT / "platform/libvulkan_mali_shim.c").read_text()
        self.assertIn("VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME", shim)
        self.assertIn("maxVertexAttribDivisor = 1", shim)
        self.assertIn("VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT", shim)
        adapt_src = (ROOT / "platform/adapt_images.py").read_text()
        self.assertIn('"-i",\n                "8192"', adapt_src)
        self.assertIn('"-m",\n                "0"', adapt_src)
        self.assertIn('"/lib64/libwpa.z.so": wpa_so', adapt_src)
        self.assertIn('"--wpa-so"', adapt_src)
        p0013 = (ROOT / "platform/0013-mesa-venus-vtest-dmabuf-import.patch").read_text()
        self.assertIn("dri_client_wait_sync", p0013)
        self.assertIn("ohos_window_is_permanent_error", p0013)
        self.assertIn("buffer_count = 8", p0013)
        self.assertIn("if (!(usage & PIPE_MAP_UNSYNCHRONIZED))", p0013)
        self.assertIn(".base_sleep_us = 40", p0013)
        mounts = (ROOT / "platform/vendor/tetris-mounts.sh").read_text()
        self.assertIn("echo 15 > /sys/kernel/ged/hal/custom_boost_gpu_freq", mounts)
        gpu_sh = (ROOT / "platform/vendor/tetris-gpu.sh").read_text()
        self.assertIn("ulimit -n 8192", gpu_sh)
        p0015 = (ROOT / "platform/0015-tetris-wpa-sae-wpa-version-compat.patch").read_text()
        self.assertIn("NL80211_WPA_VERSION_2", p0015)


if __name__ == "__main__":
    unittest.main()
