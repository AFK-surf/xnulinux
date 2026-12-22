#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""scripts/x86-macos/system.py on archives made here: the cryptex patch, the Apple Archives and the desktop's settings."""
import importlib.util, io, lzma, plistlib, struct, sys, tarfile, unittest
from datetime import datetime
from pathlib import Path

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('system', Path(__file__).resolve().parents[2] / 'scripts/x86-macos/system.py')
system = importlib.util.module_from_spec(spec)
spec.loader.exec_module(system)


def pbzx(data, block=1000):
    out = b'pbzx' + struct.pack('>Q', block)
    for i in range(0, len(data), block):
        d = data[i:i + block]
        c = lzma.compress(d) if i else d
        out += struct.pack('>QQ', len(d), len(c)) + c
    return out


def ridiff(total, extents, files, plain, extra=b''):
    """files: (size, first extent); plain: the patch's data"""
    meta = bytes(32) + struct.pack('<4Q', total, 0, len(extents), len(files))
    for x in extents:
        meta += struct.pack('<2Q', *x)
    for size, first in files:
        meta += struct.pack('<5QBQ', size, 0, 0, first, 1, 14, 0)
        meta += bytes(12 * ((size + 65535) // 65536 - 1) + 4)
    parts = [pbzx(meta + extra), pbzx(b''), pbzx(plain)]
    at, offsets = 62, []
    for p in parts:
        offsets.append(at)
        at += len(p)
    return b'RIDIFF10' + bytes(22) + struct.pack('<4Q', *offsets, at) + b''.join(parts)


def yaa(kind, path, data=None, link=None, **more):
    h = b'TYP1' + kind.encode() + b'PATP' + struct.pack('<H', len(path)) + path.encode()
    h += b'MOD2' + struct.pack('<H', more.get('mode', 0o644)) + b'UID1' + bytes([more.get('uid', 0)])
    if link is not None:
        h += b'LNKP' + struct.pack('<H', len(link)) + link.encode()
    if 'xattr' in more:
        h += b'XATA' + struct.pack('<H', len(more['xattr']))
    if data is not None:
        h += b'DATB' + struct.pack('<I', len(data))
    if more.get('hard'):
        h += b'HLC1\1'
    return b'YAA1' + struct.pack('<H', len(h) + 6) + h + more.get('xattr', b'') + (data or b'')


class Cryptex(unittest.TestCase):
    big, small = bytes(range(256)) * 300, b'small' * 100        # 76,800 bytes are two chunks
    raw = [b'a' * 4096, b'b' * 4096, b'c' * 100]
    extents = [(4096, 8192), (16384, 4096)]
    files = [(len(small), 1), (len(big), 0)]                     # in the patch's order, not the image's

    def make(self, patch):
        image, forks = io.BytesIO(), io.BytesIO()
        system.cryptex(io.BytesIO(patch), image, forks)
        return image.getvalue(), forks.getvalue()

    def test_image_and_forks(self):
        image, forks = self.make(ridiff(20580, self.extents, self.files, self.small + self.big + b''.join(self.raw)))
        self.assertEqual(forks, self.small + self.big)
        self.assertEqual(len(image), 20580)
        self.assertEqual((image[:4096], image[12288:16384], image[20480:]), tuple(self.raw))
        self.assertEqual(image[4096:4120], b'XNULFORK' + struct.pack('<2Q', len(self.small), len(self.big)))
        self.assertEqual(image[16384:16408], b'XNULFORK' + struct.pack('<2Q', 0, len(self.small)))

    def test_refused(self):
        plain = self.small + self.big + b''.join(self.raw)
        for patch in (ridiff(20580, self.extents, self.files, plain[:-1]), ridiff(20580, self.extents, self.files, plain + b'x'),
                      ridiff(20580, self.extents, self.files, plain, extra=b'x'), b'BXDIFF50' + bytes(80)):
            with self.assertRaises(SystemExit):
                self.make(patch)


class Payload(unittest.TestCase):
    def tar(self, archive, have=()):
        out = io.BytesIO()
        system.archive_to_tar(system.Stream(system.blocks(io.BytesIO(pbzx(archive)))), out, set(have))
        return tarfile.open(fileobj=io.BytesIO(out.getvalue() + bytes(1024)))

    def test_members(self):
        data = bytes(range(256)) * 20       # over several blocks
        long = 'System/Library/' + 'x' * 120
        t = self.tar(yaa('D', '', mode=0o755) + yaa('D', 'usr', mode=0o755) + yaa('F', 'usr/a', data, uid=3, mode=0o4755, xattr=b'q' * 1500) +
                     yaa('F', 'usr/skipped', data) + yaa('L', 'usr/l', link='a') + yaa('F', long, b'end') + yaa('F', 'private/x', b'no'), ['usr/skipped'])
        self.assertEqual(t.getnames(), ['usr', 'usr/a', 'usr/l', long])
        a = t.getmember('usr/a')
        self.assertEqual((a.mode, a.uid, t.extractfile(a).read()), (0o4755, 3, data))
        self.assertEqual(t.getmember('usr/l').linkname, 'a')
        self.assertEqual(t.extractfile(long).read(), b'end')

    def test_what_is_left_out(self):
        t = self.tar(yaa('F', 'System/Library/Kernels/kernel', b'x') + yaa('F', 'System/Library/KernelsOther', b'x') +
                     yaa('F', 'System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow', b'x') +
                     yaa('L', 'System/Library/Frameworks/WebKit.framework', link='../../../System/Cryptexes/OS/x') +
                     yaa('F', 'Library/x', b'x') + yaa('L', 'System/Library/Templates/Data/Applications/Safari.app', link='../System/Cryptexes/App/x') +
                     yaa('F', 'System/Library/LaunchAgents/a.plist', b'x') + yaa('F', 'System/Library/LaunchDaemons/d.plist', b'x'))
        self.assertEqual(t.getnames(), ['System/Library/KernelsOther', 'System/Library/Templates/Data/Applications/Safari.app',
                                        'System/Library/LaunchAgents/a.plist', 'System/Library/LaunchDaemons/d.plist'])

    def test_recovery(self):
        source, out = io.BytesIO(), io.BytesIO()
        with tarfile.open(fileobj=source, mode='w', format=tarfile.GNU_FORMAT) as t:
            for name, link in (('usr/bin/a', None), ('System/Library/dyld/cache', None), ('System/Library/dyldother', None),
                               ('private', 'System/Volumes/Data/private'), ('usr/l', 'bin/a')):
                m = tarfile.TarInfo(name)
                if link:
                    m.type, m.linkname = tarfile.SYMTYPE, link
                else:
                    m.size = 3
                t.addfile(m, io.BytesIO(b'abc'))
        source.seek(0)
        system.recovery(source, out)
        out.seek(0)
        with tarfile.open(fileobj=out) as t:
            self.assertEqual(t.getnames()[:3], ['usr/bin/a', 'System/Library/dyldother', 'usr/l'])
            self.assertEqual(t.extractfile('usr/bin/a').read(), b'abc')
            self.assertTrue(t.getmember('private').isdir())
            self.assertEqual(len(t.getnames()), 3 + len(system.FIRMLINKS))

    def test_refused(self):
        for archive in (b'NOPE\6\0', yaa('F', 'usr/h', hard=True), yaa('F', 'usr/a', b'x' * 50)[:-10], b'YAA1\x0b\0TYPZ\0'):
            with self.assertRaises(SystemExit):
                self.tar(archive)
        with self.assertRaises(SystemExit):
            list(system.blocks(io.BytesIO(bytes(40))))


class Settings(unittest.TestCase):
    def test_files(self):
        files = system.settings(datetime(2026, 1, 2))
        for x in files.values():
            plistlib.dumps(x, fmt=plistlib.FMT_BINARY)
        choice, = files[system.HOME + 'Library/Application Support/com.apple.wallpaper/Store/Index.plist']['AllSpacesAndDisplays']['Linked']['Content']['Choices']
        self.assertEqual(plistlib.loads(choice['Configuration'])['url'], {'relative': 'file://' + system.PICTURE})
        dock = files[system.HOME + 'Library/Preferences/com.apple.dock.plist']['persistent-apps']
        self.assertIn('file:///System/Applications/Utilities/Disk%20Utility.app/', [x['tile-data']['file-data']['_CFURLString'] for x in dock])
        self.assertIs(files[system.DATA + 'private/var/db/com.apple.xpc.launchd/disabled.plist']['com.apple.watchdogd'], True)


if __name__ == '__main__':
    unittest.main()
