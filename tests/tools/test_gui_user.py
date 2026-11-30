#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Tests for tools/hosted/gui-user.py (default automatic-login mode and --no-password prebuilt mode)."""
import hashlib
import os
import plistlib
import stat
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SCRIPT = os.path.join(REPO, 'tools', 'hosted', 'gui-user.py')
KC_KEY = bytes([0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F])


def load_plist(path):
    with open(path, 'rb') as f:
        return plistlib.load(f)


class TestGuiUser(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = os.path.join(self.tmp.name, 'data')
        self.sys = os.path.join(self.tmp.name, 'sys', 'System', 'Library')
        self.template = os.path.join(self.sys, 'User Template')
        os.makedirs(os.path.join(self.root, 'private', 'var', 'db', 'dslocal', 'nodes', 'Default', 'users'))
        os.makedirs(os.path.join(self.root, 'private', 'var', 'db', 'dslocal', 'nodes', 'Default', 'groups'))
        os.makedirs(os.path.join(self.root, 'Library', 'Preferences'))
        os.makedirs(os.path.join(self.template, 'Non_localized', 'Desktop'))
        os.makedirs(os.path.join(self.template, 'English.lproj', 'Documents'))
        os.makedirs(os.path.join(self.sys, 'CoreServices'))
        with open(os.path.join(self.sys, 'CoreServices', 'SystemVersion.plist'), 'wb') as f:
            plistlib.dump({'ProductVersion': '27.2', 'ProductBuildVersion': '26B123'}, f)
        # No-op chown in PATH so tests run without root.
        self.bin = os.path.join(self.tmp.name, 'bin')
        os.makedirs(self.bin)
        chown = os.path.join(self.bin, 'chown')
        with open(chown, 'w') as f:
            f.write('#!/bin/sh\nexit 0\n')
        os.chmod(chown, 0o755)
        self.env = dict(os.environ, PATH=self.bin + os.pathsep + os.environ.get('PATH', ''))

    def tearDown(self):
        self.tmp.cleanup()

    def run_script(self, *args):
        return subprocess.run([sys.executable, SCRIPT, *args], env=self.env, capture_output=True, text=True)

    def test_default_automatic_login(self):
        r = self.run_script(self.root, self.template)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('automatic login', r.stdout)

        u = load_plist(os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/xnu.plist'))
        self.assertEqual(u['name'], ['xnu'])
        self.assertEqual(u['uid'], ['501'])
        self.assertEqual(u['passwd'], ['********'])
        self.assertIn('ShadowHashData', u)
        sh = plistlib.loads(u['ShadowHashData'][0])['SALTED-SHA512-PBKDF2']
        want = hashlib.pbkdf2_hmac('sha512', b'xnulinux', sh['salt'], sh['iterations'], 128)
        self.assertEqual(sh['entropy'], want)

        for grp in ('admin', 'staff'):
            g = load_plist(os.path.join(self.root, f'private/var/db/dslocal/nodes/Default/groups/{grp}.plist'))
            self.assertIn('xnu', g['users'])
            self.assertIn(u['generateduid'][0], g['groupmembers'])

        kcp = os.path.join(self.root, 'private/etc/kcpassword')
        self.assertEqual(stat.S_IMODE(os.stat(kcp).st_mode), 0o600)
        with open(kcp, 'rb') as f:
            raw = f.read()
        self.assertEqual(len(raw) % 12, 0)
        dec = bytes(c ^ KC_KEY[i % len(KC_KEY)] for i, c in enumerate(raw))
        self.assertEqual(dec.split(b'\0', 1)[0], b'xnulinux')

        lw = load_plist(os.path.join(self.root, 'Library/Preferences/com.apple.loginwindow.plist'))
        self.assertEqual(lw['autoLoginUser'], 'xnu')
        self.assertEqual(lw['autoLoginUserUID'], 501)
        self.assertIs(lw['GuestEnabled'], False)

    def test_positional_args_compat(self):
        r = self.run_script(self.root, self.template, 'alice', 's3cr3t', '502')
        self.assertEqual(r.returncode, 0, r.stderr)
        u = load_plist(os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/alice.plist'))
        self.assertEqual(u['uid'], ['502'])
        lw = load_plist(os.path.join(self.root, 'Library/Preferences/com.apple.loginwindow.plist'))
        self.assertEqual(lw['autoLoginUser'], 'alice')
        self.assertEqual(lw['autoLoginUserUID'], 502)

    def test_no_password_mode(self):
        # Pre-seed stale kcpassword and autoLoginUser to verify --no-password strips both.
        os.makedirs(os.path.join(self.root, 'private/etc'), exist_ok=True)
        kcp = os.path.join(self.root, 'private/etc/kcpassword')
        with open(kcp, 'wb') as f:
            f.write(b'stale')
        lp = os.path.join(self.root, 'Library/Preferences/com.apple.loginwindow.plist')
        with open(lp, 'wb') as f:
            plistlib.dump({'autoLoginUser': 'old', 'autoLoginUserUID': 501, 'KeepKey': 1}, f)

        r = self.run_script('--no-password', self.root, self.template)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('no password', r.stdout)

        u = load_plist(os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/xnu.plist'))
        self.assertEqual(u['name'], ['xnu'])
        self.assertEqual(u['uid'], ['501'])
        self.assertEqual(u['passwd'], ['*'])
        self.assertNotIn('ShadowHashData', u)
        self.assertNotIn('authentication_authority', u)

        for grp in ('admin', 'staff'):
            g = load_plist(os.path.join(self.root, f'private/var/db/dslocal/nodes/Default/groups/{grp}.plist'))
            self.assertIn('xnu', g['users'])
            self.assertIn(u['generateduid'][0], g['groupmembers'])

        self.assertFalse(os.path.exists(kcp))
        lw = load_plist(lp)
        self.assertNotIn('autoLoginUser', lw)
        self.assertNotIn('autoLoginUserUID', lw)
        self.assertIs(lw['GuestEnabled'], False)
        self.assertEqual(lw['KeepKey'], 1)

        home = os.path.join(self.root, 'Users/xnu')
        self.assertTrue(os.path.isdir(os.path.join(home, 'Desktop')))
        self.assertTrue(os.path.isdir(os.path.join(home, 'Documents')))
        self.assertTrue(os.path.isfile(os.path.join(home, '.skipbuddy')))
        self.assertTrue(os.path.isfile(os.path.join(self.root, 'private/var/db/.AppleSetupDone')))
        ulw = load_plist(os.path.join(home, 'Library/Preferences/com.apple.loginwindow.plist'))
        self.assertIs(ulw['MiniBuddyLaunch'], False)
        gp = load_plist(os.path.join(home, 'Library/Preferences/.GlobalPreferences.plist'))
        self.assertIs(gp['WebKit2GPUProcessForDOMRendering'], True)
        sa = load_plist(os.path.join(home, 'Library/Preferences/com.apple.SetupAssistant.plist'))
        self.assertEqual(sa['PreviousSystemVersion'], '27.2')
        self.assertEqual(sa['PreviousBuildVersion'], '26B123')

    def test_no_password_rejects_password_arg(self):
        r = self.run_script('--no-password', self.root, self.template, 'xnu', 'secret')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('--no-password', r.stderr)

    def test_empty_password_rejected_without_no_password(self):
        r = self.run_script(self.root, self.template, 'xnu', '')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('empty', r.stderr)

    def test_no_password_rejects_uid_collision(self):
        p = os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/other.plist')
        with open(p, 'wb') as f:
            plistlib.dump({'name': ['other'], 'uid': ['501']}, f)
        r = self.run_script('--no-password', self.root, self.template)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('uid 501', r.stderr)

    def test_no_password_allows_disabled_root_without_shadowhash(self):
        root_p = os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/root.plist')
        with open(root_p, 'wb') as f:
            plistlib.dump({'name': ['root'], 'uid': ['0'], 'authentication_authority': [';DisabledUser;']}, f)
        r = self.run_script('--no-password', self.root, self.template)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_no_password_rejects_root_with_shadowhash(self):
        root_p = os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/root.plist')
        with open(root_p, 'wb') as f:
            plistlib.dump({'name': ['root'], 'uid': ['0'], 'ShadowHashData': [b'hash']}, f)
        r = self.run_script('--no-password', self.root, self.template)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('root', r.stderr)

    def test_no_password_rejects_stray_human_shadowhash(self):
        sys_p = os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/_daemon.plist')
        with open(sys_p, 'wb') as f:
            plistlib.dump({'name': ['_daemon'], 'uid': ['200']}, f)
        human_p = os.path.join(self.root, 'private/var/db/dslocal/nodes/Default/users/leftover.plist')
        with open(human_p, 'wb') as f:
            plistlib.dump({'name': ['leftover'], 'uid': ['502'], 'ShadowHashData': [b'x']}, f)
        r = self.run_script('--no-password', self.root, self.template)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('leftover', r.stderr)


if __name__ == '__main__':
    unittest.main()
