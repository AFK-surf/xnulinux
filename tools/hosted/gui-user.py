#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Make the hosted macOS's local user and automatic login, in a mounted system tree (run as root).

    gui-user.py [--no-password] ROOT TEMPLATE [NAME [PASSWORD [UID]]]

ROOT is where the user data lives: the whole system disk (HFS+) or a Mac's Data volume (APFS). TEMPLATE is the system's
"System/Library/User Template" (on APFS, from the System volume). Nothing comes from the host: one local administrator
(default xnu / xnulinux, uid 501) with the password as opendirectoryd keeps it (SALTED-SHA512-PBKDF2), member of admin and
staff, a home from the system's own template, automatic login (loginwindow's autoLoginUser plus /etc/kcpassword), and
Setup Assistant marked done for the system and the user.

With --no-password (for shared prebuilt golden disks), the account, group memberships, home template, Setup Assistant
cookies, loginwindow preferences and WebKit GPU-process preference are created without ShadowHashData, /etc/kcpassword or
autoLoginUser so the golden image holds no reusable password material.
"""
import argparse, hashlib, os, plistlib, subprocess, sys, uuid

ap = argparse.ArgumentParser(description='Create the hosted macOS local user in a mounted root.')
ap.add_argument('--no-password', action='store_true',
                help='omit ShadowHashData, /etc/kcpassword and autoLoginUser (for prebuilt golden disks)')
ap.add_argument('root')
ap.add_argument('template')
ap.add_argument('name', nargs='?', default='xnu')
ap.add_argument('password', nargs='?', default=None)
ap.add_argument('uid', nargs='?', type=int, default=501)
args = ap.parse_args()

if args.no_password and args.password:
    ap.error('--no-password cannot be combined with a password')
if not args.no_password and args.password == '':
    ap.error('password cannot be empty without --no-password')

root, template, name, uid = args.root, args.template, args.name, args.uid
pw = None if args.no_password else ('xnulinux' if args.password is None else args.password)
D = root + '/private/var/db/dslocal/nodes/Default'


def load_plist(path):
    with open(path, 'rb') as f:
        return plistlib.load(f)


def dump(path, value, mode=0o600):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        plistlib.dump(value, f, fmt=plistlib.FMT_BINARY)
    os.chmod(path, mode)


if pw is None:
    users_dir = D + '/users'
    if os.path.isdir(users_dir):
        for fn in sorted(os.listdir(users_dir)):
            if not fn.endswith('.plist'):
                continue
            existing = load_plist(os.path.join(users_dir, fn))
            uname = (existing.get('name') or [fn[:-6]])[0]
            if uname == name:
                continue
            uids = [int(x) for x in existing.get('uid', []) if str(x).isdigit()]
            if uid in uids:
                sys.exit('gui-user: --no-password refused: uid %d already held by %s' % (uid, uname))
            if any(existing.get('ShadowHashData') or ()):
                sys.exit('gui-user: --no-password refused: existing user %s has ShadowHashData' % uname)


guid = str(uuid.uuid5(uuid.NAMESPACE_DNS, 'xnulinux.user.' + name)).upper()
user = {
    'name': [name], 'uid': [str(uid)], 'gid': ['20'], 'home': ['/Users/' + name], 'shell': ['/bin/zsh'], 'realname': [name],
    'generateduid': [guid],
}
if pw is None:
    user['passwd'] = ['*']
else:
    salt, iters = os.urandom(32), 45000
    shadow = plistlib.dumps({'SALTED-SHA512-PBKDF2': {'entropy': hashlib.pbkdf2_hmac('sha512', pw.encode(), salt, iters, 128),
                                                      'iterations': iters, 'salt': salt}}, fmt=plistlib.FMT_BINARY)
    user.update({
        'passwd': ['********'],
        'authentication_authority': [';ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>'],
        'ShadowHashData': [shadow],
    })
dump(D + '/users/%s.plist' % name, user)


def member(group, gid, gguid):
    p = D + '/groups/%s.plist' % group
    g = load_plist(p) if os.path.exists(p) else {'name': [group], 'gid': [str(gid)], 'generateduid': [gguid]}
    g['users'] = sorted(set(g.get('users', [])) | {name})
    g['groupmembers'] = sorted(set(g.get('groupmembers', [])) | {guid})
    dump(p, g)


member('admin', 80, 'ABCDEFAB-CDEF-ABCD-EFAB-CDEF00000050')
member('staff', 20, 'ABCDEFAB-CDEF-ABCD-EFAB-CDEF00000014')
# automatic login: the user from loginwindow's preferences, the password from /etc/kcpassword (XORed with loginwindow's
# fixed key, padded with NULs to a multiple of 12 bytes). Omitted under --no-password.
kcp = root + '/private/etc/kcpassword'
lp = root + '/Library/Preferences/com.apple.loginwindow.plist'
lw = load_plist(lp) if os.path.exists(lp) else {}
if pw is None:
    if os.path.lexists(kcp):
        os.unlink(kcp)
    lw.pop('autoLoginUser', None)
    lw.pop('autoLoginUserUID', None)
    lw['GuestEnabled'] = False
else:
    key = bytes([0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F])
    b = pw.encode() + b'\0'
    b += b'\0' * (-len(b) % 12)
    os.makedirs(root + '/private/etc', exist_ok=True)
    with open(kcp, 'wb') as f:
        f.write(bytes(c ^ key[i % len(key)] for i, c in enumerate(b)))
    os.chmod(kcp, 0o600)
    lw.update({'autoLoginUser': name, 'autoLoginUserUID': uid, 'GuestEnabled': False})
dump(lp, lw, 0o644)
os.makedirs(root + '/private/var/db', exist_ok=True)
open(root + '/private/var/db/.AppleSetupDone', 'w').close()
# the home from the system's user template, the user's own Setup Assistant panes marked seen
home = root + '/Users/' + name
if not os.path.isdir(home):
    os.makedirs(home)
    for sub in ('Non_localized', 'English.lproj'):
        if os.path.isdir(os.path.join(template, sub)):
            subprocess.run(['cp', '-a', os.path.join(template, sub) + '/.', home + '/'], check=True)
os.makedirs(home + '/Library/Preferences', exist_ok=True)
seen = {k: True for k in ['DidSeeCloudSetup', 'DidSeePrivacy', 'DidSeeSiriSetup', 'DidSeeTouchIDSetup', 'DidSeeScreenTime',
        'DidSeeAppearanceSetup', 'DidSeeAccessibility', 'DidSeeActivationLock', 'DidSeeTermsOfAddress', 'DidSeeIntelligence',
        'DidSeeApplePaySetup', 'DidSeeAvatarSetup', 'DidSeeiCloudLoginForStorageServices', 'DidSeeSyncSetup',
        'DidSeeSyncSetup2', 'DidSeeTrueTonePrivacy', 'DidSeeWalletSetup', 'SkipFirstLoginOptimization']}
# Setup Assistant compares these with the running system: a version or build it has not seen yet (or none) starts
# MiniBuddy at login (the upgrade panes), and loginwindow holds the Dock and Finder until it ends. They are the system's own,
# from the System volume's SystemVersion.plist next to the template.
sv = load_plist(os.path.join(os.path.dirname(template.rstrip('/')), 'CoreServices', 'SystemVersion.plist'))
ver, build = sv['ProductVersion'], sv['ProductBuildVersion']
seen.update({k: ver for k in ['LastSeenCloudProductVersion', 'LastSeenDiagnosticsProductVersion', 'LastSeenSiriProductVersion',
             'LastSeenGlassTintUpsellProductVersion', 'LastSeenIntelligenceProductVersion', 'LastSeenSyncProductVersion',
             'LastSeeniCloudStorageServicesProductVersion', 'LastSeenAgeRangeSelectionProductVersion',
             'LastPreLoginTasksPerformedVersion', 'PreviousSystemVersion', 'InitialSetupProductVersion',
             'LastLaunchedMiniBuddyForStorageServicesVersion']})
seen.update({k: build for k in ['LastSeenBuddyBuildVersion', 'LastPreLoginTasksPerformedBuild', 'PreviousBuildVersion',
             'InitialSetupBuildVersion']})
seen.update({'MiniBuddyLaunchReason': 0, 'MiniBuddyShouldLaunchToResumeSetup': False, 'LastPrivacyBundleVersion': '2',
             'selectedFDEEscrowType': 'DeclinedFDE', 'InitialAccountOnMac': False})
dump(home + '/Library/Preferences/com.apple.SetupAssistant.plist', seen, 0o644)
# No MiniBuddy (the first-login Setup Assistant) for this user, set up already: an account made outside Setup Assistant
# gets MiniBuddyLaunch at its first login unless its loginwindow preferences say otherwise, and with it loginwindow stores
# a MiniBuddy keychain item through LocalAuthentication, which does not return here (the session never gets to the Dock).
lwp = home + '/Library/Preferences/com.apple.loginwindow.plist'
ulw = load_plist(lwp) if os.path.exists(lwp) else {}
ulw['MiniBuddyLaunch'] = False
dump(lwp, ulw, 0o600)
# ... and the skip-buddy cookie, which tells Setup Assistant's per-user agents the account needs no setup at all (UserAccountUpdater's
# MiniBuddy launcher otherwise writes MiniBuddyLaunch at the first login, over the value above).
open(home + '/.skipbuddy', 'w').close()
# WebKit draws pages in its GPU process (as on a Mac with Apple silicon) rather than in the web content process: it
# would not for the CPU Metal device, and the web content sandbox does not let that process make IOSurfaces.
gp = home + '/Library/Preferences/.GlobalPreferences.plist'
g = load_plist(gp) if os.path.exists(gp) else {}
g['WebKit2GPUProcessForDOMRendering'] = True
dump(gp, g, 0o600)
subprocess.run(['chown', '-R', '%d:20' % uid, home], check=True)
os.chmod(home, 0o755)
mode = 'no password' if pw is None else 'automatic login'
print('gui-user: %s (%d), admin, %s, home from the template' % (name, uid, mode))
