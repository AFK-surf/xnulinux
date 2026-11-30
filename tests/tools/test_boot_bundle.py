#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""scripts/boot-bundle.py: the settings it prints for a boot.json, and what it refuses.

    python3 -m unittest discover -s tests/tools
"""
import copy
import json
import os
import shlex
import subprocess
import sys
import tempfile
import unittest

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts', 'boot-bundle.py')
GOOD = {
    'schema_version': 1,
    'image': 'xnu/kc.bin',
    'trustcache': 'xnu/trustcache.bin',
    'root_uuid': '11111111-2222-3333-4444-555555555555',
    'boot_uuid': '66666666-7777-8888-9999-000000000000',
    'preboot_uuid': 'AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE',
    'cpus': 4,
    'ram_mb': 7900,
    'bootargs': 'amfi_get_out_of_my_way=1 lp-sip0=2050',
    'display': None,
}


class BootBundle(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def run_tool(self, bundle, name='boot.json', arg=None):
        path = os.path.join(self.dir.name, name)
        with open(path, 'w') as f:
            f.write(bundle if isinstance(bundle, str) else json.dumps(bundle))
        return subprocess.run([sys.executable, TOOL, arg or path], stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def settings(self, bundle, **kw):
        r = self.run_tool(bundle, **kw)
        self.assertEqual((r.returncode, r.stderr), (0, b''))
        out = {}
        for line in r.stdout.decode().splitlines():
            name, value = line.split('=', 1)
            words = shlex.split(value)
            out[name] = words[0] if words else ''
            self.assertLessEqual(len(words), 1, 'one shell word for each setting: ' + line)
        return out

    def refused(self, change, why):
        b = copy.deepcopy(GOOD)
        change(b)
        r = self.run_tool(b)
        self.assertEqual((r.returncode, r.stdout), (1, b''), b)
        self.assertIn(why, r.stderr.decode())

    def test_no_display(self):
        self.assertEqual(self.settings(GOOD), {
            'IMAGE': 'xnu/kc.bin', 'TRUSTCACHE': 'xnu/trustcache.bin', 'ROOT_UUID': GOOD['root_uuid'], 'BOOT_UUID': GOOD['boot_uuid'],
            'PREBOOT_UUID': GOOD['preboot_uuid'], 'CPUS': '4', 'RAM_MB': '7900', 'BOOTARGS': GOOD['bootargs'],
            'FB_WIDTH': '0', 'FB_HEIGHT': '0'})

    def test_display(self):
        s = self.settings(dict(GOOD, display={'width': 1280, 'height': 800, 'hz': 30}))
        self.assertEqual((s['FB_WIDTH'], s['FB_HEIGHT']), ('1280', '800'))
        self.assertEqual(s['BOOTARGS'], GOOD['bootargs'] + ' droidvm-display-hz=30')

    def test_display_with_no_other_boot_argument(self):
        s = self.settings(dict(GOOD, bootargs='', display={'width': 1920, 'height': 1080, 'hz': 60}))
        self.assertEqual(s['BOOTARGS'], 'droidvm-display-hz=60')

    def test_no_trust_cache(self):
        self.assertEqual(self.settings(dict(GOOD, trustcache=None))['TRUSTCACHE'], '')

    def test_a_directory_is_its_boot_json(self):
        self.assertEqual(self.settings(GOOD, arg=self.dir.name)['IMAGE'], 'xnu/kc.bin')

    def test_golden_verity_is_checked_and_not_used(self):
        g = {'root_hash': 'ab' * 32, 'salt': 'cd' * 32, 'data_blocks': 16777216}
        self.assertEqual(self.settings(dict(GOOD, golden_verity=g)), self.settings(GOOD))
        self.assertEqual(self.settings(dict(GOOD, golden_verity=dict(g, salt='cd', data_blocks=1))), self.settings(GOOD))
        for bad in 'XYZ', 'ab' * 31, 'ab' * 33, 'AB' * 32, 'ab' * 31 + 'a':	# a SHA-256: 32 bytes, in lower case
            self.refused(lambda b: b.update(golden_verity=dict(g, root_hash=bad)), 'golden_verity.root_hash is not 32 bytes')
        for bad in '', 'c', 'cdc', 'cd' * 33, 'CD':	# 1 to 32 bytes
            self.refused(lambda b: b.update(golden_verity=dict(g, salt=bad)), 'golden_verity.salt is not 1 to 32 bytes')
        self.refused(lambda b: b.update(golden_verity=dict(g, data_blocks=0)), 'golden_verity.data_blocks')
        self.refused(lambda b: b.update(golden_verity=dict(g, data_blocks=16777217)), 'golden_verity.data_blocks is not a whole number from 1 to 16777216')
        self.refused(lambda b: b.update(golden_verity=dict(g, extra=1)), 'does not know: extra')
        self.refused(lambda b: b.update(golden_verity={'root_hash': 'ab'}), 'golden_verity has no salt')

    def test_the_most_that_is_taken(self):
        s = self.settings(dict(GOOD, ram_mb=57343, bootargs='a' * 768))
        self.assertEqual((s['RAM_MB'], s['BOOTARGS']), ('57343', 'a' * 768))

    def test_what_is_printed_is_one_shell_word_each(self):
        s = self.settings(dict(GOOD, bootargs="a=1 b=$(reboot) c=`id` d='x' ; e"))
        self.assertEqual(s['BOOTARGS'], "a=1 b=$(reboot) c=`id` d='x' ; e")

    def test_refused(self):
        self.refused(lambda b: b.update(schema_version=2), 'schema_version is not 1')
        self.refused(lambda b: b.update(schema_version=True), 'schema_version is not 1')
        self.refused(lambda b: b.pop('display'), 'has no display')
        self.refused(lambda b: b.pop('preboot_uuid'), 'has no preboot_uuid')
        self.refused(lambda b: b.update(platform='x'), 'does not know: platform')
        self.refused(lambda b: b.update(image='/lib/firmware/xnu/kc.bin'), 'image is not a name under the firmware path')
        self.refused(lambda b: b.update(image='xnu/../../etc/shadow'), 'image is not a name')
        self.refused(lambda b: b.update(image=None), 'image is not a name')
        self.refused(lambda b: b.update(trustcache='a b'), 'trustcache is not a name')
        self.refused(lambda b: b.update(root_uuid='1111'), 'root_uuid is not a UUID')
        self.refused(lambda b: b.update(boot_uuid=GOOD['boot_uuid'] + '\n'), 'boot_uuid is not a UUID')
        self.refused(lambda b: b.update(cpus=0), 'cpus is not a whole number from 1 to 32')
        self.refused(lambda b: b.update(cpus=33), 'cpus is not')
        self.refused(lambda b: b.update(cpus='4'), 'cpus is not')
        self.refused(lambda b: b.update(cpus=4.0), 'cpus is not')
        self.refused(lambda b: b.update(ram_mb=True), 'ram_mb is not')
        self.refused(lambda b: b.update(ram_mb=255), 'ram_mb is not')
        self.refused(lambda b: b.update(ram_mb=57344), 'ram_mb is not a whole number from 256 to 57343')	# 56 GiB: xnu.ko refuses it
        self.refused(lambda b: b.update(bootargs='a' * 769), 'bootargs is not a line of boot arguments of 768 characters at most')
        self.refused(lambda b: b.update(bootargs='a="b"'), 'bootargs is not a line')
        self.refused(lambda b: b.update(bootargs='a\nb'), 'bootargs is not a line')
        self.refused(lambda b: b.update(bootargs='a\\b'), 'bootargs is not a line')
        self.refused(lambda b: b.update(bootargs=None), 'bootargs is not a line')
        self.refused(lambda b: b.update(display=False), 'display is not an object')
        self.refused(lambda b: b.update(display={'width': 1280, 'height': 800}), 'display has no hz')
        self.refused(lambda b: b.update(display={'width': 1280, 'height': 800, 'hz': 10}), 'display.hz')
        self.refused(lambda b: b.update(display={'width': 0, 'height': 800, 'hz': 30}), 'display.width')
        self.refused(lambda b: b.update(display={'width': 1280, 'height': 800, 'hz': 30, 'depth': 32}), 'does not know: depth')

    def test_not_json_or_not_there(self):
        r = self.run_tool('{"schema_version": 1,')
        self.assertEqual((r.returncode, r.stdout), (1, b''))
        r = self.run_tool('[]')
        self.assertEqual(r.returncode, 1)
        self.assertIn(b'the bundle is not an object', r.stderr)
        r = self.run_tool(json.dumps(GOOD)[:-1] + ', "cpus": 8}')
        self.assertEqual(r.returncode, 1)
        self.assertIn(b'there twice', r.stderr)
        r = subprocess.run([sys.executable, TOOL, os.path.join(self.dir.name, 'none.json')], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertEqual((r.returncode, r.stdout), (1, b''))
        self.assertIn(b'none.json', r.stderr)


if __name__ == '__main__':
    unittest.main()
