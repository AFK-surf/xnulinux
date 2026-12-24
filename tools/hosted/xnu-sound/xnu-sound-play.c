// SPDX-License-Identifier: GPL-2.0-only
// xnu-sound-play: what the hosted system plays, as raw stereo s16 48 kHz frames on standard output.
//
//     sudo xnu-sound-play | pw-cat --playback --format=s16 --rate=48000 --channels=2 --latency=20ms -
//
// It maps the memory kexts/XnuShm shares (fki's /dev/xnu-shm) and copies out the frames the hosted system's sound
// device has written since the last look, every 2 ms. It ends when the hosted system stops.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "xnu-sound.h"

int main(void)
{
	int fd = open("/dev/xnu-shm", O_RDWR | O_CLOEXEC);	// the device maps shared only, which takes a file open for writing
	if (fd < 0) { perror("xnu-sound-play: /dev/xnu-shm"); return 1; }
	struct pollfd p = { .fd = fd, .events = POLLIN };
	if (poll(&p, 1, -1) != 1 || !(p.revents & POLLIN)) { fprintf(stderr, "xnu-sound-play: /dev/xnu-shm has nothing to map\n"); return 1; }
	off_t size = lseek(fd, 0, SEEK_END);
	if (size != XNU_SOUND_BYTES) { fprintf(stderr, "xnu-sound-play: /dev/xnu-shm is %lld bytes, not XnuShm's %d\n", (long long)size, XNU_SOUND_BYTES); return 1; }
	const struct xnu_sound *m = mmap(NULL, XNU_SOUND_BYTES, PROT_READ, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) { perror("xnu-sound-play: mmap"); return 1; }

	static int16_t out[XNU_SOUND_FRAMES * 2];
	uint64_t taken = 0, runs = 0;
	int attached = 0;
	p.events = 0;	// only the end of the publication wakes the 2 ms wait
	for (;;) {
		if (poll(&p, 1, 2) == 1 && (p.revents & POLLHUP)) { fprintf(stderr, "xnu-sound-play: the hosted system stopped\n"); return 0; }
		if (atomic_load(&m->magic) != XNU_SOUND_MAGIC) { attached = 0; continue; }	// its sound device has not started
		uint64_t written = atomic_load_explicit(&m->written, memory_order_acquire), now_runs = atomic_load(&m->runs);
		if (!attached || now_runs != runs || written - taken > XNU_SOUND_FRAMES) {	// new, started over, or lapped
			taken = written; runs = now_runs; attached = 1;
		}
		uint32_t n = (uint32_t)(written - taken);
		if (!n) continue;
		for (uint32_t i = 0; i < n; i++) memcpy(&out[i * 2], &m->ring[((taken + i) % XNU_SOUND_FRAMES) * 2], 4);
		for (size_t done = 0; done < (size_t)n * 4;) {
			ssize_t k = write(1, (const char *)out + done, (size_t)n * 4 - done);
			if (k < 0 && errno == EINTR) continue;
			if (k <= 0) { perror("xnu-sound-play: standard output"); return 1; }
			done += (size_t)k;
		}
		taken += n;
	}
}
