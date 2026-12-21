#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Tests for the readers of xnu.ko's framebuffer dump: tools/hosted/fb2png.py and xnu-stream.py's dump_mode.

    python3 tests/tools/test_fb_dump.py
"""
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HOSTED = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools', 'hosted')
spec = importlib.util.spec_from_file_location('xnu_stream', os.path.join(HOSTED, 'xnu-stream.py'))
xnu_stream = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xnu_stream)


def dump(path, width, height, room, seq=2):
    """A 3 x 2 mode's rows in a dump with room for `room` pixels, as xnu.ko writes it."""
    rows = b''.join(struct.pack('<I', 0xff000000 | (y << 16) | (x << 8) | 0x40) for y in range(height) for x in range(width))
    with open(path, 'wb') as f:
        f.write(rows.ljust(room * 4, b'\xee') + struct.pack('<QII', seq, width, height))


class DumpTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.dump = os.path.join(self.dir.name, 'fb.raw')
        self.png = os.path.join(self.dir.name, 'fb.png')

    def fb2png(self):
        return subprocess.run([sys.executable, os.path.join(HOSTED, 'fb2png.py'), self.dump, self.png], capture_output=True, text=True)

    def test_mode_smaller_than_the_room(self):
        dump(self.dump, 3, 2, 20)
        self.assertEqual(xnu_stream.dump_mode(self.dump), (3, 2))
        self.assertEqual(self.fb2png().returncode, 0)
        png = open(self.png, 'rb').read()
        self.assertEqual(struct.unpack('>II', png[16:24]), (3, 2))
        size = struct.unpack('>I', png[33:37])[0]
        rows = zlib.decompress(png[41:41 + size])
        self.assertEqual(rows, b''.join(b'\0' + b''.join(bytes((y, x, 0x40)) for x in range(3)) for y in range(2)))

    def test_no_frame(self):
        for content in (b'', b'\0' * 64, struct.pack('<QII', 2, 4, 4)):
            open(self.dump, 'wb').write(content)
            self.assertIsNone(xnu_stream.dump_mode(self.dump))
            r = self.fb2png()
            self.assertEqual(r.returncode, 1)
            self.assertIn('no frame', r.stderr)

    def test_rows_being_written(self):
        dump(self.dump, 3, 2, 6, seq=3)
        r = self.fb2png()
        self.assertEqual(r.returncode, 1)
        self.assertIn('no whole frame', r.stderr)


if __name__ == '__main__':
    unittest.main()
