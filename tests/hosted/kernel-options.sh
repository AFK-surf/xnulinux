#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# What macOS expects of its kernel's configuration (xnu-patches/0037): paths by file number, the commpage's queue
# functions, extended attributes on a FAT volume, the null file system, and no jetsam, whose sysctl a Mac has not. In the
# hosted macOS, as root, with the Command Line Tools:
#
#   sh kernel-options.sh
#
# Exit status 1: one is not as macOS expects it.
set -eu
dir=$(mktemp -d /private/tmp/kernel-options.XXXXXX)
disk=
trap '[ -z "$disk" ] || hdiutil detach -quiet "$disk"; rm -rf "$dir"' EXIT
fail=0
check() { # check NAME COMMAND...
	name=$1
	shift
	if "$@"; then echo "ok: $name"; else echo "FAIL: $name"; fail=1; fi
}

volfs() {
	echo text > "$dir/file"
	[ "$(cat "/.vol/$(stat -f %d/%i "$dir/file")")" = text ]
}

cat > "$dir/fifo.c" <<'C'
#include <libkern/OSAtomicQueue.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
struct element { struct element *next; int thread, number; };
static OSFifoQueueHead queue = OS_ATOMIC_FIFO_QUEUE_INIT;
static void *add(void *thread) {
	for (int i = 0; i < 20000; i++) {
		struct element *e = malloc(sizeof *e);
		*e = (struct element){ 0, (int)(long)thread, i };
		OSAtomicFifoEnqueue(&queue, e, offsetof(struct element, next));
	}
	return 0;
}
int main(void) {
	pthread_t threads[4];
	int next[4] = { 0 }, count = 0;
	for (long i = 0; i < 4; i++) pthread_create(&threads[i], 0, add, (void *)i);
	while (count < 4 * 20000) {
		struct element *e = OSAtomicFifoDequeue(&queue, offsetof(struct element, next));
		if (!e) continue;
		if (e->number != next[e->thread]++) return fprintf(stderr, "wrong order\n"), 1;
		free(e);
		count++;
	}
	for (int i = 0; i < 4; i++) pthread_join(threads[i], 0);
	return OSAtomicFifoDequeue(&queue, offsetof(struct element, next)) != 0;
}
C
cc -w -O1 -o "$dir/fifo" "$dir/fifo.c"

fat() {
	hdiutil create -quiet -size 20m -fs MS-DOS -volname OPTIONS "$dir/fat.dmg" &&
	disk=$(hdiutil attach -nobrowse -mountpoint "$dir/fat" "$dir/fat.dmg" | awk 'NR == 1 { print $1 }') &&
	echo text > "$dir/fat/file" && xattr -w test.name value "$dir/fat/file" &&
	[ "$(xattr -p test.name "$dir/fat/file")" = value ]
}

check "/.vol paths" volfs
check "OSAtomicFifoEnqueue and OSAtomicFifoDequeue" "$dir/fifo"
check "extended attributes on FAT" fat
check "nullfs" sh -c 'lsvfs | grep -q "^nullfs "'
check "no jetsam" sh -c '! sysctl kern.memorystatus_available_pages > /dev/null 2>&1'
exit $fail
