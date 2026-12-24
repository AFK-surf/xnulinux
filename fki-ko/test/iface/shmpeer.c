// SPDX-License-Identifier: GPL-2.0-only
/*
 * A Linux process on fki's shared memory for run.sh (the group shm), while ifacetest's main.c is the foreign kernel.
 *   shmpeer DEVICE MODULE
 * It opens DEVICE with nothing published (poll() has nothing, mmap() is refused), then has a child load MODULE with
 * t=shm and sleeps in poll() until the foreign kernel publishes. It maps the 64 KiB, reads what the foreign kernel
 * wrote at their start and end, writes into their second page and signals the child, whose signal the module's test
 * waits for. Then it sleeps in poll() until the withdrawal: its mapping then reads zeros and its file maps nothing
 * more. A wait that is not over after 10 seconds fails. Exit status 0 when all went so.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define LEN 65536

static void woken(int sig) { (void)sig; }

int main(int argc, char **argv)
{
	struct pollfd p = { .events = POLLIN };
	struct sigaction sa = { .sa_handler = woken };
	static const char zeros[LEN];
	char *m, *more;
	long r, size;
	int fd, mod, bad = 0, ok, st = -1;
	pid_t loader;

	if (argc != 3) { fprintf(stderr, "usage: shmpeer DEVICE MODULE\n"); return 2; }
	fd = open(argv[1], O_RDWR | O_CLOEXEC);
	if (fd < 0) { perror(argv[1]); return 2; }
	mod = open(argv[2], O_RDONLY | O_CLOEXEC);
	if (mod < 0) { perror(argv[2]); return 2; }
	p.fd = fd;
	r = poll(&p, 1, 0);
	m = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = r == 0 && m == MAP_FAILED && errno == ENXIO;
	printf("%s: with nothing published: poll() = %ld, mmap(): %s\n", ok ? "ok" : "FAIL", r, m == MAP_FAILED ? strerror(errno) : "mapped");
	bad |= !ok;
	fflush(stdout);
	sigaction(SIGUSR1, &sa, NULL);
	loader = fork();
	if (loader < 0) { perror("fork"); return 2; }
	if (!loader) {		/* (the module's init answers EAGAIN when it ran) */
		if (syscall(SYS_finit_module, mod, "t=shm", 0) == -1 && errno == EAGAIN) _exit(0);
		fprintf(stderr, "finit_module: %s\n", strerror(errno));
		_exit(2);
	}
	r = poll(&p, 1, 10000);		/* until the foreign kernel publishes */
	size = lseek(fd, 0, SEEK_END);
	ok = r == 1 && (p.revents & POLLIN) && !(p.revents & POLLHUP) && size == LEN;
	printf("%s: the foreign kernel publishes: poll() = %ld, events %#x (POLLIN), lseek(SEEK_END) = %ld bytes\n", ok ? "ok" : "FAIL", r, (unsigned)p.revents, size);
	if (!ok) goto end;
	more = mmap(NULL, LEN + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	m = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = more == MAP_FAILED && errno == EINVAL && m != MAP_FAILED;
	printf("%s: mmap() of a page more than that: %s; of the 64 KiB: %s\n", ok ? "ok" : "FAIL", more == MAP_FAILED ? strerror(errno) : "mapped",
	    m == MAP_FAILED ? "refused" : "mapped");
	bad |= !ok;
	if (m == MAP_FAILED) goto end;
	ok = !strcmp(m, "from the foreign kernel") && !strcmp(m + LEN - 8, "the end");
	printf("%s: at their start \"%.23s\", at their end \"%.7s\"\n", ok ? "ok" : "FAIL", m, m + LEN - 8);
	bad |= !ok;
	strcpy(m + 4096, "from Linux");
	kill(loader, SIGUSR1);		/* the foreign kernel's test goes on: it withdraws */
	p.events = 0;
	r = poll(&p, 1, 10000);		/* until the withdrawal */
	ok = r == 1 && (p.revents & POLLHUP) && !memcmp(m, zeros, LEN);
	printf("%s: the withdrawal: poll() = %ld, events %#x (POLLHUP), the mapping reads %s\n", ok ? "ok" : "FAIL", r, (unsigned)p.revents,
	    !memcmp(m, zeros, LEN) ? "zeros" : "NOT zeros");
	bad |= !ok;
	more = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	ok = more == MAP_FAILED && errno == ESTALE;
	printf("%s: mmap() of the same file then: %s\n", ok ? "ok" : "FAIL", more == MAP_FAILED ? strerror(errno) : "mapped");
	bad |= !ok;
	ok = 1;
end:
	bad |= !ok;
	ok = waitpid(loader, &st, 0) == loader && WIFEXITED(st) && !WEXITSTATUS(st);
	if (!ok) printf("FAIL: the module's loader ended with status %#x\n", (unsigned)st);
	return bad | !ok;
}
