/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal Linux arm64 stand-ins for testing fki_arm64.c's top foreign window in user space. */
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned long long u64;
typedef unsigned long long fki_u64;
typedef struct { u64 pgd; } pgd_t;
typedef struct { pgd_t pgd; } p4d_t;
#define __pgd(x) ((pgd_t){ (x) })

#define BIT_ULL(nr) (1ULL << (nr))
#define GENMASK_ULL(h, l) (((~0ULL) - (1ULL << (l)) + 1) & (~0ULL >> (63 - (h))))
#define SZ_4K 4096UL
#define SZ_16K 16384UL
#define EXPORT_SYMBOL(x)
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) do { *(volatile __typeof__(x) *)&(x) = (v); } while (0)

#define P4D_TYPE_MASK  3ULL
#define P4D_TYPE_TABLE 3ULL
#define P4D_TABLE_UXN  BIT_ULL(60)

#define TCR_T1SZ(x)     ((64ULL - (x)) << 16)
#define TCR_T1SZ_MASK   (0x3fULL << 16)
#define TCR_TG1_MASK    (3ULL << 30)
#define TCR_TG1_16K     (1ULL << 30)
#define TCR_TG1_4K      (2ULL << 30)
#define TCR_TG1_64K     (3ULL << 30)

extern unsigned long host_page_size;
#define PAGE_SIZE host_page_size
#define PAGE_SHIFT ((unsigned int)__builtin_ctzl(host_page_size))

struct mm_struct { pgd_t *pgd; };

static inline pgd_t *pgd_offset(struct mm_struct *mm, unsigned long addr)
{
	/* the 4-level layouts: 4K (L0 at bit 39, 512 entries) and 16K (L0 at bit 47, 2 entries) */
	return mm->pgd + (host_page_size == SZ_4K ? (addr >> 39) & 511 : (addr >> 47) & 1);
}

static inline p4d_t *p4d_offset(pgd_t *pgd, unsigned long addr)
{
	(void)addr;
	return (p4d_t *)pgd;
}

void *host_phys_to_virt(u64 pa);
#define phys_to_virt(pa) host_phys_to_virt(pa)

extern u64 host_tcr_el1, host_ttbr1_el1;
#define read_sysreg(r) host_##r

extern int host_tlbi_count;
#define dsb(opt) do { (void)#opt; } while (0)
#define isb() do {} while (0)
#define __tlbi(op) do { (void)#op; host_tlbi_count++; } while (0)

#define pr_info(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define pr_err(fmt, ...)  do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
