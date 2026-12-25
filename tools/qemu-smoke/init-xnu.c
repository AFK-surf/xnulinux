// SPDX-License-Identifier: GPL-2.0-only
/*
 * PID 1 of run-xnu.sh's guest. Puts /launchd on the HFS+ partition of /disk.img as sbin/launchd (a loop device at the
 * partition's offset, Linux's hfsplus mounted with force: the volume is journaled), then loads fki.ko and xnu.ko, which
 * boots XNU from that disk and returns when the hosted system ends.
 * Built with PART_OFF and PART_LEN (bytes), FKI_ARGS and XNU_ARGS (module parameters).
 */
#include "sys.h"

struct loop_info64 {
	unsigned long dev, ino, rdev, offset, sizelimit;
	unsigned int number, encrypt_type, encrypt_key_size, flags;
	char file_name[64], crypt_name[64], encrypt_key[32];
	unsigned long init[2];
};
struct loop_config { unsigned int fd, block_size; struct loop_info64 info; unsigned long reserved[8]; };
#define LOOP_CONFIGURE 0x4C0A
#define LOOP_CLR_FD 0x4C01

static char buf[65536];

static long put_launchd(void)
{
	struct loop_config cfg = { 0 };
	long img = sc(SYS_openat, AT_FDCWD, (long)"/disk.img", 2, 0, 0);
	long lo = sc(SYS_openat, AT_FDCWD, (long)"/dev/loop0", 2, 0, 0);
	long in, out, n, total = 0, r;

	if (img < 0 || lo < 0) { report("open /disk.img, /dev/loop0", img < 0 ? img : lo); return -1; }
	cfg.fd = (unsigned int)img;
	cfg.info.offset = PART_OFF;
	cfg.info.sizelimit = PART_LEN;
	if ((r = sc(SYS_ioctl, lo, LOOP_CONFIGURE, (long)&cfg, 0, 0))) { report("LOOP_CONFIGURE", r); return -1; }
	if ((r = sc(SYS_mount, (long)"/dev/loop0", (long)"/mnt", (long)"hfsplus", 0, (long)"force"))) { report("mount hfsplus", r); return -1; }
	sc(SYS_mkdirat, AT_FDCWD, (long)"/mnt/sbin", 0755, 0, 0);
	sc(SYS_mkdirat, AT_FDCWD, (long)"/mnt/dev", 0755, 0, 0);	/* devfs's mount point */
	in = sc(SYS_openat, AT_FDCWD, (long)"/launchd", 0, 0, 0);
	out = sc(SYS_openat, AT_FDCWD, (long)"/mnt/sbin/launchd", 01 | 0100 | 01000, 0755, 0);	/* O_WRONLY|O_CREAT|O_TRUNC */
	while (in >= 0 && out >= 0 && (n = sc(SYS_read, in, (long)buf, sizeof(buf), 0, 0)) > 0)
		total += sc(SYS_write, out, (long)buf, n, 0, 0);
	if (out >= 0) { sc(SYS_fchmod, out, 0755, 0, 0, 0); sc(SYS_close, out, 0, 0, 0, 0); }
	if (in >= 0) sc(SYS_close, in, 0, 0, 0, 0);
	report("launchd bytes on the disk", total);
	if ((r = sc(SYS_umount2, (long)"/mnt", 0, 0, 0, 0))) { report("umount", r); return -1; }
	sc(SYS_ioctl, lo, LOOP_CLR_FD, 0, 0, 0);
	sc(SYS_sync, 0, 0, 0, 0, 0);
	return total > 0 ? 0 : -1;
}

void _start(void)
{
	long r;

	init_console();
	if (put_launchd() == 0) {
		r = load("/fki.ko", FKI_ARGS);
		report("fki.ko", r);
		if (r == 0)
			report("xnu.ko", load("/xnu.ko", XNU_ARGS));
	}
	power_off();
}
