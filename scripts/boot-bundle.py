#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""A boot bundle's boot.json, checked and printed as the settings scripts/xnulinux-boot.sh --bundle boots with.

    boot-bundle.py BOOT.json | DIRECTORY (its boot.json)

boot.json says everything of a boot that belongs to the system being booted rather than to the host it runs on, so the
same bundle and disk boot alike on any host:

    {
      "schema_version": 1,
      "image": "xnu/kc.bin",                    the kernel collection, a name under the host's firmware path
      "trustcache": "xnu/trustcache.bin",       the static trust cache, likewise; null: none
      "root_uuid": "...", "boot_uuid": "...", "preboot_uuid": "...",    of the disk's volumes (xnu.ko's parameters)
      "cpus": 4,                                the hosted system's CPUs
      "ram_mb": 7900,                           and its memory
      "bootargs": "...",                        XNU's boot arguments
      "display": null,                          no display: the hosted system boots without a window server session
      "golden_verity": {"root_hash": "...", "salt": "...", "data_blocks": 16777216}     optional, see below
    }

    "display": {"width": 1280, "height": 800, "hz": 30}     a display of that size and refresh rate

golden_verity describes the dm-verity tree of the disk the bundle belongs to, for whoever sets that device up before
the boot. Nothing here uses it; its form is checked so that a bundle is right or wrong as a whole.

Any other member, a missing one or a value of the wrong form is an error: a bundle is what was measured, and is not
half understood. The output is one NAME=value line each, quoted for the shell.
"""
import json
import os
import re
import shlex
import sys

UUID = re.compile(r'[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\Z')
FIRMWARE = re.compile(r'[A-Za-z0-9_][A-Za-z0-9._-]*(/[A-Za-z0-9_][A-Za-z0-9._-]*)*\Z')	# no "..", no leading "/"
# a SHA-256 dm-verity tree's: the root hash is 32 bytes, the salt 1 to 32, both in lower-case hexadecimal
ROOT_HASH = re.compile(r'[0-9a-f]{64}\Z')
SALT = re.compile(r'([0-9a-f]{2}){1,32}\Z')
# what xnu.ko's parameter takes between its quotes: printable ASCII, and neither a quote nor a backslash
BOOTARGS = re.compile(r'[ !#-\[\]-~]*\Z')


def fail(what):
    sys.exit('boot.json: ' + what)


def integer(v, name, low, high):
    if type(v) is not int or not low <= v <= high:
        fail('%s is not a whole number from %d to %d' % (name, low, high))
    return v


def members(v, name, required, optional=()):
    if type(v) is not dict:
        fail('%s is not an object' % name)
    for k in v:
        if k not in required and k not in optional:
            fail('%s has a member this version does not know: %s' % (name, k))
    for k in required:
        if k not in v:
            fail('%s has no %s' % (name, k))


def settings(b):
    members(b, 'the bundle', ('schema_version', 'image', 'trustcache', 'root_uuid', 'boot_uuid', 'preboot_uuid', 'cpus', 'ram_mb',
                              'bootargs', 'display'), ('golden_verity',))
    if type(b['schema_version']) is not int or b['schema_version'] != 1:
        fail('schema_version is not 1')
    for k in ('image', 'trustcache'):
        if not (type(b[k]) is str and FIRMWARE.match(b[k]) and len(b[k]) < 200) and not (k == 'trustcache' and b[k] is None):
            fail('%s is not a name under the firmware path' % k)
    for k in ('root_uuid', 'boot_uuid', 'preboot_uuid'):
        if type(b[k]) is not str or not UUID.match(b[k]):
            fail('%s is not a UUID' % k)
    # XNU's command line is 1024 bytes with its end: 768 leaves room for droidvm-display-hz and for what xnu.ko adds
    if type(b['bootargs']) is not str or not BOOTARGS.match(b['bootargs']) or len(b['bootargs']) > 768:
        fail('bootargs is not a line of boot arguments of 768 characters at most')
    out = {'IMAGE': b['image'], 'TRUSTCACHE': b['trustcache'] or '', 'ROOT_UUID': b['root_uuid'], 'BOOT_UUID': b['boot_uuid'],
           'PREBOOT_UUID': b['preboot_uuid'], 'CPUS': str(integer(b['cpus'], 'cpus', 1, 32)),
           'RAM_MB': str(integer(b['ram_mb'], 'ram_mb', 256, 57343)), 'BOOTARGS': b['bootargs']}	# (xnu.ko takes less than 56 GiB)
    d = b['display']
    if d is None:
        out['FB_WIDTH'] = out['FB_HEIGHT'] = '0'
    else:
        members(d, 'display', ('width', 'height', 'hz'))
        out['FB_WIDTH'] = str(integer(d['width'], 'display.width', 320, 16384))
        out['FB_HEIGHT'] = str(integer(d['height'], 'display.height', 200, 16384))
        # XnuDisplay's boot argument (30 to 240)
        out['BOOTARGS'] = (out['BOOTARGS'] + ' droidvm-display-hz=%d' % integer(d['hz'], 'display.hz', 30, 240)).strip()
    if 'golden_verity' in b:
        g = b['golden_verity']
        members(g, 'golden_verity', ('root_hash', 'salt', 'data_blocks'))
        for k, form, what in (('root_hash', ROOT_HASH, '32 bytes'), ('salt', SALT, '1 to 32 bytes')):
            if type(g[k]) is not str or not form.match(g[k]):
                fail('golden_verity.%s is not %s in lower-case hexadecimal' % (k, what))
        integer(g['data_blocks'], 'golden_verity.data_blocks', 1, 16777216)	# of 4 KiB: 64 GiB at most
    return out


def main(path):
    if os.path.isdir(path):
        path = os.path.join(path, 'boot.json')
    try:
        with open(path, 'rb') as f:
            text = f.read().decode()

        def once(pairs):	# a member said twice is not what its author measured
            d = dict(pairs)
            if len(d) != len(pairs):
                fail('a member is there twice')
            return d
        bundle = json.loads(text, object_pairs_hook=once)
    except (OSError, ValueError) as e:
        sys.exit('%s: %s' % (path, e))
    for k, v in settings(bundle).items():
        print('%s=%s' % (k, shlex.quote(v)))


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__.strip().split('\n\n')[0])
    main(sys.argv[1])
