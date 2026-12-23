import hashlib
import unittest

import layout


class LayoutTests(unittest.TestCase):
    dump = """Slot 1:
  Name: system_b
  Extents:
    0 .. 7 linear super 40
    8 .. 23 linear super 8
  Name: my_product_b
  Extents:
    0 .. 7 linear super 64
Update state: none
Current slot: _b
"""
    def test_extent_order_does_not_follow_disk_order(self):
        ext = layout.read_map(self.dump, ['system_b'])
        self.assertEqual(ext['system_b'],[(40*512,4096),(8*512,8192)])

    def test_reject_inconsistent_layout(self):
        for old,new in [('none','merging'),('Slot 1','Slot 0'),('_b\n  Extents','_a\n  Extents'),
                        ('8 .. 23','9 .. 23'),('super 8','super 40'),('super 8','super 90000000'),
                        ('linear super 8','zero'),('slot: _b','slot: _a')]:
            with self.subTest(old=old),self.assertRaises(ValueError):
                layout.read_map(self.dump.replace(old,new),['system_b'])

    def test_two_level_tree(self):
        salt = b'example'
        data = bytes(range(137))
        h = lambda b: hashlib.sha256(salt+b).digest()
        leaves = b''.join(h(bytes([b])*4096) for b in data)
        padded = leaves.ljust(8192,b'\0')
        level = (h(padded[:4096])+h(padded[4096:])).ljust(4096,b'\0')
        self.assertEqual(layout.merkle(leaves,salt), h(level))
        self.assertNotEqual(layout.merkle(leaves[:-1]+bytes([leaves[-1]^1]),salt),h(level))

    def test_physical_read_restores_original_logical_order(self):
        ext = [(8192,4096),(0,8192)]
        first = b'F'*4096
        second = b'S'*8192
        raw = second+first
        blocks = list(layout.mapped_blocks(ext,raw,0))
        self.assertEqual(sorted(blocks),[(0,first),(4096,second)])
        self.assertEqual(list(layout.mapped_blocks(ext,raw[4096:8192],4096)),[(8192,second[:4096])])

    def test_read_metadata_crosses_extent_and_chunk_boundaries(self):
        from pathlib import Path
        import gzip
        from tempfile import TemporaryDirectory
        with TemporaryDirectory() as folder:
            folder=Path(folder)
            for i,part in enumerate([b'abcde',b'fghij']):
                (folder/f'{i:03d}.img.gz').write_bytes(gzip.compress(part))
            ext=[(8,2),(3,5),(0,3)]
            self.assertEqual(layout.read_logical(folder,ext,1,7,5),b'jdefgha')
            with self.assertRaises(ValueError):
                layout.read_logical(folder,ext,9,2,5)
