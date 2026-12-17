/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef XNUDRMD_VENUS_H
#define XNUDRMD_VENUS_H

#include <stddef.h>
#include <stdint.h>

int venus_init(const char *render_node);
int venus_ioctl(uint32_t client, unsigned long request, void *argument);
void venus_drop_client(uint32_t client);
int venus_map(uint32_t client, uint32_t handle, size_t size, void **address, uint64_t *cache);
void venus_unmap(uint32_t client, uint32_t handle);
int venus_wait_fence(uint32_t client, int fd, int timeout_ms);

#endif
