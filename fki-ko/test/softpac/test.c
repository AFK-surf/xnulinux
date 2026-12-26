// SPDX-License-Identifier: GPL-2.0-only
/*
 * Deterministic host-side unit tests for fki_arm64.c's soft_pac emulation, user-page preparation/lookup/forget,
 * kernel text rewrite + rollback, and die() trap handling (ASan + UBSan).
 */
#include "host.h"
#include "softpac_impl.c"

static int bad;
#define CK(ok, ...) do { if (!(ok)) { printf("FAIL:%d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); bad = 1; } } while (0)

static bool host_hw_pac;
static bool host_preemptible;
static u64 host_isar1;
static int icache_flushes;
static unsigned long last_flush_start, last_flush_end;
static int kp_fail_die;
static int xa_fail_after = -1, xa_insert_calls;
static int xa_erase_calls;
static int cfk_fail;

bool system_supports_address_auth(void) { return host_hw_pac; }
bool preemptible(void) { return host_preemptible; }
u64 read_sysreg_s(int reg) { (void)reg; return host_isar1; }

void flush_icache_range(unsigned long start, unsigned long end)
{
	icache_flushes++;
	last_flush_start = start;
	last_flush_end = end;
}

long copy_from_kernel_nofault(void *dst, const void *src, size_t size)
{
	if (cfk_fail || !src)
		return -EFAULT;
	memcpy(dst, src, size);
	return 0;
}

int register_kprobe(struct kprobe *kp)
{
	if (kp_fail_die && kp->symbol_name && !strcmp(kp->symbol_name, "die"))
		return -ENOENT;
	return 0;
}
void unregister_kprobe(struct kprobe *kp) { (void)kp; }

int xa_insert(struct xarray *xa, unsigned long index, void *entry, int gfp)
{
	(void)gfp;
	xa_insert_calls++;
	if (xa_fail_after >= 0 && xa_insert_calls > xa_fail_after)
		return -ENOMEM;
	for (size_t i = 0; i < xa->len; i++)
		if (xa->items[i].index == index)
			return -EBUSY;
	if (xa->len == xa->cap) {
		size_t ncap = xa->cap ? xa->cap * 2 : 16;
		struct xa_entry *n = realloc(xa->items, ncap * sizeof(*n));
		if (!n)
			return -ENOMEM;
		xa->items = n;
		xa->cap = ncap;
	}
	xa->items[xa->len++] = (struct xa_entry){ index, entry };
	return 0;
}

void *xa_load(struct xarray *xa, unsigned long index)
{
	for (size_t i = 0; i < xa->len; i++)
		if (xa->items[i].index == index)
			return xa->items[i].val;
	return NULL;
}

void *xa_erase(struct xarray *xa, unsigned long index)
{
	xa_erase_calls++;
	for (size_t i = 0; i < xa->len; i++) {
		if (xa->items[i].index == index) {
			void *v = xa->items[i].val;
			xa->items[i] = xa->items[--xa->len];
			return v;
		}
	}
	return NULL;
}

void xa_destroy(struct xarray *xa)
{
	free(xa->items);
	xa->items = NULL;
	xa->len = xa->cap = 0;
}

static int fallback_fault_calls;
static int fake_fault_handler(unsigned long far, unsigned long esr, void *regs)
{
	(void)far; (void)esr; (void)regs;
	fallback_fault_calls++;
	return 1;
}

static void reset(void)
{
	fki_fault_unregister();
	xa_destroy(&fki_pac_text);
	xa_destroy(&fki_pac_user_text);
	memset(&fki_soft_keys, 0, sizeof(fki_soft_keys));
	soft_pac = true;
	host_hw_pac = false;
	host_preemptible = false;
	host_isar1 = 0x1234000056780000ULL | (0x22ULL << 4) | (0x33ULL << 24);
	icache_flushes = 0;
	last_flush_start = last_flush_end = 0;
	kp_fail_die = 0;
	xa_fail_after = -1;
	xa_insert_calls = 0;
	xa_erase_calls = 0;
	cfk_fail = 0;
	fallback_fault_calls = 0;
}

/* ---- tests ---- */

static void test_caps(void)
{
	reset();
	host_hw_pac = true; soft_pac = true;
	CK((fki_caps() & (FKI_CAP_PAC | FKI_CAP_SOFT_PAC)) == FKI_CAP_PAC, "hw PAC takes precedence");
	host_hw_pac = false; soft_pac = false;
	CK((fki_caps() & (FKI_CAP_PAC | FKI_CAP_SOFT_PAC)) == 0, "no PAC without soft_pac");
	host_hw_pac = false; soft_pac = true;
	CK((fki_caps() & (FKI_CAP_PAC | FKI_CAP_SOFT_PAC)) == FKI_CAP_SOFT_PAC, "soft_pac sets FKI_CAP_SOFT_PAC");
}

static void test_sysreg_and_emulate_regs(void)
{
	reset();
	struct pt_regs r = { .pc = 0x1000, .pstate = 0x5 /* EL1h */ };

	CK(fki_pac_emulate_regs(NULL, 0xd5380620U, 48, 0, 0) == -EINVAL, "null regs");

	/* MRS x3, ID_AA64ISAR1_EL1 (0xd5380623) */
	CK(fki_pac_emulate_regs(&r, 0xd5380623U, 48, 0, 0) == 0, "MRS ID_AA64ISAR1_EL1");
	u64 want_isar1 = (host_isar1 & ~((0xffULL << 4) | (0xffULL << 24))) | (1ULL << 8) | (1ULL << 28);
	CK(r.regs[3] == want_isar1 && r.pc == 0x1004, "ISAR1 masks APA/API/GPA/GPI and sets API=1 GPI=1");

	/* MRS xzr, ID_AA64ISAR1_EL1 (xt == 31) advances PC without writing regs */
	CK(fki_pac_emulate_regs(&r, 0xd538063fU, 48, 0, 0) == 0 && r.pc == 0x1008, "MRS xzr");

	/* Reject user_mode, preemptible, !soft_pac, hw_pac */
	r.pstate = 0; /* EL0 */
	CK(fki_pac_emulate_regs(&r, 0xd5380623U, 48, 0, 0) == -EOPNOTSUPP, "sysreg rejected in user_mode");
	r.pstate = 0x5;
	host_preemptible = true;
	CK(fki_pac_emulate_regs(&r, 0xd5380623U, 48, 0, 0) == -EOPNOTSUPP, "sysreg rejected when preemptible");
	host_preemptible = false;

	/* Round-trip all 10 PAC key registers (AP{I,D}{A,B}Key{Lo,Hi} + APGAKey{Lo,Hi}) */
	static const u32 msr_base[10] = {
		0xd5182100U, 0xd5182120U, 0xd5182140U, 0xd5182160U,
		0xd5182200U, 0xd5182220U, 0xd5182240U, 0xd5182260U,
		0xd5182300U, 0xd5182320U,
	};
	for (unsigned int i = 0; i < 10; i++) {
		u64 val = 0x1111000000000000ULL + i * 0x101ULL;
		r.regs[2] = val;
		CK(fki_pac_emulate_regs(&r, msr_base[i] | 2U, 48, 0, 0) == 0, "MSR key %u", i);
		r.regs[4] = 0;
		CK(fki_pac_emulate_regs(&r, (msr_base[i] | 0x00200000U) | 4U, 48, 0, 0) == 0 && r.regs[4] == val,
		   "MRS key %u roundtrip", i);
	}
	/* MSR with xzr zeroes the key */
	CK(fki_pac_emulate_regs(&r, msr_base[0] | 31U, 48, 0, 0) == 0 && fki_soft_keys.ia[0] == 0, "MSR xzr zeroes key");

	/* Invalid va_bits and preemptible for PAC execution */
	CK(fki_pac_emulate_regs(&r, 0xdac10020U, 31, 0, 0) == -EINVAL, "va_bits < 32");
	CK(fki_pac_emulate_regs(&r, 0xdac10020U, 56, 0, 0) == -EINVAL, "va_bits > 55");
	host_preemptible = true;
	CK(fki_pac_emulate_regs(&r, 0xdac10020U, 48, 0, 0) == -EINVAL, "exec rejected when preemptible");
	host_preemptible = false;

	/* LDRAA returns 1 (PAC_MEMORY_ACCESS) without mutating regs */
	u64 pc_before = r.pc;
	r.regs[1] = 0x10000;
	CK(fki_pac_emulate_regs(&r, 0xf8600420U, 48, 0, 0) == 1 && r.pc == pc_before, "LDRAA returns 1 untouched");
}

static void test_pointer_and_emulate_user(void)
{
	reset();
	fki_u64 out = 0;
	fki_u64 tcr48 = 16; /* T0SZ=16 -> va_bits=48 */

	CK(fki_pac_pointer(0x1234, 0x5678, PAC_DB + 1, 0, tcr48, &out) == -EINVAL, "invalid key");
	CK(fki_pac_pointer(0x1234, 0x5678, PAC_IA, 0, tcr48, NULL) == -EINVAL, "null result");
	CK(fki_pac_pointer(0x1234, 0x5678, PAC_IA, 0, 5 /* va_bits=59 */, &out) == -EINVAL, "bad user_tcr");
	CK(fki_pac_pointer(0x1234, 0x5678, PAC_IA, 0, tcr48, &out) == 0 && out == 0x1234, "unsigned pointer passthrough");

	struct fki_utcb_regs ur = { .pc = 0x4000, .sp = 0x8000 };
	struct fki_pac_user_load load = { 0 };
	CK(fki_pac_emulate_user(NULL, 0xd65f0bffU, tcr48, &load) == -EINVAL, "null utcb regs");
	ur.x[30] = 0x5000;
	CK(fki_pac_emulate_user(&ur, 0xd65f0bffU /* RETAA */, tcr48, NULL) == 0 && ur.pc == 0x5000, "RETAA updates pc");
	ur.x[1] = 0x20000;
	CK(fki_pac_emulate_user(&ur, 0xf8600420U /* LDRAA x0,[x1,#-4096] */, tcr48, NULL) == -EINVAL, "LDRAA requires load out");
	CK(fki_pac_emulate_user(&ur, 0xf8600420U, tcr48, &load) == 1 &&
	   load.address == 0x1f000 && load.rt == 0 && load.rn == 1 && !load.writeback && ur.pc == 0x5000,
	   "LDRAA reports load target without mutating regs");
	/* Sysreg instructions are unhandled in user mode */
	CK(fki_pac_emulate_user(&ur, 0xd5380620U, tcr48, &load) == -EOPNOTSUPP, "sysreg rejected in emulate_user");
}

static void test_user_page_prepare_lookup_forget(void)
{
	static u32 src[FKI_PAC_PAGE_WORDS] __attribute__((aligned(4096)));
	static u32 shd[FKI_PAC_PAGE_WORDS] __attribute__((aligned(4096)));
	static u32 orig[FKI_PAC_PAGE_WORDS] __attribute__((aligned(4096)));
	unsigned int insn = 0;

	reset();
	memset(src, 0, sizeof(src));
	memset(shd, 0, sizeof(shd));
	memset(orig, 0, sizeof(orig));

	/* Validation errors */
	CK(fki_pac_prepare_user_page(NULL, shd, orig) == -EINVAL, "null source");
	CK(fki_pac_prepare_user_page((char *)src + 4, shd, orig) == -EINVAL, "unaligned source");
	CK(fki_pac_prepare_user_page(src, src, orig) == -EINVAL, "aliased source==shadow");
	CK(fki_pac_prepare_user_page(src, shd, shd) == -EINVAL, "aliased shadow==orig");
	soft_pac = false;
	CK(fki_pac_prepare_user_page(src, shd, orig) == -EOPNOTSUPP, "soft_pac off");
	soft_pac = true;

	/* Zero PAC words -> returns 0, no icache flush */
	for (unsigned int i = 0; i < FKI_PAC_PAGE_WORDS; i++)
		src[i] = 0xd503201fU; /* NOP */
	CK(fki_pac_prepare_user_page(src, shd, orig) == 0 && icache_flushes == 0 && fki_pac_user_text.len == 0,
	   "no PAC instructions returns 0");

	/* Unsupported ERETAA -> -EOPNOTSUPP */
	src[10] = 0xd69f0bffU;
	CK(fki_pac_prepare_user_page(src, shd, orig) == -EOPNOTSUPP && icache_flushes == 0, "ERETAA rejected");

	/* Valid page with 2 PAC instructions */
	src[10] = 0xd503233fU; /* PACIASP */
	src[200] = 0xd65f0bffU; /* RETAA */

	/* Mid-page xa_insert OOM rolls back first entry */
	xa_fail_after = 1;
	xa_insert_calls = 0;
	CK(fki_pac_prepare_user_page(src, shd, orig) == -ENOMEM && fki_pac_user_text.len == 0 && icache_flushes == 0,
	   "xa_insert OOM rolls back cleanly");
	xa_fail_after = -1;

	/* Normal prepare */
	CK(fki_pac_prepare_user_page(src, shd, orig) == 2 && icache_flushes == 1 &&
	   last_flush_start == (unsigned long)shd && last_flush_end == (unsigned long)shd + PAGE_SIZE &&
	   shd[10] == FKI_PAC_BRK && shd[200] == FKI_PAC_BRK && fki_pac_user_text.len == 2,
	   "prepare rewrites and flushes icache");

	/* Lookup with high bits in user_pc, non-PAC offset, and unaligned pc */
	CK(fki_pac_user_instruction(shd, 0x100000000ULL + 10 * 4, &insn) == 0 && insn == 0xd503233fU, "lookup word 10");
	CK(fki_pac_user_instruction(shd, 0x100000000ULL + 200 * 4, &insn) == 0 && insn == 0xd65f0bffU, "lookup word 200");
	CK(fki_pac_user_instruction(shd, 0x100000000ULL + 11 * 4, &insn) == -ENOENT, "non-PAC word returns -ENOENT");
	CK(fki_pac_user_instruction(shd, 0x100000002ULL, &insn) == -EINVAL, "unaligned user_pc");
	CK(fki_pac_user_instruction(NULL, 0, &insn) == -EINVAL, "null shadow lookup");

	/* Re-preparing same shadow with a colliding source fails -EBUSY without mutating shadow/orig or prior entries */
	static u32 src2[FKI_PAC_PAGE_WORDS] __attribute__((aligned(4096)));
	for (unsigned int i = 0; i < FKI_PAC_PAGE_WORDS; i++)
		src2[i] = 0xd503201fU;
	src2[5] = 0xd503237fU;  /* new PAC at word 5 */
	src2[10] = 0xd503237fU; /* collides at word 10 */
	CK(fki_pac_prepare_user_page(src2, shd, orig) == -EBUSY && fki_pac_user_text.len == 2 &&
	   shd[5] == 0xd503201fU && orig[5] == 0 && orig[10] == 0xd503233fU,
	   "colliding prepare rolls back word 5 and leaves shadow/orig untouched");

	/* Forget clears all entries for shadow */
	fki_pac_forget_user_page(shd);
	CK(fki_pac_user_text.len == 0 && fki_pac_user_instruction(shd, 10 * 4, &insn) == -ENOENT, "forget erases page");

	/* NULL and unaligned forget are no-ops (0 xa_erase calls) */
	xa_erase_calls = 0;
	fki_pac_forget_user_page(NULL);
	fki_pac_forget_user_page((char *)shd + 4);
	CK(xa_erase_calls == 0, "NULL and unaligned forget return early");
}

static void test_rewrite_text_and_die_pre(void)
{
	static u32 text[16] __attribute__((aligned(4096)));
	static u32 unmodified[4] __attribute__((aligned(4096)));

	reset();
	unsigned long lo = (unsigned long)text;
	unsigned long hi = lo + sizeof(text);

	/* !soft_pac is a no-op returning 0 */
	soft_pac = false;
	CK(fki_pac_rewrite_text(text, sizeof(text), 48, 0, 0) == 0, "rewrite no-op when !soft_pac");
	soft_pac = true;

	/* Validation without fault registration */
	CK(fki_pac_rewrite_text(text, 0, 48, 0, 0) == -EINVAL, "size==0");
	CK(fki_pac_rewrite_text(text, 6, 48, 0, 0) == -EINVAL, "unaligned size");
	CK(fki_pac_rewrite_text(text, sizeof(text), 31, 0, 0) == -EINVAL, "bad va_bits");
	CK(fki_pac_rewrite_text(text, sizeof(text), 48, 0, 0) == -EINVAL, "before fault_register");

	/* Register with die kprobe failing -> rewrite rejected */
	kp_fail_die = 1;
	CK(fki_fault_register(lo, hi, fake_fault_handler) == 0, "register without die");
	CK(fki_pac_rewrite_text(text, sizeof(text), 48, 0, 0) == -EINVAL, "rewrite requires die probe");
	fki_fault_unregister();
	kp_fail_die = 0;

	/* Register normally */
	CK(fki_fault_register(lo, hi, fake_fault_handler) == 0, "register with die");
	CK(fki_pac_rewrite_text(text, sizeof(text) + 4, 48, 0, 0) == -EINVAL, "size past fault_hi");

	/* Unsupported LDRAA after a trapping insn rolls back xa_insert and leaves text unchanged */
	memset(text, 0, sizeof(text));
	text[0] = 0xd5182102U; /* MSR APIAKeyLo_EL1, x2 (needs trap) */
	text[1] = 0xf8600420U; /* LDRAA (unsupported in kernel rewrite) */
	CK(fki_pac_rewrite_text(text, 8, 48, 0, 0) == -EOPNOTSUPP &&
	   fki_pac_text.len == 0 && text[0] == 0xd5182102U && icache_flushes == 0,
	   "LDRAA rolls back trap entries and preserves text");

	/* OOM on second trapping insn rolls back cleanly */
	text[0] = 0xd5182102U; /* MSR APIAKeyLo_EL1, x2 */
	text[1] = 0xd5380623U; /* MRS x3, ID_AA64ISAR1_EL1 */
	xa_fail_after = 1;
	xa_insert_calls = 0;
	CK(fki_pac_rewrite_text(text, 8, 48, 0, 0) == -ENOMEM &&
	   fki_pac_text.len == 0 && text[0] == 0xd5182102U && text[1] == 0xd5380623U,
	   "xa_insert OOM rolls back rewrite");
	xa_fail_after = -1;

	/* Valid mixed rewrite: plain-equivalent + trapping instructions */
	text[0] = 0xd5182102U; /* MSR APIAKeyLo_EL1, x2 -> FKI_PAC_BRK */
	text[1] = 0xd65f0bffU; /* RETAA -> plain RET (0xd65f03c0) */
	text[2] = 0x9adf3041U; /* PACGA x1, x2, sp -> FKI_PAC_BRK */
	text[3] = 0xd5380623U; /* MRS x3, ID_AA64ISAR1_EL1 -> FKI_PAC_BRK */
	CK(fki_pac_rewrite_text(text, 16, 48, 1, 1) == 0 && icache_flushes == 1 && fki_pac_text.len == 3 &&
	   text[0] == FKI_PAC_BRK && text[1] == 0xd65f03c0U && text[2] == FKI_PAC_BRK && text[3] == FKI_PAC_BRK,
	   "valid rewrite installs traps and plain equivalents");

	/* Simulate die() kprobe on BRK64 at text[0] (MSR APIAKeyLo_EL1, x2) */
	struct pt_regs fault_regs = { .pc = (u64)(uintptr_t)&text[0], .pstate = 0x5 };
	fault_regs.regs[2] = 0xdeadbeefcafebabeULL;
	struct pt_regs kregs = { .regs = { 0, (u64)(uintptr_t)&fault_regs,
					   (ESR_ELx_EC_BRK64 << ESR_ELx_EC_SHIFT) | FKI_PAC_BRK_IMM } };
	kregs.regs[30] = 0x9999;
	CK(fki_die_pre(&fki_die_kp, &kregs) == 1 && kregs.pc == 0x9999 &&
	   fault_regs.pc == (u64)(uintptr_t)&text[1] && fki_soft_keys.ia[0] == 0xdeadbeefcafebabeULL &&
	   fallback_fault_calls == 0, "die_pre handles BRK64 trap");

	/* Simulate die() kprobe on BRK64 at text[2] (PACGA x1, x2, sp -> 0 under unsigned keys) */
	fault_regs.pc = (u64)(uintptr_t)&text[2];
	fault_regs.regs[1] = 0x12345678ULL;
	kregs.pc = 0;
	CK(fki_die_pre(&fki_die_kp, &kregs) == 1 && kregs.pc == 0x9999 &&
	   fault_regs.regs[1] == 0 && fault_regs.pc == (u64)(uintptr_t)&text[3],
	   "die_pre handles PACGA sp trap");

	/* Unmodified text path (ESR_ELx_EC_UNKNOWN, corecrypto) */
	fki_fault_unregister();
	CK(fki_pac_text.len == 0 && fki_pac_user_text.len == 0, "fault_unregister destroys xarrays");

	unmodified[0] = 0xd5380625U; /* MRS x5, ID_AA64ISAR1_EL1 */
	CK(fki_fault_register((unsigned long)unmodified, (unsigned long)(unmodified + 4), fake_fault_handler) == 0,
	   "register unmodified range");
	fault_regs = (struct pt_regs){ .pc = (u64)(uintptr_t)&unmodified[0], .pstate = 0x5 };
	kregs = (struct pt_regs){ .regs = { 0, (u64)(uintptr_t)&fault_regs, ESR_ELx_EC_UNKNOWN << ESR_ELx_EC_SHIFT } };
	kregs.regs[30] = 0x8888;
	CK(fki_die_pre(&fki_die_kp, &kregs) == 1 && kregs.pc == 0x8888 &&
	   fault_regs.pc == (u64)(uintptr_t)&unmodified[1] && fallback_fault_calls == 0,
	   "die_pre emulates EC_UNKNOWN PAC in unmodified text");

	/* Outside range or user_mode returns 0 */
	fault_regs.pc = 0x1000;
	CK(fki_die_pre(&fki_die_kp, &kregs) == 0, "outside fault range ignored");
	fault_regs.pc = (u64)(uintptr_t)&unmodified[0];
	fault_regs.pstate = 0;
	CK(fki_die_pre(&fki_die_kp, &kregs) == 0, "user_mode ignored");

	fki_fault_unregister();
}

int main(void)
{
	test_caps();
	test_sysreg_and_emulate_regs();
	test_pointer_and_emulate_user();
	test_user_page_prepare_lookup_forget();
	test_rewrite_text_and_die_pre();
	printf("fki softpac: %s\n", bad ? "FAILED" : "pass");
	return bad;
}
