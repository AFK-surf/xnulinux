# SPDX-License-Identifier: GPL-2.0-only
# xnu-vt needs libdrm's and Vulkan's headers (Ubuntu: libdrm-dev libvulkan-dev).
CFLAGS ?= -O2
DRM_CFLAGS = $(shell pkg-config --cflags libdrm)
LDLIBS = $(shell pkg-config --libs libdrm) -lvulkan -lpthread -lm

xnu-vt: xnu-vt.c xnu-vt-vk.c xnu-vt-vk.h
	$(CC) -Wall -Wextra $(DRM_CFLAGS) $(CFLAGS) -o $@ xnu-vt.c xnu-vt-vk.c $(LDLIBS)

clean:
	rm -f xnu-vt
