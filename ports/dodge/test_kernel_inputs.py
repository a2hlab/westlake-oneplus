import hashlib
from pathlib import Path
import tempfile
import unittest
import kernel_inputs as ki


class KernelTests(unittest.TestCase):
    def test_real_project_count(self):
        self.assertEqual(len(ki.projects()),33)

    def test_reject_unpinned_manifest_even_with_updated_checksum(self):
        blob = b'<manifest><project name="kernel/common" path="common" revision="main"/></manifest>'
        with self.assertRaises(ValueError):
            ki.parse(blob,dict(manifest_sha256=hashlib.sha256(blob).hexdigest(),revision='main'))

    def test_mismatched_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            image=Path(tmp)/'Image'
            image.write_bytes(b'wrong')
            with self.assertRaises(ValueError):
                ki.check_image(image)

    def test_checkout_exact_revs(self):
        with tempfile.TemporaryDirectory() as tmp, self.assertRaises(ValueError):
            ki.check_tree(Path(tmp))
