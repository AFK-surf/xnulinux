// SPDX-License-Identifier: GPL-2.0-only
/*
 * apfs-grow: Grow an APFS container in-place inside hosted macOS without triggering
 * the SEP-dependent fsck_apfs keybag pre-check.
 *
 * On hosted XNU without an Apple SEP keybag, `diskutil apfs resizeContainer` aborts
 * before resizing with:
 *   error: container keybag (...): failed to get keybag data: Device not configured
 *   Error: -69716: Storage system verify or repair failed
 *
 * Calling APFSContainerResize() in APFS.framework invokes the APFS kernel resize path
 * directly after the host GPT partition (AF0A) has already been extended by
 * scripts/resize-macvm-disk.sh.
 *
 * Usage (as root inside hosted macOS):
 *   apfs-grow <container_bsd_name> [new_size_bytes_or_0]
 *   e.g. apfs-grow disk3 0
 */

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef int (*apfs_get_space_fn)(const char *, uint64_t *, uint64_t *);
typedef int (*apfs_resize_fn)(const char *, uint64_t);

int main(int argc, char **argv) {
	if (argc < 2 || argc > 3) {
		fprintf(stderr, "Usage: %s <container_bsd_name> [new_size_bytes_or_0]\n", argv[0]);
		return 2;
	}

	const char *dev = argv[1];
	uint64_t new_size = 0;
	if (argc == 3) {
		char *end = NULL;
		new_size = strtoull(argv[2], &end, 0);
		if (!end || *end != '\0') {
			fprintf(stderr, "apfs-grow: invalid byte size: %s\n", argv[2]);
			return 2;
		}
	}

	void *handle = dlopen("/System/Library/PrivateFrameworks/APFS.framework/APFS", RTLD_LAZY);
	if (!handle) {
		fprintf(stderr, "apfs-grow: dlopen APFS.framework failed: %s\n", dlerror());
		return 1;
	}

	apfs_get_space_fn get_space = (apfs_get_space_fn)dlsym(handle, "APFSContainerGetSpaceInfo");
	apfs_resize_fn resize_container = (apfs_resize_fn)dlsym(handle, "APFSContainerResize");
	if (!resize_container) {
		fprintf(stderr, "apfs-grow: dlsym APFSContainerResize failed\n");
		dlclose(handle);
		return 1;
	}

	uint64_t cap = 0, avail = 0;
	int have_space = (get_space && get_space(dev, &cap, &avail) == 0);
	if (have_space) {
		printf("before: dev=%s capacity=%llu (%.2f GiB) free=%llu (%.2f GiB)\n",
		       dev,
		       (unsigned long long)cap, (double)cap / 1073741824.0,
		       (unsigned long long)avail, (double)avail / 1073741824.0);
		if (new_size > 0 && new_size < cap) {
			fprintf(stderr, "apfs-grow: refusing to shrink %s (%llu < %llu bytes)\n",
			        dev, (unsigned long long)new_size, (unsigned long long)cap);
			dlclose(handle);
			return 2;
		}
	}

	int rc = resize_container(dev, new_size);
	printf("APFSContainerResize(%s, %llu) -> rc=%d\n", dev, (unsigned long long)new_size, rc);

	if (get_space && get_space(dev, &cap, &avail) == 0) {
		printf("after:  dev=%s capacity=%llu (%.2f GiB) free=%llu (%.2f GiB)\n",
		       dev,
		       (unsigned long long)cap, (double)cap / 1073741824.0,
		       (unsigned long long)avail, (double)avail / 1073741824.0);
	}

	dlclose(handle);
	return rc == 0 ? 0 : 1;
}
