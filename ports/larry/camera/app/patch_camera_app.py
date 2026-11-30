#!/usr/bin/env python3
"""
Corrects the direction tables of OpenHarmony's stock Camera application (6.0.1.130).

What is wrong.  The application wants the phone's position from a "motion" service that
the open-source system does not have.  Its stand-in works the position out from the
accelerometer, but hands on a name out of the wrong list: the number that says "upright"
arrives as "turned to the left", and so on round the circle.  On a phone the result is
that, in every position, the controls are drawn a quarter turn off and photos and
recordings are marked a quarter turn off.

    phone held             stock application takes it for    corrected
    upright                right edge down                   upright
    right edge down        upright                           right edge down
    left edge down         top edge down                     left edge down
    top edge down          left edge down                    top edge down

Three more tables hold values for the back camera that fit neither camera of an ordinary
phone, whose back camera's pictures stand upright after a quarter turn clockwise (sensor
orientation 90) and whose front camera's after three (270):

  - the photo's rotation in the two landscape positions is the same value for both
    cameras.  The camera service adds the sensor's orientation to it for both, so the two
    have to differ: the back camera's landscape photos came out upside down;
  - the rotation written into a recording is 270 for the back camera held upright and 90
    held top edge down -- the front camera's values;
  - the blurred still shown while the application switches between photo and video is
    turned by 270 degrees for both cameras.

(They do fit a phone whose two cameras both report 270.  On the Nord N30 the back camera's
frames are in fact a half turn off what its library reports; the camera driver turns them
(../vdi/device.cpp), so that every application gets an ordinary back camera, and this
application needs the ordinary values.)

What is changed.  In ets/modules.abc of Camera.hap, nine two-byte operands and one jump
distance: four names in SensorService.motionMappingDirection (the branch for phones), the
back camera's two values in getLockStatusRotation (photos) and in
RecorderConfigOperation.getJpegRotation (recordings), and in BlurAnimateUtil.getScapeRotation
the back camera's branch, which now always gives 90.  cameraPicker.hap takes the blurred
still's angle from another function that is right already, and gets the other eight.  Then
the file's own checksum and its checksum in the package.  Nothing is added, moved or
removed, so the patch only applies to the exact files it knows, by their SHA-256.

The package's signature does not survive this.  The output is an unsigned package; sign it
with the key the stock one is signed with -- OpenHarmony's public release key, which comes
with the SDK -- and the signed profile of the stock package:

    T=<SDK>/toolchains/lib
    java -jar $T/hap-sign-tool.jar verify-app -inFile Camera.hap \\
         -outCertChain chain.cer -outProfile profile.p7b
    python3 patch_camera_app.py Camera.hap Camera-unsigned.hap
    java -jar $T/hap-sign-tool.jar sign-app -mode localSign -signAlg SHA256withECDSA \\
         -keystoreFile $T/OpenHarmony.p12 -keystorePwd 123456 \\
         -keyAlias "openharmony application release" -keyPwd 123456 \\
         -appCertFile chain.cer -profileFile profile.p7b -signCode 1 \\
         -inFile Camera-unsigned.hap -outFile Camera-fixed.hap

The result has the stock package's size and layout (-signCode 1 adds the code signature the
stock one carries too).  Put it in the system image in the stock one's place,
system/app/com.ohos.camera/; the same goes for cameraPicker.hap, the camera that other
applications call up.  (Installing it as an update, "bm install -r -p", needs a system whose
package installer can replace a library directory: see ../../system/c_utils.)

usage: patch_camera_app.py STOCK.hap OUT-unsigned.hap
"""
import hashlib
import struct
import sys
import zlib

ABC = b'ets/modules.abc'

# SHA-256 of ets/modules.abc -> (what, [(offset in it, the bytes there, the bytes instead)])
KNOWN = {
    '78ccfe1f9381c89c17809de4355951ce3d2468c03b7b610d0a630c952b1cd7ab': ('Camera.hap 6.0.1.130', [
        (0x230626, '0b3d', '0a3d'),   # photo, back camera, right edge down: 270 becomes 90
        (0x230667, '0a3d', '0b3d'),   # photo, back camera, left edge down: 90 becomes 270
        (0x24d444, '0a3d', '0b3d'),   # recording, back camera, top edge down: 90 becomes 270
        (0x24d4c0, '0b3d', '0a3d'),   # recording, back camera, upright: 270 becomes 90
        (0x2938e4, 'fb3a', '363d'),   # tilt -135..-45: LEFT becomes BOTTOM (read as "right edge down")
        (0x29392f, '363d', 'fb3a'),   # tilt -45..45: BOTTOM becomes LEFT (read as "upright")
        (0x293978, 'fa3a', 'fc3a'),   # tilt 45..135: TOP becomes RIGHT (read as "left edge down")
        (0x2939ad, 'fc3a', 'fa3a'),   # the rest: RIGHT becomes TOP (read as "top edge down")
        (0x29acee, '12', '02'),       # blurred still, back camera: the jump past the next value goes nowhere
        (0x29acfb, 'f750', 'f650'),   # ... and that value is 90 instead of 180
    ]),
    'e560499b74f67928ed021a02a26351598db72abfb28bd6e71b8785d79e0510f9': ('cameraPicker.hap 6.0.1.130', [
        (0x27c651, 'ce49', 'cd49'),   # the same eight, in this file's numbering
        (0x27c692, 'cd49', 'ce49'),
        (0x2998e3, 'cd49', 'ce49'),
        (0x29995f, 'ce49', 'cd49'),
        (0x2de357, 'c047', 'fc49'),
        (0x2de3a2, 'fc49', 'c047'),
        (0x2de3eb, 'bf47', 'c147'),
        (0x2de420, 'c147', 'bf47'),
    ]),
}


def fail(text):
    sys.exit('patch_camera_app: ' + text)


def main():
    if len(sys.argv) != 3:
        fail('usage: patch_camera_app.py STOCK.hap OUT-unsigned.hap')
    data = bytearray(open(sys.argv[1], 'rb').read())

    # the end record and the directory of the archive
    end = data.rfind(b'PK\x05\x06')
    if end < 0:
        fail('not a package: no archive directory')
    count, dir_size, dir_at = struct.unpack_from('<HII', data, end + 10)
    entries_end = 0         # where the last file's bytes end
    abc_local = abc_dir = None
    pos = dir_at
    for _ in range(count):
        if data[pos:pos + 4] != b'PK\x01\x02':
            fail('the archive directory is damaged')
        flags, method = struct.unpack_from('<HH', data, pos + 8)
        packed, size, name_len, extra_len, comment_len = struct.unpack_from('<IIHHH', data, pos + 20)
        local = struct.unpack_from('<I', data, pos + 42)[0]
        name = bytes(data[pos + 46:pos + 46 + name_len])
        if flags & 8:
            fail('an entry with a trailing size record: not a package as the stock ones are built')
        local_name, local_extra = struct.unpack_from('<HH', data, local + 26)
        start = local + 30 + local_name + local_extra
        entries_end = max(entries_end, start + packed)
        if name == ABC:
            if method != 0:
                fail('ets/modules.abc is compressed: not a package as the stock ones are built')
            abc_local, abc_dir, abc_at, abc_size = local, pos, start, size
        pos += 46 + name_len + extra_len + comment_len
    if abc_local is None:
        fail('no ets/modules.abc in the package')

    abc = data[abc_at:abc_at + abc_size]
    digest = hashlib.sha256(abc).hexdigest()
    if digest not in KNOWN:
        fail('this is not one of the packages the patch is made for (ets/modules.abc is %s)' % digest)
    what, changes = KNOWN[digest]
    if abc[:8] != b'PANDA\0\0\0' or struct.unpack_from('<I', abc, 8)[0] != zlib.adler32(bytes(abc[12:])):
        fail('ets/modules.abc does not have the layout expected')
    for at, old, new in changes:
        old, new = bytes.fromhex(old), bytes.fromhex(new)
        if abc[at:at + len(old)] != old:
            fail('unexpected bytes at 0x%x' % at)
        abc[at:at + len(new)] = new
    struct.pack_into('<I', abc, 8, zlib.adler32(bytes(abc[12:])))      # the file's own checksum
    data[abc_at:abc_at + abc_size] = abc
    crc = zlib.crc32(bytes(abc))
    struct.pack_into('<I', data, abc_local + 14, crc)
    struct.pack_into('<I', data, abc_dir + 16, crc)

    # The signature sits between the files and the directory; it is void now.
    removed = dir_at - entries_end
    out = data[:entries_end] + data[dir_at:]
    struct.pack_into('<I', out, end - removed + 16, entries_end)
    open(sys.argv[2], 'wb').write(out)
    print('%s: %d places changed; the old signature (%d bytes) is removed -- sign %s before use'
          % (what, len(changes), removed, sys.argv[2]))


if __name__ == '__main__':
    main()
