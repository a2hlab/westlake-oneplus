import struct
import unittest

import inspect_boot as ib


def tree(value=b'dodge\0'):
    data = struct.pack('>5I', 1, 0, 3, len(value), 0) + value
    data += b'\0' * (-len(value) % 4) + struct.pack('>2I', 2, 9)
    strings = b'model\0'
    return struct.pack('>10I', 0xd00dfeed, 56+len(data)+len(strings), 56, 56+len(data),
                       40, 17, 16, 0, len(strings), len(data)) + b'\0'*16 + data + strings


class BoardTests(unittest.TestCase):
    def test_selected_tree(self):
        trees = ib.split_trees(tree(b'one\0') + tree(b'two\0') + tree())
        self.assertEqual(len(trees), 3)
        self.assertEqual(ib.root_properties(trees[2]), {'model': b'dodge\0'})

    def test_corrupt_and_truncated(self):
        for data in [b'', b'bad', tree()[:-1], tree() + b'extra',
                     tree()[:4] + bytes(4) + tree()[8:]]:
            with self.assertRaises(ValueError):
                ib.split_trees(data)

    def test_overlay_bounds(self):
        blob = tree()
        hdr = struct.pack('>8I', 0xd7b7ab1e, 64 + len(blob), 32,32,1,32,4096,0)
        entry = struct.pack('>8I',len(blob),64,0,0,0,0,0,0)
        self.assertEqual(ib.overlays(hdr+entry+blob), [blob])
        for dt in [b'',hdr+entry+blob[:-1],hdr+bytes(32)+blob]:
            with self.assertRaises(ValueError):
                ib.overlays(dt)

    def test_overlay_must_match_the_actual_project_and_running_board(self):
        live = {'model':['dodge'], 'qcom,board-id':[262152,0], 'compatible':['qcom,sun-mtp']}
        overlay = dict(live, **{'oplus,project-id':[23895,23893]})
        ib.check_overlay(live,overlay)
        for k,value in [('model',['different']), ('qcom,board-id',[0,0]), ('oplus,project-id',[23821])]:
            with self.assertRaises(ValueError):
                ib.check_overlay(live,dict(overlay,**{k:value}))

    def test_avb_hash_is_partition_specific_and_salted(self):
        import hashlib
        salt = b'1234'
        data = b'input bytes'
        name = b'init_boot'
        digest = hashlib.sha256(salt+data).digest()
        payload = struct.pack('>Q32sIIII60x',len(data),b'sha256',len(name),len(salt),32,0)+name+salt+digest
        payload += bytes(-len(payload)%8)
        descriptor = struct.pack('>QQ',2,len(payload))+payload
        header = bytearray(256)
        header[:4] = b'AVB0'
        struct.pack_into('>Q',header,20,len(descriptor))
        struct.pack_into('>QQ',header,96,0,len(descriptor))
        vbmeta = header + descriptor
        self.assertEqual(ib.avb_match(vbmeta,'init_boot',data+b'padding'),len(data))
        for label,contents in [('boot',data),('init_boot',b'X'+data),('init_boot',data[:-1])]:
            with self.assertRaises(ValueError):
                ib.avb_match(vbmeta,label,contents)

    def test_kernel_sha_is_for_the_kernel_payload_only(self):
        import hashlib, tempfile
        from pathlib import Path
        kernel=b'ARM64 Payload'
        head=bytearray(4096)
        head[:8]=b'ANDROID!'
        struct.pack_into('<I', head,8,len(kernel))
        struct.pack_into('<I', head,40,4)
        with tempfile.TemporaryDirectory() as d:
            image=Path(d)/'boot_b.img'
            image.write_bytes(head+kernel+bytes(4096))
            self.assertEqual(ib.kernel_digest(image),hashlib.sha256(kernel).hexdigest())
            image.write_bytes(head+kernel[:-1])
            with self.assertRaises(ValueError):
                ib.kernel_digest(image)
