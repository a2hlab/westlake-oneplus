import contextlib
import io
import json
import subprocess
import unittest
from unittest.mock import Mock, patch

import inventory


class InventoryTests(unittest.TestCase):
    device = "REDACTED device usb:1 product:example model:CPH2655 transport_id:7"

    def test_requires_one_authorized_transport(self):
        for row in ("", "abc unauthorized transport_id:1", "abc offline transport_id:2",
                    self.device + "\nsecond device usb:2 transport_id:8"):
            with self.subTest(row=row), self.assertRaises(inventory.Stop):
                inventory.select("List of devices attached\n" + row)

    def test_explicit_transport(self):
        rows = self.device + "\nsecond device usb:2 transport_id:8"
        self.assertEqual(inventory.select(rows, 7), "7")
        with self.assertRaises(inventory.Stop):
            inventory.select(rows, 9)

    def test_refuses_a_different_phone_after_identity_only(self):
        read = Mock(side_effect=["OnePlus", "CPH2513", "SM6375"])
        with self.assertRaises(inventory.Stop):
            inventory.collect(read)
        self.assertEqual(read.call_count, 3)

    def test_inconsistent_soc_is_rejected(self):
        read = Mock(side_effect=["OnePlus", "CPH2655", "SM8650"])
        with self.assertRaises(inventory.Stop):
            inventory.collect(read)

    def test_known_model_optional_reads_and_private_data(self):
        values = {
            ("getprop", "ro.product.manufacturer"): "OnePlus",
            ("getprop", "ro.product.model"): "CPH2653",
            ("getprop", "ro.soc.model"): "SM8750",
            ("getprop", "ro.boot.slot_suffix"): "_b",
            ("getprop", "ro.serialno"): "REDACTED",
            ("getconf", "PAGE_SIZE"): "16384",
            ("ls", "-1", "/dev/block/by-name"): "super\nboot_a\ninit_boot_b\nunrelated\n",
        }
        seen = []
        def read(*args):
            seen.append(args)
            return values.get(args)
        result = inventory.collect(read)
        self.assertEqual(result["ro.boot.slot_suffix"], "_b")
        self.assertIsNone(result["ro.boot.flash.locked"])
        self.assertEqual(result["page_bytes"], 16384)
        self.assertEqual(result["visible_partitions"], ["boot_a", "init_boot_b", "super"])
        self.assertNotIn("REDACTED", json.dumps(result))
        self.assertNotIn(("getprop", "ro.serialno"), seen)
        self.assertTrue(all(cmd[0] in ("getprop", "uname", "getconf", "ls", "wm") for cmd in seen))

    def test_inaccessible_properties_remain_unknown(self):
        read = Mock(side_effect=lambda *args: {
            ("getprop", "ro.product.manufacturer"): "OnePlus",
            ("getprop", "ro.product.model"): "PJZ110",
        }.get(args))
        result = inventory.collect(read)
        for key in ("visible_partitions", "page_bytes", "ro.boot.slot_suffix", "ro.soc.model"):
            self.assertIsNone(result[key])

    def test_report_uses_only_selected_transport_and_omits_serial(self):
        def run(command, **kwargs):
            self.assertEqual(command[:4], ["adb", "-t", "7", "shell"])
            self.assertIn(command[4], ("getprop", "uname", "getconf", "ls", "wm"))
            out = {"ro.product.manufacturer": "OnePlus", "ro.product.model": "CPH2655",
                   "ro.soc.model": "SM8750", "PAGE_SIZE": "4096"}.get(command[-1], "")
            return subprocess.CompletedProcess(command, 0, out, "")
        with patch("sys.argv", ["inventory.py"]), \
                patch("subprocess.check_output", return_value=self.device), \
                patch("subprocess.run", side_effect=run), \
                contextlib.redirect_stdout(io.StringIO()) as stdout:
            self.assertEqual(inventory.main(), 0)
        self.assertEqual(json.loads(stdout.getvalue())["page_bytes"], 4096)
        self.assertNotIn("REDACTED", stdout.getvalue())

    def test_disconnect_produces_no_partial_report(self):
        def run(command, **kwargs):
            return subprocess.CompletedProcess(command, 1, "", "adb: device offline")
        with patch("sys.argv", ["inventory.py"]), \
                patch("subprocess.check_output", return_value=self.device), \
                patch("subprocess.run", side_effect=run), \
                contextlib.redirect_stdout(io.StringIO()) as stdout, \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(inventory.main(), 2)
        self.assertEqual(stdout.getvalue(), "")


if __name__ == "__main__":
    unittest.main()
