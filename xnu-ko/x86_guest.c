// SPDX-License-Identifier: APSL-2.0
#include "x86_guest.h"
#include "../xnu-patches/include/linux64_abi.h"

#define EFAULT 14
#define X86_ADDRESS_MASK 0x000ffffffffff000ULL
#define X86_PAGE_SIZE 4096UL
#define X86_PAGE_MASK (X86_PAGE_SIZE - 1)
#define X86_KERNEL_BASE 0xffff800000000000ULL
#define X86_PRESENT 1
#define X86_WRITABLE 2
#define X86_LARGE_PAGE (1 << 7)

static int guest_span(const struct x86_guest_memory *mem, unsigned long va, int write,
    fki_u64 *offset, unsigned long *span)
{
	const struct fki_region *r = mem->region;
	fki_u64 pa = mem->cr3 & X86_ADDRESS_MASK;
	fki_u64 remaining;

	if (va < X86_KERNEL_BASE || va >= LINUX64_X86_HOST_VA_START)
		return -EFAULT;
	if (mem->bootstrap_size) {
		*offset = va - X86_BOOT_VA_BASE;
		if (*offset >= mem->bootstrap_size || *offset >= r->size)
			return -EFAULT;
		*span = mem->bootstrap_size - *offset;
	} else {
		for (unsigned int shift = 39; ; shift -= 9) {
			const volatile fki_u64 *table;
			fki_u64 entry;

			if (r->size < X86_PAGE_SIZE || pa < r->pa || pa - r->pa > r->size - X86_PAGE_SIZE)
				return -EFAULT;
			table = (const void *)((const unsigned char *)r->va + (pa - r->pa));
			entry = table[(va >> shift) & 511];
			if (!(entry & X86_PRESENT) || (write && !(entry & X86_WRITABLE)))
				return -EFAULT;
			pa = entry & X86_ADDRESS_MASK;
			if (shift == 12 || (shift < 39 && (entry & X86_LARGE_PAGE))) {
				fki_u64 page_size = 1ULL << shift;
				fki_u64 in_page = va & (page_size - 1);

				pa = (pa & ~(page_size - 1)) + in_page;
				*span = page_size - in_page;
				break;
			}
			if (entry & X86_LARGE_PAGE)
				return -EFAULT;
		}
		if (pa < r->pa || pa - r->pa >= r->size)
			return -EFAULT;
		*offset = pa - r->pa;
	}
	remaining = r->size - *offset;
	if (*span > remaining)
		*span = remaining;
	return 0;
}

struct x86_alias_pages {
	const struct x86_guest_memory *mem;
	unsigned long base;
	int write;
};

static int alias_page(void *context, unsigned int index, fki_u64 *offset)
{
	struct x86_alias_pages *pages = context;
	unsigned long span;
	int err = guest_span(pages->mem, pages->base + (unsigned long)index * X86_PAGE_SIZE,
	    pages->write, offset, &span);

	if (err)
		return err;
	return span >= X86_PAGE_SIZE ? 0 : -EFAULT;
}

int x86_guest_map(const struct x86_guest_memory *mem, unsigned long va,
    unsigned long size, int write, struct x86_guest_alias *alias)
{
	fki_u64 offset;
	unsigned long span;
	int err;

	*alias = (struct x86_guest_alias){0};
	if (!size)
		return 0;
	if (va >= LINUX64_X86_HOST_VA_START || size > LINUX64_X86_HOST_VA_START - va ||
	    size > mem->region->size)
		return -EFAULT;
	err = guest_span(mem, va, write, &offset, &span);
	if (err)
		return err;
	if (size <= span) {
		alias->ptr = (unsigned char *)mem->region->va + offset;
		return 0;
	}

	unsigned long in_page = va & X86_PAGE_MASK;
	unsigned int count = (size + in_page + X86_PAGE_MASK) / X86_PAGE_SIZE;
	struct x86_alias_pages pages = { mem, va - in_page, write };

	err = fki_region_alias(mem->region, count, write, alias_page, &pages, &alias->mapping);
	if (err)
		return err;
	alias->ptr = (unsigned char *)alias->mapping + in_page;
	return 0;
}

void x86_guest_unmap(struct x86_guest_alias *alias)
{
	if (alias->mapping)
		fki_region_unalias(alias->mapping);
}

int x86_guest_string(const struct x86_guest_memory *mem, unsigned long va,
    char *dest, unsigned long capacity)
{
	while (capacity > 1) {
		fki_u64 offset;
		unsigned long span;
		int err = guest_span(mem, va, 0, &offset, &span);
		const char *src;

		if (err)
			return err;
		src = (const char *)mem->region->va + offset;
		if (span > capacity - 1)
			span = capacity - 1;
		for (unsigned long i = 0; i < span; i++) {
			*dest = src[i];
			if (!*dest)
				return 0;
			dest++;
		}
		capacity -= span;
		va += span;
	}
	if (capacity)
		*dest = '\0';
	return 0;
}
