/* SPDX-License-Identifier: GPL-2.0-only */
/* What the freestanding init programs (init-iface.c, init-xnu.c) need: Linux system calls, console output, finit_module. */
#pragma once

static long sc(long n, long a, long b, long c, long d, long e)
{
	register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c,
		x3 __asm__("x3") = d, x4 __asm__("x4") = e;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
	return x0;
}

/* the compiler may call these for structure copies and initializers (-nostdlib) */
void *memset(void *d, int c, unsigned long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }

#define AT_FDCWD -100
#define SYS_mkdirat 34
#define SYS_umount2 39
#define SYS_mount 40
#define SYS_fchmod 52
#define SYS_openat 56
#define SYS_close 57
#define SYS_read 63
#define SYS_write 64
#define SYS_dup3 24
#define SYS_sync 81
#define SYS_reboot 142
#define SYS_ioctl 29
#define SYS_finit_module 273

static int len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void say(const char *s) { sc(SYS_write, 1, (long)s, len(s), 0, 0); }
static void num(long v)
{
	char b[24];
	int i = 23, neg = v < 0;

	b[i] = 0;
	if (neg) v = -v;
	do { b[--i] = '0' + v % 10; v /= 10; } while (v);
	if (neg) b[--i] = '-';
	say(b + i);
}
static void report(const char *what, long r) { say("INIT: "); say(what); say(" = "); num(r); say("\n"); }

static void init_console(void)
{
	sc(SYS_mount, (long)"devtmpfs", (long)"/dev", (long)"devtmpfs", 0, 0);
	sc(SYS_mount, (long)"proc", (long)"/proc", (long)"proc", 0, 0);
	long fd = sc(SYS_openat, AT_FDCWD, (long)"/dev/console", 2, 0, 0);
	if (fd >= 0) { sc(SYS_dup3, fd, 1, 0, 0, 0); sc(SYS_dup3, fd, 2, 0, 0, 0); }
}

static long load(const char *path, const char *args)
{
	long fd = sc(SYS_openat, AT_FDCWD, (long)path, 0, 0, 0), r;

	if (fd < 0) return fd;
	r = sc(SYS_finit_module, fd, (long)args, 0, 0, 0);
	sc(SYS_close, fd, 0, 0, 0, 0);
	return r;
}

static void __attribute__((noreturn)) power_off(void)
{
	say("INIT: done\n");
	sc(SYS_sync, 0, 0, 0, 0, 0);
	sc(SYS_reboot, 0xfee1dead, 0x28121969, 0x4321fedc, 0, 0);
	for (;;) ;
}
