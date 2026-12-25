import gzip
import hashlib
import io
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
import capture


class BackupTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.path = self.root / 'boot_b.img'
        self.data = b'ANDROID!' * 33
        self.expected = len(self.data), hashlib.sha256(self.data).hexdigest()

    def save(self, path, data):
        capture.save(path, io.BytesIO(data), self.expected)

    def test_truncated_or_changed_has_no_output(self):
        for data in [self.data[:-1], self.data + b'!', b'X' * len(self.data)]:
            with self.assertRaises(ValueError):
                self.save(self.path, data)
            self.assertEqual(list(self.root.iterdir()), [])

    def test_does_not_replace_a_backup(self):
        self.save(self.path, self.data)
        with self.assertRaises(FileExistsError):
            self.save(self.path, self.data)
        self.assertEqual(self.path.read_bytes(), self.data)
        self.assertEqual(self.path.stat().st_mode & 0o077, 0)

    def test_compressed_image_is_verified_as_raw_bytes(self):
        path = self.root / 'super.img.gz'
        self.save(path, self.data)
        self.assertEqual(gzip.decompress(path.read_bytes()), self.data)
        self.assertEqual(capture.digest(path), self.expected)

    def test_private_storage_is_excluded(self):
        names = set(capture.IMAGES)
        for name in ['boot_b','vendor_boot_b','recovery_b','init_boot_a','vbmeta_b','dtbo_a','modem_b']:
            self.assertIn(name, names)
        for name in ['userdata','persist','metadata','keystore','frp','devinfo','modemst1','super']:
            self.assertNotIn(name, names)

    def test_check_device_before_root(self):
        for i in range(4):
            fields = list(capture.IDENTITY)
            fields[i] = 'unexpected'
            with self.assertRaises(ValueError):
                capture.require_target(fields)
        capture.require_target(capture.IDENTITY)

    def test_super_requires_idle_and_linear_layout(self):
        line = '0-1275904: linear, 8:14 2048'
        capture.require_idle('0', '', [line]*5)
        for args in [('11','',[line]*5), ('0','vendor_b',[line]*5),
                     ('0','',[line]*4), ('0','',[line]*4+['0-1: snapshot, 8:1 8:2']),
                     ('0','',[line]*4+['']), ('0','',[line]*4+[line+'\n2-5: user, dm-user'])]:
            with self.assertRaises(ValueError):
                capture.require_idle(*args)

    def test_resume_super_retains_complete_chunks_only(self):
        blob = b'abcdef12345678'
        size = 5
        with self.assertRaises(ValueError):
            capture.write_parts(self.root, io.BytesIO(blob[:9]), 0, len(blob), size)
        self.assertEqual([p.name for p in self.root.iterdir()], ['000.img.gz'])
        start = capture.resume_offset(self.root, len(blob), size)
        self.assertEqual(start, 5)
        capture.write_parts(self.root, io.BytesIO(blob[start:]), start, len(blob), size)
        self.assertEqual(capture.parts_digest(self.root,len(blob),size),
                         (len(blob),hashlib.sha256(blob).hexdigest()))
        self.assertEqual(capture.resume_offset(self.root,len(blob),size),len(blob))
        (self.root/'001.img.gz').write_bytes(b'broken')
        with self.assertRaises(OSError):
            capture.parts_digest(self.root,len(blob),size)

    def test_rejects_missing_and_extra_parts(self):
        (self.root/'001.img.gz').write_bytes(gzip.compress(self.data))
        with self.assertRaises(ValueError):
            capture.resume_offset(self.root, 20, 10)
        with self.assertRaises(ValueError):
            capture.parts_digest(self.root,20,10)
