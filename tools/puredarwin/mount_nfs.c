// SPDX-License-Identifier: GPL-2.0-only
// Minimal NFSv4.0/v3 mount_nfs for PureDarwin (arm64 Darwin, libSystem-only).
// Clean-room implementation written from scratch against the public XDR mount
// argument wire format (NFS_ARGSVERSION_XDR = 88, decoded by XNU nfs_vfsops.c);
// contains no code copied or derived from Apple's APSL mount_nfs userland source.
// Encodes NFS_ARGSVERSION_XDR (88) mount arguments and calls mount("nfs", dir, flags, buf).
//
// Builds in three modes:
//   1. Native macOS:               clang -arch arm64 -O2 mount_nfs.c -o mount_nfs
//   2. Cross-compiled on Linux:    clang --target=arm64-apple-macos15.0 -DMOUNT_NFS_CROSS_DARWIN ...
//   3. Host unit test harness:     clang -DMOUNT_NFS_TEST ...
#if !defined(MOUNT_NFS_CROSS_DARWIN) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef MOUNT_NFS_CROSS_DARWIN
// Arm64 Darwin libSystem.B.dylib ABI declarations (verified against macOS 27.2 SDK).
typedef struct __sFILE FILE;
extern FILE *__stderrp;
#define stderr __stderrp

extern int *__error(void);
#define errno (*__error())

#define AF_INET      2
#define AF_INET6     30
#define SOCK_STREAM  1
#define IPPROTO_TCP  6

#define MNT_RDONLY       0x00000001
#define MNT_SYNCHRONOUS  0x00000002
#define MNT_NOEXEC       0x00000004
#define MNT_NOSUID       0x00000008
#define MNT_NODEV        0x00000010
#define MNT_ASYNC        0x00000040
#define MNT_UPDATE       0x00010000
#define MNT_DONTBROWSE   0x00100000
#define MNT_NOATIME      0x10000000

struct sockaddr {
	uint8_t sa_len;
	uint8_t sa_family;
	char sa_data[14];
};

struct in_addr {
	uint32_t s_addr;
};

struct sockaddr_in {
	uint8_t sin_len;
	uint8_t sin_family;
	uint16_t sin_port;
	struct in_addr sin_addr;
	char sin_zero[8];
};

struct in6_addr {
	uint8_t s6_addr[16];
};

struct sockaddr_in6 {
	uint8_t sin6_len;
	uint8_t sin6_family;
	uint16_t sin6_port;
	uint32_t sin6_flowinfo;
	struct in6_addr sin6_addr;
	uint32_t sin6_scope_id;
};

struct addrinfo {
	int ai_flags;
	int ai_family;
	int ai_socktype;
	int ai_protocol;
	uint32_t ai_addrlen;
	char *ai_canonname;
	struct sockaddr *ai_addr;
	struct addrinfo *ai_next;
};

#define IF_NAMESIZE  16

extern int fprintf(FILE *stream, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
extern void *realloc(void *ptr, size_t size);
extern void free(void *ptr);
extern int strcmp(const char *a, const char *b);
extern int strncmp(const char *a, const char *b, size_t n);
extern size_t strlen(const char *s);
extern char *strchr(const char *s, int c);
extern long strtol(const char *nptr, char **endptr, int base);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern char *strerror(int errnum);
extern char *if_indextoname(unsigned int ifindex, char *ifname);
extern int inet_pton(int af, const char *src, void *dst);
extern const char *inet_ntop(int af, const void *src, char *dst, uint32_t size);
extern int getaddrinfo(const char *host, const char *serv, const struct addrinfo *hints, struct addrinfo **res);
extern void freeaddrinfo(struct addrinfo *ai);
extern const char *gai_strerror(int ecode);
extern int mount(const char *type, const char *dir, int flags, void *data);
#else
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#ifdef __APPLE__
#include <sys/mount.h>
#else
// Darwin VFS MNT_* constants for host unit tests on Linux.
#define MNT_RDONLY       0x00000001
#define MNT_SYNCHRONOUS  0x00000002
#define MNT_NOEXEC       0x00000004
#define MNT_NOSUID       0x00000008
#define MNT_NODEV        0x00000010
#define MNT_ASYNC        0x00000040
#define MNT_UPDATE       0x00010000
#define MNT_DONTBROWSE   0x00100000
#define MNT_NOATIME      0x10000000
#endif
#endif

// XNU bsd/nfs/nfs.h XDR mount argument constants.
#define NFS_ARGSVERSION_XDR            88U
#define NFS_XDRARGS_VERSION_0          0U
#define NFS_MATTR_BITMAP_LEN           2U
#define NFS_MFLAG_BITMAP_LEN           1U

#define NFS_MATTR_FLAGS                0U
#define NFS_MATTR_NFS_VERSION          1U
#define NFS_MATTR_NFS_MINOR_VERSION    2U
#define NFS_MATTR_READ_SIZE            3U
#define NFS_MATTR_WRITE_SIZE           4U
#define NFS_MATTR_READDIR_SIZE         5U
#define NFS_MATTR_READAHEAD            6U
#define NFS_MATTR_ATTRCACHE_REG_MIN    7U
#define NFS_MATTR_ATTRCACHE_REG_MAX    8U
#define NFS_MATTR_ATTRCACHE_DIR_MIN    9U
#define NFS_MATTR_ATTRCACHE_DIR_MAX    10U
#define NFS_MATTR_LOCK_MODE            11U
#define NFS_MATTR_SECURITY             12U
#define NFS_MATTR_MAX_GROUP_LIST       13U
#define NFS_MATTR_SOCKET_TYPE          14U
#define NFS_MATTR_NFS_PORT             15U
#define NFS_MATTR_MOUNT_PORT           16U
#define NFS_MATTR_REQUEST_TIMEOUT      17U
#define NFS_MATTR_SOFT_RETRY_COUNT     18U
#define NFS_MATTR_DEAD_TIMEOUT         19U
#define NFS_MATTR_FS_LOCATIONS         21U
#define NFS_MATTR_MNTFLAGS             22U
#define NFS_MATTR_MNTFROM              23U

#define NFS_MFLAG_SOFT                 0U
#define NFS_MFLAG_INTR                 1U
#define NFS_MFLAG_RESVPORT             2U
#define NFS_MFLAG_NOCONNECT            3U
#define NFS_MFLAG_DUMBTIMER            4U
#define NFS_MFLAG_CALLUMNT             5U
#define NFS_MFLAG_RDIRPLUS             6U
#define NFS_MFLAG_NONEGNAMECACHE       7U
#define NFS_MFLAG_MUTEJUKEBOX          8U
#define NFS_MFLAG_NOCALLBACK           10U
#define NFS_MFLAG_NAMEDATTR            11U
#define NFS_MFLAG_NOACL                12U
#define NFS_MFLAG_NFC                  14U
#define NFS_MFLAG_NOQUOTA              15U
#define NFS_MFLAG_MNTUDP               16U

#define NFS_LOCK_MODE_ENABLED          0U
#define NFS_LOCK_MODE_DISABLED         1U
#define NFS_LOCK_MODE_LOCAL            2U

#define RPCAUTH_NONE                   0U
#define RPCAUTH_SYS                    1U

#define BITMAP_SET(b, bit)   ((b)[(bit) / 32U] |= (1U << ((bit) % 32U)))
#define BITMAP_CLR(b, bit)   ((b)[(bit) / 32U] &= ~(1U << ((bit) % 32U)))
#define BITMAP_ISSET(b, bit) (((b)[(bit) / 32U] & (1U << ((bit) % 32U))) != 0U)

#define MAX_ADDRS 16

struct nfs_opts {
	uint32_t mattrs[NFS_MATTR_BITMAP_LEN];
	uint32_t mflags_mask[NFS_MFLAG_BITMAP_LEN];
	uint32_t mflags[NFS_MFLAG_BITMAP_LEN];
	uint32_t mntflags;
	uint32_t nfs_version;
	uint32_t nfs_minor_version;
	uint32_t rsize;
	uint32_t wsize;
	uint32_t readdirsize;
	uint32_t readahead;
	uint32_t acregmin;
	uint32_t acregmax;
	uint32_t acdirmin;
	uint32_t acdirmax;
	uint32_t lockmode;
	uint32_t sec_flavor;
	uint32_t maxgrouplist;
	const char *proto; // "tcp", "udp", "tcp4", "tcp6", "udp4", "udp6", or NULL
	uint32_t nfs_port;
	uint32_t mount_port;
	uint32_t timeo_tenths;
	uint32_t retrans;
	uint32_t dead_timeout;
};

struct xdr_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
	bool err;
};

static void
xb_reserve(struct xdr_buf *xb, size_t need)
{
	if (xb->err)
		return;
	if (xb->len + need <= xb->cap)
		return;
	size_t ncap = xb->cap ? xb->cap * 2 : 512;
	while (ncap < xb->len + need)
		ncap *= 2;
	uint8_t *p = realloc(xb->data, ncap);
	if (!p) {
		xb->err = true;
		return;
	}
	xb->data = p;
	xb->cap = ncap;
}

static void
xb_put32_at(struct xdr_buf *xb, size_t off, uint32_t v)
{
	if (xb->err || off + 4 > xb->len) {
		xb->err = true;
		return;
	}
	xb->data[off + 0] = (uint8_t)(v >> 24);
	xb->data[off + 1] = (uint8_t)(v >> 16);
	xb->data[off + 2] = (uint8_t)(v >> 8);
	xb->data[off + 3] = (uint8_t)(v);
}

static void
xb_put32(struct xdr_buf *xb, uint32_t v)
{
	xb_reserve(xb, 4);
	if (xb->err)
		return;
	size_t off = xb->len;
	xb->len += 4;
	xb_put32_at(xb, off, v);
}

static void
xb_put_bitmap(struct xdr_buf *xb, const uint32_t *words, uint32_t nwords)
{
	xb_put32(xb, nwords);
	for (uint32_t i = 0; i < nwords; i++)
		xb_put32(xb, words[i]);
}

static void
xb_put_string_n(struct xdr_buf *xb, const char *s, size_t n)
{
	size_t pad = (4 - (n & 3U)) & 3U;
	xb_put32(xb, (uint32_t)n);
	xb_reserve(xb, n + pad);
	if (xb->err)
		return;
	if (n > 0)
		memcpy(xb->data + xb->len, s, n);
	if (pad > 0)
		memset(xb->data + xb->len + n, 0, pad);
	xb->len += n + pad;
}

static void
xb_put_string(struct xdr_buf *xb, const char *s)
{
	xb_put_string_n(xb, s, strlen(s));
}

static void
set_mflag(struct nfs_opts *o, uint32_t bit, bool on)
{
	BITMAP_SET(o->mflags_mask, bit);
	if (on)
		BITMAP_SET(o->mflags, bit);
	else
		BITMAP_CLR(o->mflags, bit);
}

static bool
parse_u32(const char *s, uint32_t minv, uint32_t maxv, uint32_t *out)
{
	if (!s || !*s || s[0] == '-' || s[0] == '+')
		return false;
	char *end = NULL;
	errno = 0;
	long v = strtol(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v < 0)
		return false;
	if ((unsigned long)v < minv || (unsigned long)v > maxv)
		return false;
	*out = (uint32_t)v;
	return true;
}

static bool
parse_vers(struct nfs_opts *o, const char *val)
{
	if (strcmp(val, "4") == 0 || strcmp(val, "4.0") == 0) {
		o->nfs_version = 4;
		o->nfs_minor_version = 0;
		BITMAP_SET(o->mattrs, NFS_MATTR_NFS_VERSION);
		BITMAP_SET(o->mattrs, NFS_MATTR_NFS_MINOR_VERSION);
		return true;
	}
	if (strcmp(val, "3") == 0) {
		o->nfs_version = 3;
		BITMAP_SET(o->mattrs, NFS_MATTR_NFS_VERSION);
		BITMAP_CLR(o->mattrs, NFS_MATTR_NFS_MINOR_VERSION);
		return true;
	}
	return false;
}

static int
parse_one_option(struct nfs_opts *o, const char *opt)
{
	if (!*opt)
		return 0;

	const char *eq = strchr(opt, '=');
	uint32_t u = 0;

	if (!eq) {
		if (strcmp(opt, "ro") == 0 || strcmp(opt, "rdonly") == 0) {
			o->mntflags |= MNT_RDONLY;
		} else if (strcmp(opt, "rw") == 0) {
			o->mntflags &= ~(uint32_t)MNT_RDONLY;
		} else if (strcmp(opt, "nosuid") == 0) {
			o->mntflags |= MNT_NOSUID;
		} else if (strcmp(opt, "nodev") == 0) {
			o->mntflags |= MNT_NODEV;
		} else if (strcmp(opt, "noexec") == 0) {
			o->mntflags |= MNT_NOEXEC;
		} else if (strcmp(opt, "sync") == 0 || strcmp(opt, "synchronous") == 0) {
			o->mntflags |= MNT_SYNCHRONOUS;
		} else if (strcmp(opt, "async") == 0) {
			o->mntflags |= MNT_ASYNC;
		} else if (strcmp(opt, "nobrowse") == 0) {
			o->mntflags |= MNT_DONTBROWSE;
		} else if (strcmp(opt, "noatime") == 0) {
			o->mntflags |= MNT_NOATIME;
		} else if (strcmp(opt, "update") == 0) {
			o->mntflags |= MNT_UPDATE;
		} else if (strcmp(opt, "nfsv4") == 0) {
			parse_vers(o, "4.0");
		} else if (strcmp(opt, "nfsv3") == 0) {
			parse_vers(o, "3");
		} else if (strcmp(opt, "tcp") == 0) {
			o->proto = "tcp";
			BITMAP_SET(o->mattrs, NFS_MATTR_SOCKET_TYPE);
		} else if (strcmp(opt, "udp") == 0) {
			o->proto = "udp";
			BITMAP_SET(o->mattrs, NFS_MATTR_SOCKET_TYPE);
		} else if (strcmp(opt, "soft") == 0) {
			set_mflag(o, NFS_MFLAG_SOFT, true);
		} else if (strcmp(opt, "hard") == 0) {
			set_mflag(o, NFS_MFLAG_SOFT, false);
		} else if (strcmp(opt, "intr") == 0) {
			set_mflag(o, NFS_MFLAG_INTR, true);
		} else if (strcmp(opt, "nointr") == 0) {
			set_mflag(o, NFS_MFLAG_INTR, false);
		} else if (strcmp(opt, "resvport") == 0) {
			set_mflag(o, NFS_MFLAG_RESVPORT, true);
		} else if (strcmp(opt, "noresvport") == 0) {
			set_mflag(o, NFS_MFLAG_RESVPORT, false);
		} else if (strcmp(opt, "nocallback") == 0) {
			set_mflag(o, NFS_MFLAG_NOCALLBACK, true);
		} else if (strcmp(opt, "namedattr") == 0) {
			set_mflag(o, NFS_MFLAG_NAMEDATTR, true);
		} else if (strcmp(opt, "nonamedattr") == 0) {
			set_mflag(o, NFS_MFLAG_NAMEDATTR, false);
		} else if (strcmp(opt, "noacl") == 0) {
			set_mflag(o, NFS_MFLAG_NOACL, true);
		} else if (strcmp(opt, "nfc") == 0) {
			set_mflag(o, NFS_MFLAG_NFC, true);
		} else if (strcmp(opt, "rdirplus") == 0) {
			set_mflag(o, NFS_MFLAG_RDIRPLUS, true);
		} else if (strcmp(opt, "nonegnamecache") == 0) {
			set_mflag(o, NFS_MFLAG_NONEGNAMECACHE, true);
		} else if (strcmp(opt, "mutejukebox") == 0) {
			set_mflag(o, NFS_MFLAG_MUTEJUKEBOX, true);
		} else if (strcmp(opt, "noquota") == 0) {
			set_mflag(o, NFS_MFLAG_NOQUOTA, true);
		} else if (strcmp(opt, "nolocks") == 0 || strcmp(opt, "nolock") == 0) {
			o->lockmode = NFS_LOCK_MODE_DISABLED;
			BITMAP_SET(o->mattrs, NFS_MATTR_LOCK_MODE);
		} else if (strcmp(opt, "locallocks") == 0) {
			o->lockmode = NFS_LOCK_MODE_LOCAL;
			BITMAP_SET(o->mattrs, NFS_MATTR_LOCK_MODE);
		} else if (strcmp(opt, "locks") == 0 || strcmp(opt, "lock") == 0) {
			o->lockmode = NFS_LOCK_MODE_ENABLED;
			BITMAP_SET(o->mattrs, NFS_MATTR_LOCK_MODE);
		} else if (strcmp(opt, "noac") == 0) {
			o->acregmin = o->acregmax = o->acdirmin = o->acdirmax = 0;
			BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MIN);
			BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MAX);
			BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MIN);
			BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MAX);
		} else {
			fprintf(stderr, "mount_nfs: unsupported option '%s'\n", opt);
			return -1;
		}
		return 0;
	}

	size_t klen = (size_t)(eq - opt);
	const char *val = eq + 1;

	if ((klen == 4 && strncmp(opt, "vers", 4) == 0) ||
	    (klen == 7 && strncmp(opt, "nfsvers", 7) == 0)) {
		if (!parse_vers(o, val)) {
			fprintf(stderr, "mount_nfs: unsupported NFS version '%s' (expected 4.0, 4, or 3)\n", val);
			return -1;
		}
	} else if (klen == 5 && strncmp(opt, "proto", 5) == 0) {
		if (strcmp(val, "tcp") == 0) {
			o->proto = "tcp";
		} else if (strcmp(val, "tcp4") == 0) {
			o->proto = "tcp4";
		} else if (strcmp(val, "tcp6") == 0) {
			o->proto = "tcp6";
		} else if (strcmp(val, "udp") == 0) {
			o->proto = "udp";
		} else if (strcmp(val, "udp4") == 0) {
			o->proto = "udp4";
		} else if (strcmp(val, "udp6") == 0) {
			o->proto = "udp6";
		} else {
			fprintf(stderr, "mount_nfs: unsupported protocol '%s'\n", val);
			return -1;
		}
		BITMAP_SET(o->mattrs, NFS_MATTR_SOCKET_TYPE);
	} else if (klen == 4 && strncmp(opt, "port", 4) == 0) {
		if (!parse_u32(val, 1, 65535, &u)) {
			fprintf(stderr, "mount_nfs: invalid port '%s'\n", val);
			return -1;
		}
		o->nfs_port = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_NFS_PORT);
	} else if (klen == 9 && strncmp(opt, "mountport", 9) == 0) {
		if (!parse_u32(val, 1, 65535, &u)) {
			fprintf(stderr, "mount_nfs: invalid mountport '%s'\n", val);
			return -1;
		}
		o->mount_port = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_MOUNT_PORT);
	} else if (klen == 5 && strncmp(opt, "rsize", 5) == 0) {
		if (!parse_u32(val, 512, 16777216, &u)) {
			fprintf(stderr, "mount_nfs: invalid rsize '%s'\n", val);
			return -1;
		}
		o->rsize = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_READ_SIZE);
	} else if (klen == 5 && strncmp(opt, "wsize", 5) == 0) {
		if (!parse_u32(val, 512, 16777216, &u)) {
			fprintf(stderr, "mount_nfs: invalid wsize '%s'\n", val);
			return -1;
		}
		o->wsize = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_WRITE_SIZE);
	} else if (klen == 11 && strncmp(opt, "readdirsize", 11) == 0) {
		if (!parse_u32(val, 512, 16777216, &u)) {
			fprintf(stderr, "mount_nfs: invalid readdirsize '%s'\n", val);
			return -1;
		}
		o->readdirsize = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_READDIR_SIZE);
	} else if (klen == 9 && strncmp(opt, "readahead", 9) == 0) {
		if (!parse_u32(val, 0, 128, &u)) {
			fprintf(stderr, "mount_nfs: invalid readahead '%s'\n", val);
			return -1;
		}
		o->readahead = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_READAHEAD);
	} else if (klen == 5 && strncmp(opt, "timeo", 5) == 0) {
		if (!parse_u32(val, 1, 60000, &u)) {
			fprintf(stderr, "mount_nfs: invalid timeo '%s'\n", val);
			return -1;
		}
		o->timeo_tenths = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_REQUEST_TIMEOUT);
	} else if (klen == 7 && strncmp(opt, "retrans", 7) == 0) {
		if (!parse_u32(val, 0, 1000, &u)) {
			fprintf(stderr, "mount_nfs: invalid retrans '%s'\n", val);
			return -1;
		}
		o->retrans = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_SOFT_RETRY_COUNT);
	} else if (klen == 11 && strncmp(opt, "deadtimeout", 11) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid deadtimeout '%s'\n", val);
			return -1;
		}
		o->dead_timeout = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_DEAD_TIMEOUT);
	} else if (klen == 9 && strncmp(opt, "maxgroups", 9) == 0) {
		if (!parse_u32(val, 1, 64, &u)) {
			fprintf(stderr, "mount_nfs: invalid maxgroups '%s'\n", val);
			return -1;
		}
		o->maxgrouplist = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_MAX_GROUP_LIST);
	} else if (klen == 8 && strncmp(opt, "acregmin", 8) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid acregmin '%s'\n", val);
			return -1;
		}
		o->acregmin = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MIN);
	} else if (klen == 8 && strncmp(opt, "acregmax", 8) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid acregmax '%s'\n", val);
			return -1;
		}
		o->acregmax = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MAX);
	} else if (klen == 8 && strncmp(opt, "acdirmin", 8) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid acdirmin '%s'\n", val);
			return -1;
		}
		o->acdirmin = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MIN);
	} else if (klen == 8 && strncmp(opt, "acdirmax", 8) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid acdirmax '%s'\n", val);
			return -1;
		}
		o->acdirmax = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MAX);
	} else if (klen == 7 && strncmp(opt, "actimeo", 7) == 0) {
		if (!parse_u32(val, 0, 86400, &u)) {
			fprintf(stderr, "mount_nfs: invalid actimeo '%s'\n", val);
			return -1;
		}
		o->acregmin = o->acregmax = o->acdirmin = o->acdirmax = u;
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MIN);
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_REG_MAX);
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MIN);
		BITMAP_SET(o->mattrs, NFS_MATTR_ATTRCACHE_DIR_MAX);
	} else if (klen == 3 && strncmp(opt, "sec", 3) == 0) {
		if (strcmp(val, "sys") == 0) {
			o->sec_flavor = RPCAUTH_SYS;
		} else if (strcmp(val, "none") == 0) {
			o->sec_flavor = RPCAUTH_NONE;
		} else {
			fprintf(stderr, "mount_nfs: unsupported security flavor '%s'\n", val);
			return -1;
		}
		BITMAP_SET(o->mattrs, NFS_MATTR_SECURITY);
	} else {
		fprintf(stderr, "mount_nfs: unsupported option '%s'\n", opt);
		return -1;
	}
	return 0;
}

static int
parse_options(struct nfs_opts *o, const char *list)
{
	char buf[1024];
	size_t len = strlen(list);
	if (len >= sizeof(buf)) {
		fprintf(stderr, "mount_nfs: options string too long\n");
		return -1;
	}
	memcpy(buf, list, len + 1);
	char *p = buf;
	while (p) {
		char *comma = strchr(p, ',');
		if (comma)
			*comma = '\0';
		if (parse_one_option(o, p) != 0)
			return -1;
		p = comma ? comma + 1 : NULL;
	}
	return 0;
}

static int
split_spec(const char *spec, char *host, size_t host_sz, char *rpath, size_t rpath_sz)
{
	const char *colon = NULL;
	size_t hlen = 0;
	const char *hstart = spec;

	if (spec[0] == '[') {
		const char *rb = strchr(spec + 1, ']');
		if (!rb || rb[1] != ':')
			return -1;
		hstart = spec + 1;
		hlen = (size_t)(rb - hstart);
		colon = rb + 1;
	} else {
		colon = strchr(spec, ':');
		if (!colon)
			return -1;
		hlen = (size_t)(colon - spec);
	}
	const char *path = colon + 1;
	size_t plen = strlen(path);
	if (hlen == 0 || hlen >= host_sz || plen == 0 || plen >= rpath_sz)
		return -1;
	memcpy(host, hstart, hlen);
	host[hlen] = '\0';
	memcpy(rpath, path, plen + 1);
	return 0;
}

#ifndef MOUNT_NFS_GETADDRINFO
#define MOUNT_NFS_GETADDRINFO getaddrinfo
#endif
#ifndef MOUNT_NFS_FREEADDRINFO
#define MOUNT_NFS_FREEADDRINFO freeaddrinfo
#endif
#ifndef MOUNT_NFS_IF_INDEXTONAME
#define MOUNT_NFS_IF_INDEXTONAME if_indextoname
#endif

static int
proto_family(const char *proto)
{
	if (!proto)
		return 0;
	if (strcmp(proto, "tcp4") == 0 || strcmp(proto, "udp4") == 0)
		return AF_INET;
	if (strcmp(proto, "tcp6") == 0 || strcmp(proto, "udp6") == 0)
		return AF_INET6;
	return 0;
}

static bool
append_scope(char *dst, size_t dst_sz, uint32_t scope_id)
{
	char ifname[IF_NAMESIZE];
	char numbuf[16];
	const char *scope = MOUNT_NFS_IF_INDEXTONAME(scope_id, ifname);
	if (!scope) {
		char tmp[16];
		size_t n = 0;
		uint32_t v = scope_id;
		do {
			tmp[n++] = (char)('0' + (v % 10U));
			v /= 10U;
		} while (v != 0 && n < sizeof(tmp));
		for (size_t i = 0; i < n; i++)
			numbuf[i] = tmp[n - 1 - i];
		numbuf[n] = '\0';
		scope = numbuf;
	}
	size_t base_len = strlen(dst);
	size_t scope_len = strlen(scope);
	if (base_len + 1 + scope_len + 1 > dst_sz)
		return false;
	dst[base_len] = '%';
	memcpy(dst + base_len + 1, scope, scope_len + 1);
	return true;
}

static int
resolve_host(const char *host, const char *proto, char addrs[MAX_ADDRS][72])
{
	int want_af = proto_family(proto);
	uint8_t raw[16];
	if (inet_pton(AF_INET, host, raw) == 1) {
		if (want_af == AF_INET6) {
			fprintf(stderr, "mount_nfs: IPv4 address '%s' is incompatible with proto '%s'\n", host, proto);
			return -1;
		}
		if (!inet_ntop(AF_INET, raw, addrs[0], 72))
			return -1;
		return 1;
	}
	if (inet_pton(AF_INET6, host, raw) == 1) {
		if (want_af == AF_INET) {
			fprintf(stderr, "mount_nfs: IPv6 address '%s' is incompatible with proto '%s'\n", host, proto);
			return -1;
		}
		if (!inet_ntop(AF_INET6, raw, addrs[0], 72))
			return -1;
		return 1;
	}

	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = want_af;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *res = NULL;
	int rc = MOUNT_NFS_GETADDRINFO(host, NULL, &hints, &res);
	if (rc != 0 || !res) {
		fprintf(stderr, "mount_nfs: cannot resolve '%s': %s\n", host, gai_strerror(rc));
		return -1;
	}
	int count = 0;
	for (struct addrinfo *ai = res; ai && count < MAX_ADDRS; ai = ai->ai_next) {
		if (want_af != 0 && ai->ai_family != want_af)
			continue;
		if (ai->ai_family == AF_INET) {
			const struct sockaddr_in *sin = (const struct sockaddr_in *)ai->ai_addr;
			if (!inet_ntop(AF_INET, &sin->sin_addr, addrs[count], 72))
				continue;
		} else if (ai->ai_family == AF_INET6) {
			const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)ai->ai_addr;
			if (!inet_ntop(AF_INET6, &sin6->sin6_addr, addrs[count], 72))
				continue;
			if (sin6->sin6_scope_id != 0 && !append_scope(addrs[count], 72, sin6->sin6_scope_id))
				continue;
		} else {
			continue;
		}
		bool dup = false;
		for (int j = 0; j < count; j++) {
			if (strcmp(addrs[j], addrs[count]) == 0) {
				dup = true;
				break;
			}
		}
		if (dup)
			continue;
		count++;
	}
	MOUNT_NFS_FREEADDRINFO(res);
	if (count == 0) {
		fprintf(stderr, "mount_nfs: no usable addresses for '%s'\n", host);
		return -1;
	}
	return count;
}

static int
assemble_xdr(const struct nfs_opts *o, const char *spec, const char *host, const char *rpath,
    char addrs[MAX_ADDRS][72], int naddrs, struct xdr_buf *xb)
{
	uint32_t mattrs[NFS_MATTR_BITMAP_LEN];
	memcpy(mattrs, o->mattrs, sizeof(mattrs));

	BITMAP_SET(mattrs, NFS_MATTR_FS_LOCATIONS);
	BITMAP_SET(mattrs, NFS_MATTR_MNTFLAGS);
	BITMAP_SET(mattrs, NFS_MATTR_MNTFROM);
	for (uint32_t i = 0; i < NFS_MFLAG_BITMAP_LEN; i++) {
		if (o->mflags_mask[i]) {
			BITMAP_SET(mattrs, NFS_MATTR_FLAGS);
			break;
		}
	}

	memset(xb, 0, sizeof(*xb));
	xb_put32(xb, NFS_ARGSVERSION_XDR);
	size_t argslen_off = xb->len;
	xb_put32(xb, 0); // patched with total buffer length
	xb_put32(xb, NFS_XDRARGS_VERSION_0);
	xb_put_bitmap(xb, mattrs, NFS_MATTR_BITMAP_LEN);
	size_t attrslen_off = xb->len;
	xb_put32(xb, 0); // patched with encoded attrs length

	// Attribute order must match apple-oss-distributions/nfs kext/nfs_vfsops.c.
	if (BITMAP_ISSET(mattrs, NFS_MATTR_FLAGS)) {
		xb_put_bitmap(xb, o->mflags_mask, NFS_MFLAG_BITMAP_LEN);
		xb_put_bitmap(xb, o->mflags, NFS_MFLAG_BITMAP_LEN);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_NFS_VERSION))
		xb_put32(xb, o->nfs_version);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_NFS_MINOR_VERSION))
		xb_put32(xb, o->nfs_minor_version);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_READ_SIZE))
		xb_put32(xb, o->rsize);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_WRITE_SIZE))
		xb_put32(xb, o->wsize);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_READDIR_SIZE))
		xb_put32(xb, o->readdirsize);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_READAHEAD))
		xb_put32(xb, o->readahead);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_ATTRCACHE_REG_MIN)) {
		xb_put32(xb, o->acregmin);
		xb_put32(xb, 0);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_ATTRCACHE_REG_MAX)) {
		xb_put32(xb, o->acregmax);
		xb_put32(xb, 0);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_ATTRCACHE_DIR_MIN)) {
		xb_put32(xb, o->acdirmin);
		xb_put32(xb, 0);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_ATTRCACHE_DIR_MAX)) {
		xb_put32(xb, o->acdirmax);
		xb_put32(xb, 0);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_LOCK_MODE))
		xb_put32(xb, o->lockmode);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_SECURITY)) {
		xb_put32(xb, 1); // count
		xb_put32(xb, o->sec_flavor);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_MAX_GROUP_LIST))
		xb_put32(xb, o->maxgrouplist);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_SOCKET_TYPE))
		xb_put_string(xb, o->proto);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_NFS_PORT))
		xb_put32(xb, o->nfs_port);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_MOUNT_PORT))
		xb_put32(xb, o->mount_port);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_REQUEST_TIMEOUT)) {
		xb_put32(xb, o->timeo_tenths / 10U);
		xb_put32(xb, (o->timeo_tenths % 10U) * 100000000U);
	}
	if (BITMAP_ISSET(mattrs, NFS_MATTR_SOFT_RETRY_COUNT))
		xb_put32(xb, o->retrans);
	if (BITMAP_ISSET(mattrs, NFS_MATTR_DEAD_TIMEOUT)) {
		xb_put32(xb, o->dead_timeout);
		xb_put32(xb, 0);
	}

	// NFS_MATTR_FS_LOCATIONS: 1 location, 1 server, naddrs addresses, path components.
	xb_put32(xb, 1); // fs location count
	xb_put32(xb, 1); // server count
	xb_put_string(xb, host);
	xb_put32(xb, (uint32_t)naddrs);
	for (int i = 0; i < naddrs; i++)
		xb_put_string(xb, addrs[i]);
	xb_put32(xb, 0); // server info (empty)

	uint32_t ncomps = 0;
	const char *p = rpath;
	while (*p == '/')
		p++;
	while (*p) {
		while (*p && *p != '/')
			p++;
		ncomps++;
		while (*p == '/')
			p++;
	}
	xb_put32(xb, ncomps);
	p = rpath;
	while (*p == '/')
		p++;
	while (*p) {
		const char *start = p;
		while (*p && *p != '/')
			p++;
		xb_put_string_n(xb, start, (size_t)(p - start));
		while (*p == '/')
			p++;
	}
	xb_put32(xb, 0); // fsl info (empty)

	// NFS_MATTR_MNTFLAGS
	xb_put32(xb, o->mntflags);

	// NFS_MATTR_MNTFROM
	xb_put_string(xb, spec);

	size_t end_off = xb->len;
	xb_put32_at(xb, argslen_off, (uint32_t)end_off);
	xb_put32_at(xb, attrslen_off, (uint32_t)(end_off - attrslen_off - 4));
	return xb->err ? -1 : 0;
}

static void
usage(void)
{
	fprintf(stderr, "usage: mount_nfs [-o options] host:/path mountpoint\n");
}

typedef int (*mount_fn_t)(const char *type, const char *dir, int flags, void *data);

static int
mount_nfs_run(int argc, char **argv, mount_fn_t do_mount)
{
	struct nfs_opts opts;
	memset(&opts, 0, sizeof(opts));

	int i = 1;
	while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-o") == 0) {
			if (i + 1 >= argc) {
				usage();
				return 64;
			}
			if (parse_options(&opts, argv[i + 1]) != 0)
				return 1;
			i += 2;
		} else if (strncmp(argv[i], "-o", 2) == 0) {
			if (parse_options(&opts, argv[i] + 2) != 0)
				return 1;
			i++;
		} else {
			fprintf(stderr, "mount_nfs: unknown flag '%s'\n", argv[i]);
			usage();
			return 64;
		}
	}

	if (argc - i != 2) {
		usage();
		return 64;
	}

	const char *spec = argv[i];
	const char *mnton = argv[i + 1];
	char host[256];
	char rpath[1024];
	if (split_spec(spec, host, sizeof(host), rpath, sizeof(rpath)) != 0) {
		fprintf(stderr, "mount_nfs: invalid remote specification '%s' (expected host:/path)\n", spec);
		return 1;
	}

	char addrs[MAX_ADDRS][72];
	int naddrs = resolve_host(host, opts.proto, addrs);
	if (naddrs <= 0)
		return 1;

	struct xdr_buf xb;
	if (assemble_xdr(&opts, spec, host, rpath, addrs, naddrs, &xb) != 0) {
		free(xb.data);
		fprintf(stderr, "mount_nfs: failed to encode NFS mount arguments\n");
		return 1;
	}

	int rc = do_mount("nfs", mnton, (int)opts.mntflags, xb.data);
	int saved_errno = errno;
	free(xb.data);
	if (rc != 0) {
		fprintf(stderr, "mount_nfs: could not mount %s on %s: %s\n", spec, mnton, strerror(saved_errno));
		return 1;
	}
	return 0;
}

#ifndef MOUNT_NFS_TEST
int
main(int argc, char **argv)
{
	return mount_nfs_run(argc, argv, mount);
}
#endif
