// SPDX-License-Identifier: APSL-2.0
#pragma once
#include "../fki-ko/fki.h"

#define X86_BOOT_VA_BASE 0xffffff8000000000ULL

struct x86_guest_memory {
	const struct fki_region *region;
	fki_u64 cr3;
	unsigned long bootstrap_size;
};

struct x86_guest_alias {
	void *ptr;
	void *mapping;
};

int x86_guest_map(const struct x86_guest_memory *mem, unsigned long va,
    unsigned long size, int write, struct x86_guest_alias *alias);
void x86_guest_unmap(struct x86_guest_alias *alias);
int x86_guest_string(const struct x86_guest_memory *mem, unsigned long va,
    char *dest, unsigned long capacity);
