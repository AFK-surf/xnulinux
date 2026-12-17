// SPDX-License-Identifier: GPL-2.0-only
/*
 * A Linux process on fki's shared memory for run.sh (the group shm), while ifacetest's main.c is the foreign kernel.
 *   shmpeer DEVICE
 * It opens DEVICE with nothing published (poll() has nothing, mmap() is refused), prints "open" and sleeps in poll()
 * until the foreign kernel publishes. Then it maps the 64 KiB, reads what the foreign kernel wrote at their start and
 * end, writes into their second page and sleeps in poll() until the withdrawal: its mapping then reads zeros and its
 * file maps nothing more. Each wait is 10 seconds at most. Exit status 0 when all went so.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define LEN 65536

int main(int argc, char **argv)
{
	struct pollfd p = { .events = POLLIN };
	static const char zeros[LEN];
	char *m, *more;
	long r, size;
	int fd, bad = 0, ok;

	if (argc != 2) { fprintf(stderr, "usage: shmpeer DEVICE\n"); return 2; }
	fd = open(argv[1], O_RDWR | O_CLOEXEC);
	if (fd < 0) { perror(argv[1]); return 2; }
	p.fd = fd;
	r = poll(&p, 1, 0);
	m = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = r == 0 && m == MAP_FAILED && errno == ENXIO;
	printf("%s: with nothing published: poll() = %ld, mmap(): %s\n", ok ? "ok" : "FAIL", r, m == MAP_FAILED ? strerror(errno) : "mapped");
	bad |= !ok;
	puts("open"); fflush(stdout);
	r = poll(&p, 1, 10000);		/* asleep here when the foreign kernel publishes */
	size = lseek(fd, 0, SEEK_END);
	ok = r == 1 && (p.revents & POLLIN) && !(p.revents & POLLHUP) && size == LEN;
	printf("%s: the foreign kernel publishes: poll() = %ld, events %#x (POLLIN), lseek(SEEK_END) = %ld bytes\n", ok ? "ok" : "FAIL", r, (unsigned)p.revents, size);
	if (!ok) return 1;
	more = mmap(NULL, LEN + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	m = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = more == MAP_FAILED && errno == EINVAL && m != MAP_FAILED;
	printf("%s: mmap() of a page more than that: %s; of the 64 KiB: %s\n", ok ? "ok" : "FAIL", more == MAP_FAILED ? strerror(errno) : "mapped",
	    m == MAP_FAILED ? "refused" : "mapped");
	if (m == MAP_FAILED) return 1;
	bad |= !ok;
	ok = !strcmp(m, "from the foreign kernel") && !strcmp(m + LEN - 8, "the end");
	printf("%s: at their start \"%.23s\", at their end \"%.7s\"\n", ok ? "ok" : "FAIL", m, m + LEN - 8);
	bad |= !ok;
	strcpy(m + 4096, "from Linux");
	p.events = 0;
	r = poll(&p, 1, 10000);		/* asleep here at the withdrawal */
	ok = r == 1 && (p.revents & POLLHUP) && !memcmp(m, zeros, LEN);
	printf("%s: the withdrawal: poll() = %ld, events %#x (POLLHUP), the mapping reads %s\n", ok ? "ok" : "FAIL", r, (unsigned)p.revents,
	    !memcmp(m, zeros, LEN) ? "zeros" : "NOT zeros");
	bad |= !ok;
	more = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = more == MAP_FAILED && errno == ESTALE;
	printf("%s: mmap() of the same file then: %s\n", ok ? "ok" : "FAIL", more == MAP_FAILED ? strerror(errno) : "mapped");
	bad |= !ok;
	return bad;
}
