// SPDX-License-Identifier: GPL-2.0-only
/* Unit tests for the top foreign window section of ../../fki_arm64.c (ASan + UBSan). */
#include "host.h"

unsigned long host_page_size = SZ_4K;
u64 host_tcr_el1 = TCR_TG1_4K | TCR_T1SZ(48), host_ttbr1_el1;
int host_tlbi_count;

static u64 l0_table[512] __attribute__((aligned(4096)));
static u64 existing_l1[512] __attribute__((aligned(4096)));
static u64 alloc_l1_buf[512] __attribute__((aligned(4096)));

static const u64 L0_PA = 0x10000000ULL, EXISTING_L1_PA = 0x20000000ULL, ALLOC_L1_PA = 0x30000000ULL;
static const unsigned long VA = 0xffffffe000000000UL;
static const unsigned long VA_L0_510 = 0xffffff0000000000UL;

static struct mm_struct fake_init_mm, *p_init_mm;
static pgd_t *p_swapper_pg_dir;
static int (*p_pud_alloc)(struct mm_struct *, p4d_t *, unsigned long);
static u64 fake_voff, *p_kimage_voffset;

static int missing_syms, bad_voff, pud_alloc_ret, pud_alloc_skip_install, pud_alloc_calls;
static struct mm_struct *last_mm;
static p4d_t *last_p4d;
static unsigned long last_addr;

static int host_pud_alloc(struct mm_struct *mm, p4d_t *p4d, unsigned long addr)
{
	pud_alloc_calls++;
	last_mm = mm;
	last_p4d = p4d;
	last_addr = addr;
	if (pud_alloc_ret)
		return pud_alloc_ret;
	if (!pud_alloc_skip_install) {
		memset(alloc_l1_buf, 0, sizeof(alloc_l1_buf));
		p4d->pgd.pgd = ALLOC_L1_PA | P4D_TYPE_TABLE | P4D_TABLE_UXN;
	}
	return 0;
}

static int fki_resolve(void)
{
	p_init_mm = missing_syms ? NULL : &fake_init_mm;
	p_swapper_pg_dir = (pgd_t *)l0_table;
	p_pud_alloc = missing_syms ? NULL : host_pud_alloc;
	fake_voff = (u64)(unsigned long)l0_table - L0_PA + (bad_voff ? 0x1000ULL : 0);
	p_kimage_voffset = &fake_voff;
	return 0;
}

void *host_phys_to_virt(u64 pa)
{
	if (pa == L0_PA) return l0_table;
	if (pa == EXISTING_L1_PA) return existing_l1;
	if (pa == ALLOC_L1_PA) return alloc_l1_buf;
	return NULL;
}

#include "window_impl.c"

static int bad;
#define CK(ok, ...) do { if (!(ok)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); bad = 1; } } while (0)

static void reset(void)
{
	memset(l0_table, 0, sizeof(l0_table));
	memset(existing_l1, 0, sizeof(existing_l1));
	fake_init_mm.pgd = (pgd_t *)l0_table;
	host_page_size = SZ_4K;
	host_tcr_el1 = TCR_TG1_4K | TCR_T1SZ(48);
	host_ttbr1_el1 = L0_PA;
	missing_syms = bad_voff = pud_alloc_ret = pud_alloc_skip_install = pud_alloc_calls = 0;
	host_tlbi_count = 0;
	last_mm = NULL; last_p4d = NULL; last_addr = 0;
}

int main(void)
{
	unsigned long long *l1 = NULL;
	fki_u64 pa = 0;

	/* 1. Empty top L0[511] -> Linux allocates PUD, second call reuses it without reallocating. */
	reset();
	CK(fki_window_l1(VA, &l1, &pa) == 0 && l1 == alloc_l1_buf && pa == ALLOC_L1_PA, "empty alloc");
	CK(pud_alloc_calls == 1 && last_mm == &fake_init_mm &&
	   last_p4d == (p4d_t *)&l0_table[511] && last_addr == VA, "pud_alloc args");
	CK(fki_window_l1(VA, &l1, &pa) == 0 && l1 == alloc_l1_buf && pa == ALLOC_L1_PA &&
	   pud_alloc_calls == 1, "reuse allocated L1");
	fki_window_set(&l1[384], 0x40000003ULL);
	fki_window_set(&l1[384], 0);
	CK(l1[384] == 0 && host_tlbi_count == 2, "window_set and tlbi");

	/* 2. Existing L1 -> returned unchanged without calling __pud_alloc. */
	reset();
	u64 orig = EXISTING_L1_PA | P4D_TYPE_TABLE | P4D_TABLE_UXN;
	l0_table[511] = orig;
	CK(fki_window_l1(VA, &l1, &pa) == 0 && l1 == existing_l1 && pa == EXISTING_L1_PA &&
	   pud_alloc_calls == 0 && l0_table[511] == orig, "existing L1 untouched");

	/* 3. Conflict: non-table L0 entry -> -EBUSY; empty non-top L0[510] -> -EOPNOTSUPP. */
	reset();
	l0_table[511] = 0x12340001ULL;
	CK(fki_window_l1(VA, &l1, &pa) == -EBUSY && pud_alloc_calls == 0, "non-table -EBUSY");

	reset();
	CK(fki_window_l1(VA_L0_510, &l1, &pa) == -EOPNOTSUPP && pud_alloc_calls == 0, "non-top L0 refused");

	/* 4. Unsupported formats and invalid arguments. */
	reset();
	CK(fki_window_l1(VA, NULL, &pa) == -EINVAL && fki_window_l1(VA, &l1, NULL) == -EINVAL, "null args");
	CK(fki_window_l1(0x0000ffff00000000UL, &l1, &pa) == -EINVAL, "non-ttbr1 va");
	host_page_size = 16384;
	CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "16k page");
	host_page_size = SZ_4K;
	host_tcr_el1 = TCR_TG1_16K | TCR_T1SZ(48); CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "tg1 16k");
	host_tcr_el1 = TCR_TG1_64K | TCR_T1SZ(48); CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "tg1 64k");
	host_tcr_el1 = TCR_TG1_4K | TCR_T1SZ(39);  CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "t1sz 39");
	host_tcr_el1 = TCR_TG1_4K | TCR_T1SZ(52);  CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "t1sz 52");
	host_tcr_el1 = TCR_TG1_4K | TCR_T1SZ(48) | BIT_ULL(59); CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP, "lpa2 ds");

	/* 5. Failures: missing symbols, root mismatch, __pud_alloc OOM, missing post-install entry. */
	reset(); missing_syms = 1;
	CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP && pud_alloc_calls == 0, "missing symbols");
	reset(); bad_voff = 1;
	CK(fki_window_l1(VA, &l1, &pa) == -EOPNOTSUPP && pud_alloc_calls == 0, "root mismatch");
	reset(); pud_alloc_ret = -ENOMEM;
	CK(fki_window_l1(VA, &l1, &pa) == -ENOMEM && l0_table[511] == 0, "pud_alloc oom");
	reset(); pud_alloc_skip_install = 1;
	CK(fki_window_l1(VA, &l1, &pa) == -EIO && pud_alloc_calls == 1, "post-alloc empty -EIO");

	printf("fki window: %s\n", bad ? "FAILED" : "pass");
	return bad;
}
