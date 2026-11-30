#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Deterministic unit tests for tools/puredarwin/mount_nfs.c: compiles it in host test mode
(-DMOUNT_NFS_TEST) with a stub mount() that dumps the raw NFS_ARGSVERSION_XDR (88) buffer,
then decodes and verifies every XDR field against XNU com.apple.filesystems.nfs expectations.

    python3 -m unittest tests/tools/test_mount_nfs.py -v
"""
import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SRC = REPO / 'tools' / 'puredarwin' / 'mount_nfs.c'

HARNESS = r'''
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <arpa/inet.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

static int stub_getaddrinfo(const char *host, const char *serv, const struct addrinfo *hints, struct addrinfo **res);
static void stub_freeaddrinfo(struct addrinfo *ai);
static char *stub_if_indextoname(unsigned int ifindex, char *ifname);

#define MOUNT_NFS_TEST 1
#define MOUNT_NFS_GETADDRINFO stub_getaddrinfo
#define MOUNT_NFS_FREEADDRINFO stub_freeaddrinfo
#define MOUNT_NFS_IF_INDEXTONAME stub_if_indextoname
#include "mount_nfs.c"

static int
stub_getaddrinfo(const char *host, const char *serv, const struct addrinfo *hints, struct addrinfo **res)
{
	if (strcmp(host, "dualstack.test") == 0) {
		struct addrinfo *a4 = calloc(1, sizeof(*a4));
		struct sockaddr_in *s4 = calloc(1, sizeof(*s4));
		struct addrinfo *a6 = calloc(1, sizeof(*a6));
		struct sockaddr_in6 *s6 = calloc(1, sizeof(*s6));
		s4->sin_family = AF_INET;
		inet_pton(AF_INET, "192.168.77.1", &s4->sin_addr);
		a4->ai_family = AF_INET;
		a4->ai_socktype = SOCK_STREAM;
		a4->ai_addrlen = sizeof(*s4);
		a4->ai_addr = (struct sockaddr *)s4;
		s6->sin6_family = AF_INET6;
		inet_pton(AF_INET6, "fd00::1", &s6->sin6_addr);
		a6->ai_family = AF_INET6;
		a6->ai_socktype = SOCK_STREAM;
		a6->ai_addrlen = sizeof(*s6);
		a6->ai_addr = (struct sockaddr *)s6;
		if (hints && hints->ai_family == AF_INET) {
			free(s6); free(a6);
			*res = a4;
		} else if (hints && hints->ai_family == AF_INET6) {
			free(s4); free(a4);
			*res = a6;
		} else {
			a4->ai_next = a6;
			*res = a4;
		}
		return 0;
	}
	if (strcmp(host, "linklocal-named.test") == 0 || strcmp(host, "linklocal-num.test") == 0) {
		if (hints && hints->ai_family == AF_INET)
			return EAI_NONAME;
		struct addrinfo *a6 = calloc(1, sizeof(*a6));
		struct sockaddr_in6 *s6 = calloc(1, sizeof(*s6));
		s6->sin6_family = AF_INET6;
		inet_pton(AF_INET6, "fe80::1", &s6->sin6_addr);
		s6->sin6_scope_id = strcmp(host, "linklocal-named.test") == 0 ? 7U : 42U;
		a6->ai_family = AF_INET6;
		a6->ai_socktype = SOCK_STREAM;
		a6->ai_addrlen = sizeof(*s6);
		a6->ai_addr = (struct sockaddr *)s6;
		*res = a6;
		return 0;
	}
	return getaddrinfo(host, serv, hints, res);
}

static void
stub_freeaddrinfo(struct addrinfo *ai)
{
	if (!ai)
		return;
	if ((ai->ai_family == AF_INET && ai->ai_addrlen == sizeof(struct sockaddr_in)) ||
	    (ai->ai_family == AF_INET6 && ai->ai_addrlen == sizeof(struct sockaddr_in6))) {
		/* Synthetic nodes carry ai_canonname == NULL and ai_protocol == 0 */
		if (ai->ai_protocol == 0 && ai->ai_canonname == NULL) {
			while (ai) {
				struct addrinfo *next = ai->ai_next;
				free(ai->ai_addr);
				free(ai);
				ai = next;
			}
			return;
		}
	}
	freeaddrinfo(ai);
}

static char *
stub_if_indextoname(unsigned int ifindex, char *ifname)
{
	if (ifindex == 7U) {
		memcpy(ifname, "en0", 4);
		return ifname;
	}
	if (ifindex == 42U)
		return NULL;
	return if_indextoname(ifindex, ifname);
}

static int
stub_mount(const char *type, const char *dir, int flags, void *data)
{
	const uint8_t *buf = (const uint8_t *)data;
	uint32_t ver = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
	    ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
	uint32_t len = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
	    ((uint32_t)buf[6] << 8) | (uint32_t)buf[7];
	const char *out = getenv("TEST_XDR_OUT");
	if (out) {
		FILE *f = fopen(out, "wb");
		if (!f)
			return -1;
		fwrite(buf, 1, len, f);
		fclose(f);
	}
	printf("TYPE=%s DIR=%s FLAGS=0x%x VER=%u LEN=%u\n", type, dir, (unsigned)flags, ver, len);
	return 0;
}

int
main(int argc, char **argv)
{
	return mount_nfs_run(argc, argv, stub_mount);
}
'''


class XdrReader:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def u32(self):
        v, = struct.unpack_from('>I', self.data, self.pos)
        self.pos += 4
        return v

    def bitmap(self):
        n = self.u32()
        return [self.u32() for _ in range(n)]

    def string(self):
        n = self.u32()
        s = self.data[self.pos:self.pos + n].decode()
        self.pos += n + ((4 - (n & 3)) & 3)
        return s

    @staticmethod
    def bit(words, b):
        return bool(words[b // 32] & (1 << (b % 32)))


def decode_mount_xdr(raw):
    r = XdrReader(raw)
    out = {'version': r.u32(), 'argslen': r.u32(), 'xdrver': r.u32()}
    mattrs = r.bitmap()
    out['mattrs'] = mattrs
    out['attrslen'] = r.u32()
    attrs_start = r.pos
    if r.bit(mattrs, 0):
        out['mflags_mask'] = r.bitmap()
        out['mflags'] = r.bitmap()
    if r.bit(mattrs, 1):
        out['nfs_version'] = r.u32()
    if r.bit(mattrs, 2):
        out['nfs_minor_version'] = r.u32()
    if r.bit(mattrs, 3):
        out['rsize'] = r.u32()
    if r.bit(mattrs, 4):
        out['wsize'] = r.u32()
    if r.bit(mattrs, 5):
        out['readdirsize'] = r.u32()
    if r.bit(mattrs, 6):
        out['readahead'] = r.u32()
    for bit, name in ((7, 'acregmin'), (8, 'acregmax'), (9, 'acdirmin'), (10, 'acdirmax')):
        if r.bit(mattrs, bit):
            out[name] = (r.u32(), r.u32())
    if r.bit(mattrs, 11):
        out['lock_mode'] = r.u32()
    if r.bit(mattrs, 12):
        n = r.u32()
        out['security'] = [r.u32() for _ in range(n)]
    if r.bit(mattrs, 13):
        out['maxgrouplist'] = r.u32()
    if r.bit(mattrs, 14):
        out['socket_type'] = r.string()
    if r.bit(mattrs, 15):
        out['nfs_port'] = r.u32()
    if r.bit(mattrs, 16):
        out['mount_port'] = r.u32()
    if r.bit(mattrs, 17):
        out['request_timeout'] = (r.u32(), r.u32())
    if r.bit(mattrs, 18):
        out['soft_retry_count'] = r.u32()
    if r.bit(mattrs, 19):
        out['dead_timeout'] = (r.u32(), r.u32())
    if r.bit(mattrs, 21):
        locs = []
        for _ in range(r.u32()):
            servers = []
            for _ in range(r.u32()):
                sname = r.string()
                addrs = [r.string() for _ in range(r.u32())]
                sinfo = r.u32()
                servers.append((sname, addrs, sinfo))
            comps = [r.string() for _ in range(r.u32())]
            finfo = r.u32()
            locs.append((servers, comps, finfo))
        out['fs_locations'] = locs
    if r.bit(mattrs, 22):
        out['mntflags'] = r.u32()
    if r.bit(mattrs, 23):
        out['mntfrom'] = r.string()
    out['consumed'] = r.pos
    out['attrs_consumed'] = r.pos - attrs_start
    return out


class MountNfsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cc = shutil.which('clang') or shutil.which('cc')
        if not cc:
            raise unittest.SkipTest('no C compiler found')
        harness = Path(cls.tmp.name) / 'harness.c'
        harness.write_text(HARNESS)
        cls.bin = Path(cls.tmp.name) / 'mount_nfs_test'
        subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                        f'-I{SRC.parent}', str(harness), '-o', str(cls.bin)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_cli(self, *args):
        xdr_path = Path(self.tmp.name) / 'out.xdr'
        if xdr_path.exists():
            xdr_path.unlink()
        env = dict(os.environ, TEST_XDR_OUT=str(xdr_path))
        res = subprocess.run([str(self.bin), *args], capture_output=True, text=True, env=env)
        raw = xdr_path.read_bytes() if xdr_path.exists() else None
        return res, raw

    def test_nfsv4_tcp_port(self):
        res, raw = self.run_cli('-o', 'vers=4.0,tcp,port=2049', '192.168.77.1:/workspace', '/workspace')
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn('TYPE=nfs DIR=/workspace FLAGS=0x0 VER=88', res.stdout)
        d = decode_mount_xdr(raw)
        self.assertEqual(d['version'], 88)
        self.assertEqual(d['argslen'], len(raw))
        self.assertEqual(d['consumed'], len(raw))
        self.assertEqual(d['attrslen'], d['attrs_consumed'])
        self.assertEqual(d['xdrver'], 0)
        self.assertEqual(d['nfs_version'], 4)
        self.assertEqual(d['nfs_minor_version'], 0)
        self.assertEqual(d['socket_type'], 'tcp')
        self.assertEqual(d['nfs_port'], 2049)
        self.assertEqual(d['fs_locations'], [([('192.168.77.1', ['192.168.77.1'], 0)], ['workspace'], 0)])
        self.assertEqual(d['mntflags'], 0)
        self.assertEqual(d['mntfrom'], '192.168.77.1:/workspace')

    def test_full_options_and_flags(self):
        # NFSv4 only accepts default / locks (lock_mode=0); XNU nfs_vfsops.c rejects both nolocks and locallocks on v4 with EINVAL.
        res, raw = self.run_cli(
            '-o', 'vers=4.0,tcp,port=12049,ro,nosuid,nodev,soft,intr,locks',
            '-o', 'rsize=65536,wsize=32768,timeo=65,retrans=3,sec=sys,actimeo=5',
            '192.168.77.1:/srv/work/sub', '/mnt/ws',
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        d = decode_mount_xdr(raw)
        self.assertEqual(d['consumed'], len(raw))
        self.assertEqual(d['attrslen'], d['attrs_consumed'])
        self.assertEqual(d['mntflags'], 0x1 | 0x8 | 0x10)
        self.assertEqual(d['mflags_mask'], [0x3])
        self.assertEqual(d['mflags'], [0x3])
        self.assertEqual(d['nfs_version'], 4)
        self.assertEqual(d['nfs_minor_version'], 0)
        self.assertEqual(d['rsize'], 65536)
        self.assertEqual(d['wsize'], 32768)
        self.assertEqual(d['acregmin'], (5, 0))
        self.assertEqual(d['acdirmax'], (5, 0))
        self.assertEqual(d['lock_mode'], 0)
        self.assertEqual(d['security'], [1])
        self.assertEqual(d['socket_type'], 'tcp')
        self.assertEqual(d['nfs_port'], 12049)
        self.assertEqual(d['request_timeout'], (6, 500000000))
        self.assertEqual(d['soft_retry_count'], 3)
        self.assertEqual(d['fs_locations'], [([('192.168.77.1', ['192.168.77.1'], 0)], ['srv', 'work', 'sub'], 0)])

    def test_nfsv3_udp_nolocks(self):
        res, raw = self.run_cli('-o', 'vers=3,udp,nolocks,mountport=20048', '192.168.77.1:/export', '/mnt/v3')
        self.assertEqual(res.returncode, 0, res.stderr)
        d = decode_mount_xdr(raw)
        self.assertEqual(d['consumed'], len(raw))
        self.assertEqual(d['nfs_version'], 3)
        self.assertNotIn('nfs_minor_version', d)
        self.assertEqual(d['lock_mode'], 1)
        self.assertEqual(d['socket_type'], 'udp')
        self.assertEqual(d['mount_port'], 20048)

        res2, raw2 = self.run_cli('-o', 'vers=3,tcp,locallocks', '192.168.77.1:/export', '/mnt/v3')
        self.assertEqual(res2.returncode, 0, res2.stderr)
        d2 = decode_mount_xdr(raw2)
        self.assertEqual(d2['nfs_version'], 3)
        self.assertEqual(d2['lock_mode'], 2)

    def test_ipv6_bracketed_root_export(self):
        res, raw = self.run_cli('-o', 'vers=4.0,tcp,port=2049', '[::1]:/', '/workspace')
        self.assertEqual(res.returncode, 0, res.stderr)
        d = decode_mount_xdr(raw)
        self.assertEqual(d['socket_type'], 'tcp')
        self.assertEqual(d['fs_locations'], [([('::1', ['::1'], 0)], [], 0)])

    def test_dual_stack_and_proto_filtering(self):
        # Generic -o tcp preserves "tcp" and keeps both IPv4 and IPv6 addresses for dual-stack hosts.
        res, raw = self.run_cli('-o', 'vers=4.0,tcp', 'dualstack.test:/work', '/workspace')
        self.assertEqual(res.returncode, 0, res.stderr)
        d = decode_mount_xdr(raw)
        self.assertEqual(d['socket_type'], 'tcp')
        self.assertEqual(d['fs_locations'], [([('dualstack.test', ['192.168.77.1', 'fd00::1'], 0)], ['work'], 0)])

        # Explicit proto=tcp4 / proto=tcp6 passes through verbatim and filters the matching address family.
        res4, raw4 = self.run_cli('-o', 'vers=4.0,proto=tcp4', 'dualstack.test:/work', '/workspace')
        self.assertEqual(res4.returncode, 0, res4.stderr)
        d4 = decode_mount_xdr(raw4)
        self.assertEqual(d4['socket_type'], 'tcp4')
        self.assertEqual(d4['fs_locations'], [([('dualstack.test', ['192.168.77.1'], 0)], ['work'], 0)])

        res6, raw6 = self.run_cli('-o', 'vers=4.0,proto=tcp6', 'dualstack.test:/work', '/workspace')
        self.assertEqual(res6.returncode, 0, res6.stderr)
        d6 = decode_mount_xdr(raw6)
        self.assertEqual(d6['socket_type'], 'tcp6')
        self.assertEqual(d6['fs_locations'], [([('dualstack.test', ['fd00::1'], 0)], ['work'], 0)])

    def test_ipv6_link_local_scope_id(self):
        res_named, raw_named = self.run_cli('-o', 'vers=4.0,tcp', 'linklocal-named.test:/work', '/workspace')
        self.assertEqual(res_named.returncode, 0, res_named.stderr)
        d_named = decode_mount_xdr(raw_named)
        self.assertEqual(d_named['socket_type'], 'tcp')
        self.assertEqual(d_named['fs_locations'],
                         [([('linklocal-named.test', ['fe80::1%en0'], 0)], ['work'], 0)])

        res_num, raw_num = self.run_cli('-o', 'vers=4.0,proto=tcp6', 'linklocal-num.test:/work', '/workspace')
        self.assertEqual(res_num.returncode, 0, res_num.stderr)
        d_num = decode_mount_xdr(raw_num)
        self.assertEqual(d_num['socket_type'], 'tcp6')
        self.assertEqual(d_num['fs_locations'],
                         [([('linklocal-num.test', ['fe80::1%42'], 0)], ['work'], 0)])

    def test_rejects_bad_inputs(self):
        for args, err in (
            (('-o', 'vers=4.2', '127.0.0.1:/x', '/mp'), 'unsupported NFS version'),
            (('-o', 'port=99999', '127.0.0.1:/x', '/mp'), 'invalid port'),
            (('-o', 'bogus', '127.0.0.1:/x', '/mp'), 'unsupported option'),
            (('-o', 'proto=tcp6', '127.0.0.1:/x', '/mp'), 'incompatible with proto'),
            (('-o', 'proto=tcp4', '[::1]:/x', '/mp'), 'incompatible with proto'),
            (('no-colon', '/mp'), 'invalid remote specification'),
            (('-o', 'vers=4.0'), 'usage:'),
        ):
            res, raw = self.run_cli(*args)
            self.assertNotEqual(res.returncode, 0, args)
            self.assertIsNone(raw)
            self.assertIn(err, res.stderr)


if __name__ == '__main__':
    unittest.main()
