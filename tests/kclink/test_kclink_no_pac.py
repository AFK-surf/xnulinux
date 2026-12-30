#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The opt-in AArch64 PAC instruction translation in scripts/kclink/kclink.py."""
import struct
import sys
import unittest
from pathlib import Path

TEST_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TEST_DIR.parents[1] / 'scripts' / 'kclink'))
sys.path.insert(0, str(TEST_DIR))
import kclink  # noqa: E402
from mkcollection import SPEC_ONE, Workdir  # noqa: E402
from mkmacho import Object, segments  # noqa: E402


class NoPac(unittest.TestCase):
    def test_instruction_rewrites_and_unrelated_words(self):
        instructions = [
            0xdac10020, 0xdac10462, 0xdac108a4, 0xdac10ce6,
            0xdac11128, 0xdac1156a, 0xdac119ac, 0xdac11dee,
            0xdac143f0, 0xdac147f1,
            0xd503211f, 0xd503215f, 0xd503219f, 0xd50321df,
            0xd503233f, 0xd503237f, 0xd50323bf, 0xd50323ff,
            0xd65f0bff, 0xd65f0fff, 0xd65f03c0, 0xd503201f,
        ]
        data = bytearray(struct.pack(f'<{len(instructions)}I', *instructions))

        self.assertEqual(kclink.neutralize_pac(data), 20)
        self.assertEqual(struct.unpack_from('<20I', data), (kclink.NOP,) * 18 + (kclink.RET,) * 2)
        self.assertEqual(struct.unpack_from('<2I', data, 80), (0xd65f03c0, 0xd503201f))

    def test_invalid_ranges_are_rejected(self):
        for start, end in ((1, 4), (0, 3), (-4, 4), (0, 8)):
            with self.subTest(start=start, end=end), self.assertRaises(ValueError):
                kclink.neutralize_pac(bytearray(4), start, end)

    def test_no_pac_cli_rewrites_native_kext_text(self):
        work = Workdir(self.addCleanup)
        work.template()
        symbols, _ = work.kernel()
        kernel = bytearray(work.read('kernel'))
        image = kclink.Image(kernel)
        command_offset = kclink.HEADER.size
        for command, raw in image.cmds:
            if command == kclink.LC_SEGMENT_64 and kclink.Segment(raw).name == '__TEXT_EXEC':
                struct.pack_into('<ii', kernel, command_offset + 56, 7, 5)
            command_offset += len(raw)
        text_exec = next(s for s in segments(kernel) if s['name'] == '__TEXT_EXEC')
        text = next(s for s in text_exec['sections'] if s['sectname'] == '__text')
        struct.pack_into('<I', kernel, text['offset'], 0xdac10020)
        work.write('kernel', bytes(kernel))
        obj = Object()
        text = obj.text(0xdac10020, 0xd65f0bff)
        obj.define('_one_start', text)
        obj.define('_one_stop', text, 4)
        spec = work.native(SPEC_ONE, [obj])

        status, _, err = work.link('--native', spec, output='first.kc')
        self.assertEqual((status, err), (0, ''))
        status, _, err = work.link('--no-pac', '--keep', SPEC_ONE['bundle'], base='first.kc')

        self.assertEqual((status, err), (0, ''))
        collection = work.collection()
        self.assertEqual(collection.u32(symbols['_kernel_start']), kclink.NOP)
        kext_off, _ = collection.entry(SPEC_ONE['bundle'])
        kext = kclink.Image(collection.buf, kext_off)
        text_exec = next(s for s in kext.segments if s.name == '__TEXT_EXEC')
        start = next(s.addr for s in text_exec.sections if s.sectname == '__text')
        self.assertEqual(collection.u32(start), kclink.NOP)
        self.assertEqual(collection.u32(start + 4), kclink.RET)


if __name__ == '__main__':
    unittest.main()
