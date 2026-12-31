# SPDX-License-Identifier: GPL-2.0-only
CC ?= clang
CFLAGS ?= -O2
ARCH ?= arm64
SDKROOT ?= $(shell xcrun --sdk macosx --show-sdk-path 2>/dev/null)
SDKFLAGS := $(if $(SDKROOT),-isysroot $(SDKROOT),)

apfs-grow: apfs_grow.c
	$(CC) -arch $(ARCH) $(SDKFLAGS) -Wall -Wextra -Werror $(CFLAGS) -o $@ apfs_grow.c
	@if command -v codesign >/dev/null 2>&1; then codesign -s - --force $@; fi

clean:
	rm -f apfs-grow
