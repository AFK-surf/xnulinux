// SPDX-License-Identifier: GPL-2.0-only
// What happens when memory runs out: fills MB megabytes with data that does not compress, then reads them back. In the
// hosted macOS, with more than it has memory (from an SD card 7.5 GB take about 20 minutes):
//
//   cc -O2 fill-memory.c -o fill-memory && ./fill-memory 7680
//
// Exit status 1: a word came back wrong. Killed: the swap files had no room for it, which is right for one that needs more
// than vm_compression_limit. The other programs have to be there still, idle helpers aside.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <time.h>

enum { words = (1 << 20) / sizeof(uint64_t) };

static uint64_t next(uint64_t *state) {
	*state ^= *state << 13;
	*state ^= *state >> 7;
	return *state ^= *state << 17;
}

static void report(const char *what, size_t mb, time_t start) {
	struct xsw_usage swap = { 0 };
	size_t size = sizeof swap;
	sysctlbyname("vm.swapusage", &swap, &size, 0, 0);
	printf("%s %zu MB after %ld s, swap: %llu of %llu MB\n", what, mb, (long)(time(0) - start), swap.xsu_used >> 20, swap.xsu_total >> 20);
	fflush(stdout);
}

int main(int argc, char **argv) {
	size_t mb = argc > 1 ? strtoul(argv[1], 0, 10) : 0, wrong = 0;
	time_t start = time(0);
	if (!mb) return fprintf(stderr, "usage: fill-memory MB\n"), 2;
	uint64_t *at = mmap(0, mb << 20, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (at == MAP_FAILED) return perror("mmap"), 2;
	for (size_t m = 0; m < mb; m++) {
		uint64_t state = m + 1;
		for (size_t i = 0; i < words; i++) at[m * words + i] = next(&state);
		if (m % 1024 == 1023) report("filled", m + 1, start);
	}
	for (size_t m = 0; m < mb; m++) {
		uint64_t state = m + 1;
		for (size_t i = 0; i < words; i++) wrong += at[m * words + i] != next(&state);
		if (m % 1024 == 1023) report("read", m + 1, start);
	}
	printf("%zu wrong words\n", wrong);
	return wrong != 0;
}
