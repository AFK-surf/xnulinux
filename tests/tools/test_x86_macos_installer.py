#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""scripts/x86-macos/installer.py on archives made here: the xar and UDIF layers and the whole-file patch, whole and damaged."""
import hashlib, importlib.util, io, lzma, plistlib, struct, unittest, zlib
from pathlib import Path

spec = importlib.util.spec_from_file_location('installer', Path(__file__).resolve().parents[2] / 'scripts/x86-macos/installer.py')
installer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(installer)


def xar(name, data, size=None):
    toc = zlib.compress(f'<xar><toc><file><name>{name}</name><data><offset>4</offset><length>{len(data)}</length>'
                        f'<size>{size or len(data)}</size></data></file></toc></xar>'.encode())
    return io.BytesIO(struct.pack('>4sHHQQI', b'xar!', 28, 1, len(toc), 0, 0) + toc + b'heap' + data)


def udif(chunks):
    """chunks: (kind, first sector, data)"""
    body, table = b'', b''
    for kind, sector, data in chunks:
        table += struct.pack('>IIQQQQ', kind, 0, sector, len(data) // 512, len(body), len(data))
        body += data if kind == 1 else b''
    blkx = bytes(200) + struct.pack('>I', len(chunks)) + table
    xml = plistlib.dumps({'resource-fork': {'blkx': [{'Data': blkx}]}})
    koly = bytearray(512)
    koly[:4] = b'koly'
    koly[216:232] = struct.pack('>QQ', len(body), len(xml))
    return body + xml + bytes(koly)


def patch(data, block=1000):
    out = b'pbzx' + struct.pack('>Q', block)
    for i in range(0, len(data), block):
        d = data[i:i + block]
        c = lzma.compress(d) if i else d        # a block that does not shrink is stored
        out += struct.pack('>QQ', len(d), len(c)) + c
    return struct.pack('<8sQQQQ', b'BXDIFF50', 0, len(data), 0, len(out)) + hashlib.sha1(data).digest() + out


class Installer(unittest.TestCase):
    def view(self, b):
        return installer.View([(0, len(b), io.BytesIO(b), 0)])

    def test_xar_and_udif(self):
        a, b = b'A' * 1024, b'B' * 512
        image = udif([(1, 0, a), (0, 2, bytes(512)), (1, 3, b), (0xffffffff, 4, b'')])
        disk = installer.udif(installer.xar_member(xar('SharedSupport.dmg', image), 'SharedSupport.dmg'))
        self.assertEqual(disk.read(), a + bytes(512) + b)
        self.assertEqual(disk.pread(1000, 600), a[1000:] + bytes(512) + b[:64])

    def test_refused(self):
        for f in (io.BytesIO(b'PK\3\4' + bytes(60)), xar('Payload', b'x'), xar('SharedSupport.dmg', b'x', 2)):
            with self.assertRaises(SystemExit):
                installer.xar_member(f, 'SharedSupport.dmg')
        with self.assertRaises(SystemExit):
            installer.udif(self.view(udif([(0x80000005, 0, bytes(512))])))

    def test_short_package(self):
        with self.assertRaises(SystemExit):
            installer.View([(0, 100, io.BytesIO(bytes(50)), 0)]).pread(0, 100)

    def test_patch(self):
        data = bytes(range(256)) * 100
        out = io.BytesIO()
        installer.whole_file_patch(io.BytesIO(patch(data)), out)
        self.assertEqual(out.getvalue(), data)

    def test_damaged_patch(self):
        p = bytearray(patch(bytes(range(256)) * 100))
        p[100] ^= 1     # in the stored block
        with self.assertRaises(SystemExit):
            installer.whole_file_patch(io.BytesIO(bytes(p)), io.BytesIO())
        with self.assertRaises(SystemExit):
            installer.whole_file_patch(io.BytesIO(patch(b'x' * 3000)[:-900]), io.BytesIO())


if __name__ == '__main__':
    unittest.main()
