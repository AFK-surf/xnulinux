// SPDX-License-Identifier: GPL-2.0-only
/*
 * What threads on several CPUs see of memory while pages are replaced, copied on write, allocated and freed, and that none of
 * it stops for good: a CPU that spins for a lock must answer the TLB flush the lock's holder waits for (xnu-patches/x86_64,
 * 0034 to 0036; without the last this hangs in a second). A program for the hosted system, no privileges:
 *
 *   cc -O2 memory-threads.c -o memory-threads        (on a Mac, or clang and ld64.lld with the macOS SDK)
 *   memory-threads [SECONDS (10) [THREADS (12)]]     a line each second, then the counts; exit status 1: something was wrong
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define PG 4096
#define NP 64			/* pages the mapper replaces */
#define NC 64			/* pages the forker writes */
#define NA 256			/* blocks an allocating thread holds */

static volatile unsigned long *pages;
static _Atomic unsigned long gen[NP];
static _Atomic int stop;
static _Atomic long remaps, reads, allocs, forks;
static _Atomic long stale, dirty, changed, bad_child, bad_parent;

/* Puts a new page over the old one, writes its number, and only then says the number. */
static void *mapper(void *arg)
{
	unsigned long g = 0;

	(void)arg;
	while (!stop) {
		for (int i = 0; i < NP; i++) {
			unsigned long *p = (unsigned long *)&pages[i * PG / 8];

			if (mmap(p, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) {
				perror("mmap");
				exit(2);
			}
			*(volatile unsigned long *)p = ++g;
			atomic_store(&gen[i], g);
			remaps++;
		}
	}
	return NULL;
}

/* After the number was said, the page has it or a later one, or is newer still and has none (0). */
static void *reader(void *arg)
{
	(void)arg;
	while (!stop) {
		for (int i = 0; i < NP; i++) {
			unsigned long g = atomic_load(&gen[i]), v = pages[i * PG / 8];

			stale += v < g && v != 0;
			reads++;
		}
	}
	return NULL;
}

/* calloc() gives zeroes, and a block keeps what its thread wrote. */
static void *allocator(void *arg)
{
	unsigned seed = (unsigned)(long)arg * 7919 + 1;
	unsigned char *block[NA] = { 0 }, tag[NA] = { 0 };
	size_t len[NA] = { 0 };

	while (!stop) {
		int i = rand_r(&seed) % NA;
		size_t n = 16 + rand_r(&seed) % (rand_r(&seed) % 16 ? 600 : 200000);

		for (size_t k = 0; k < len[i]; k++) {
			if (block[i][k] != tag[i]) {
				changed++;
				break;
			}
		}
		free(block[i]);
		block[i] = calloc(1, n);
		len[i] = n;
		tag[i] = 1 + rand_r(&seed) % 255;
		for (size_t k = 0; k < n; k++) {
			if (block[i][k]) {
				dirty++;
				break;
			}
		}
		memset(block[i], tag[i], n);
		allocs++;
	}
	return NULL;
}

/* After fork() the child keeps the old values while the parent writes new ones. */
static void *forker(void *arg)
{
	volatile unsigned long *m = mmap(NULL, NC * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);

	(void)arg;
	for (unsigned long w = 1; !stop; w += 2, forks++) {
		int st = 0;
		pid_t p;

		for (int i = 0; i < NC; i++)
			m[i * PG / 8] = w;
		p = fork();
		if (p == 0) {
			for (int i = 0; i < NC; i++)
				if (m[i * PG / 8] != w)
					_exit(1);
			_exit(0);
		}
		for (int i = 0; i < NC; i++)
			m[i * PG / 8] = w + 1;
		if (p < 0 || waitpid(p, &st, 0) != p || st)
			bad_child++;
		for (int i = 0; i < NC; i++)
			bad_parent += m[i * PG / 8] != w + 1;
	}
	return NULL;
}

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 10, nthreads = argc > 2 ? atoi(argv[2]) : 12;
	pthread_t t[64];

	if (nthreads < 6 || nthreads > 64) {
		fprintf(stderr, "THREADS is 6 to 64\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	pages = mmap(NULL, NP * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	for (int i = 0; i < nthreads; i++)
		pthread_create(&t[i], NULL, i == 0 ? mapper : i == 1 ? forker : i < 5 ? reader : allocator, (void *)(long)i);
	for (int i = 1; i <= secs; i++) {
		sleep(1);
		printf("%d s: %ld pages replaced, %ld reads, %ld allocations, %ld forks\n", i, remaps, reads, allocs, forks);
	}
	stop = 1;
	for (int i = 0; i < nthreads; i++)
		pthread_join(t[i], NULL);
	printf("wrong: %ld stale reads, %ld allocations not zero, %ld blocks changed, %ld children, %ld parent pages\n",
	    stale, dirty, changed, bad_child, bad_parent);
	return stale || dirty || changed || bad_child || bad_parent;
}
