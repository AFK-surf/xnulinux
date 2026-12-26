// SPDX-License-Identifier: GPL-2.0-only
/*
 * Foreign kernel interface, version 1: native arm64 (EL1) backend.
 */
#include "fki.h"
#include "fki_internal.h"
#include "pac_execute.h"
#include "pac_rewrite.h"
#include <linux/efi.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/irqflags.h>
#include <linux/kprobes.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pgtable.h>
#include <linux/preempt.h>
#include <linux/percpu.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/sizes.h>
#include <linux/smp.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/memremap.h>
#include <linux/vmalloc.h>
#include <linux/xarray.h>
#include <asm/cacheflush.h>
#include <asm/esr.h>
#include <asm/arch_timer.h>
#include <asm/barrier.h>
#include <asm/cpufeature.h>
#include <asm/neon.h>
#include <asm/pgtable-hwdef.h>
#include <asm/simd.h>
#include <asm/stacktrace.h>
#include <asm/sysreg.h>
#include <asm/tlbflush.h>
#include <asm/virt.h>

static bool soft_pac;
module_param(soft_pac, bool, 0444);
MODULE_PARM_DESC(soft_pac, "Run PAC code on hosts without the hardware: pointers are neither signed nor checked");

unsigned long fki_caps(void)
{
	unsigned long caps = FKI_CAP_EXEC_ONLY;

	if (system_supports_address_auth())
		caps |= FKI_CAP_PAC;
	else if (soft_pac)
		caps |= FKI_CAP_SOFT_PAC;
	return caps;
}
EXPORT_SYMBOL(fki_caps);

int fki_cpu_id(void)
{
	return smp_processor_id();
}
EXPORT_SYMBOL(fki_cpu_id);

/*
 * Out-of-tree form only: stock kernels do not export set_memory_x(). The in-tree FKI
 * patch calls it directly; here it is found once through kallsyms (via a kprobe).
 */
typedef int (*set_memory_fn)(unsigned long addr, int numpages);
typedef struct page *(*alloc_contig_fn)(unsigned long nr_pages, gfp_t gfp, int nid, nodemask_t *nodemask);
typedef void (*free_contig_fn)(unsigned long pfn, unsigned long nr_pages);
typedef int (*pud_alloc_fn)(struct mm_struct *mm, p4d_t *p4d, unsigned long address);
static alloc_contig_fn p_alloc_contig;
static free_contig_fn p_free_contig;
struct cma;
static struct cma **p_cma_area;	/* the default CMA area (cma= on the command line), if any */
static struct page *(*p_cma_alloc)(struct cma *, unsigned long, unsigned int, bool);	/* not exported on every kernel */
static bool (*p_cma_release)(struct cma *, const struct page *, unsigned long);
static set_memory_fn p_set_memory_x, p_set_memory_nx;
static unsigned long p_stext, p_end;
static u64 *p_kimage_voffset;
static struct mm_struct *p_init_mm;
static pgd_t *p_swapper_pg_dir;
static pud_alloc_fn p_pud_alloc;
static int (*p_efi_mem_type)(unsigned long);	/* the firmware's memory map: is the carve-out RAM at all */

static int fki_resolve(void)
{
	static unsigned long (*lookup)(const char *);
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };

	if (p_set_memory_x)
		return 0;
	if (!lookup) {
		if (register_kprobe(&kp))
			return -ENOENT;
		lookup = (void *)kp.addr;
		unregister_kprobe(&kp);
	}
	p_set_memory_x = (set_memory_fn)lookup("set_memory_x");
	p_alloc_contig = (alloc_contig_fn)lookup("alloc_contig_pages_noprof");
	if (!p_alloc_contig)
		p_alloc_contig = (alloc_contig_fn)lookup("alloc_contig_pages");
	p_free_contig = (free_contig_fn)lookup("free_contig_range");
	p_cma_area = (struct cma **)lookup("dma_contiguous_default_area");
	p_cma_alloc = (void *)lookup("cma_alloc");
	p_cma_release = (void *)lookup("cma_release");
	p_set_memory_nx = (set_memory_fn)lookup("set_memory_nx");
	p_stext = lookup("_stext");
	p_end = lookup("_end");
	p_kimage_voffset = (u64 *)lookup("kimage_voffset");
	p_init_mm = (struct mm_struct *)lookup("init_mm");
	p_swapper_pg_dir = (pgd_t *)lookup("swapper_pg_dir");
	p_pud_alloc = (pud_alloc_fn)lookup("__pud_alloc");
	p_efi_mem_type = (void *)lookup("efi_mem_type");
	return p_set_memory_x && p_set_memory_nx ? 0 : -ENOENT;
}

int fki_region_alloc(unsigned long size, struct fki_region *r)
{
	unsigned long n = PAGE_ALIGN(size) >> PAGE_SHIFT;
	void *va;
	int err;

	/* vmap() memory is never executable on current kernels; vmalloc + set_memory_x is (out-of-tree form). */
	err = fki_resolve();
	if (err)
		return err;
	va = vzalloc(n << PAGE_SHIFT);
	if (!va)
		return -ENOMEM;
	err = p_set_memory_x((unsigned long)va, n);
	if (err) {
		vfree(va);
		return err;
	}
	r->va = va;
	r->pa = page_to_phys(vmalloc_to_page(va));
	r->size = n << PAGE_SHIFT;
	r->handle = NULL;
	return 0;
}
EXPORT_SYMBOL(fki_region_alloc);

void fki_region_free(struct fki_region *r)
{
	p_set_memory_nx((unsigned long)r->va, r->size >> PAGE_SHIFT);
	vfree(r->va);
}
EXPORT_SYMBOL(fki_region_free);

static DEFINE_PER_CPU(struct fki_pac_keys, fki_soft_keys);

#define FKI_SCTLR_EN (SCTLR_ELx_ENIA | SCTLR_ELx_ENIB | SCTLR_ELx_ENDA | SCTLR_ELx_ENDB)

static __always_inline void keys_read(struct fki_pac_keys *k)
{
	if (!system_supports_address_auth()) {
		*k = *this_cpu_ptr(&fki_soft_keys);
		return;
	}

	k->ia[0] = read_sysreg_s(SYS_APIAKEYLO_EL1); k->ia[1] = read_sysreg_s(SYS_APIAKEYHI_EL1);
	k->ib[0] = read_sysreg_s(SYS_APIBKEYLO_EL1); k->ib[1] = read_sysreg_s(SYS_APIBKEYHI_EL1);
	k->da[0] = read_sysreg_s(SYS_APDAKEYLO_EL1); k->da[1] = read_sysreg_s(SYS_APDAKEYHI_EL1);
	k->db[0] = read_sysreg_s(SYS_APDBKEYLO_EL1); k->db[1] = read_sysreg_s(SYS_APDBKEYHI_EL1);
	k->ga[0] = read_sysreg_s(SYS_APGAKEYLO_EL1); k->ga[1] = read_sysreg_s(SYS_APGAKEYHI_EL1);
	k->sctlr_en = read_sysreg(sctlr_el1) & FKI_SCTLR_EN;
}

static __always_inline void keys_write(const struct fki_pac_keys *k)
{
	if (!system_supports_address_auth()) {
		*this_cpu_ptr(&fki_soft_keys) = *k;
		return;
	}

	write_sysreg_s(k->ia[0], SYS_APIAKEYLO_EL1); write_sysreg_s(k->ia[1], SYS_APIAKEYHI_EL1);
	write_sysreg_s(k->ib[0], SYS_APIBKEYLO_EL1); write_sysreg_s(k->ib[1], SYS_APIBKEYHI_EL1);
	write_sysreg_s(k->da[0], SYS_APDAKEYLO_EL1); write_sysreg_s(k->da[1], SYS_APDAKEYHI_EL1);
	write_sysreg_s(k->db[0], SYS_APDBKEYLO_EL1); write_sysreg_s(k->db[1], SYS_APDBKEYHI_EL1);
	write_sysreg_s(k->ga[0], SYS_APGAKEYLO_EL1); write_sysreg_s(k->ga[1], SYS_APGAKEYHI_EL1);
	sysreg_clear_set(sctlr_el1, FKI_SCTLR_EN, k->sctlr_en & FKI_SCTLR_EN);
	isb();
}

void fki_fpsimd_forget(void)
{
#ifdef scoped_ksimd	/* 6.19 on: kernel_neon_begin() takes the caller's buffer (the change that brought scoped_ksimd()) */
	struct user_fpsimd_state scratch;	/* where Linux would save a kernel-mode state over a context switch: none here */

	kernel_neon_begin(&scratch);
	kernel_neon_end(&scratch);
#else
	kernel_neon_begin();
	kernel_neon_end();
#endif
}

__attribute__((target("branch-protection=none"))) unsigned long fki_enter(const struct fki_pac_keys *foreign, struct fki_pac_keys *saved)
{
	unsigned long flags;

	fki_fpsimd_forget();
	preempt_disable();
	local_irq_save(flags);
	keys_read(saved);
	keys_write(foreign);
	return flags;
}
EXPORT_SYMBOL(fki_enter);

__attribute__((target("branch-protection=none"))) void fki_leave(unsigned long cookie, const struct fki_pac_keys *saved)
{
	keys_write(saved);
	local_irq_restore(cookie);
	preempt_enable();
}
EXPORT_SYMBOL(fki_leave);

__attribute__((target("branch-protection=none"))) int fki_pac_swap(const struct fki_pac_keys *load, struct fki_pac_keys *save)
{
	keys_read(save);
	keys_write(load);
	return 0;
}
EXPORT_SYMBOL(fki_pac_swap);

static int fki_pac_execute(struct pac_execution *state, unsigned int insn)
{
	const struct fki_pac_keys *keys;
	enum pac_result result;

	if (!soft_pac || system_supports_address_auth())
		return -EOPNOTSUPP;
	if (state->va_bits < 32 || state->va_bits > 55 || preemptible())
		return -EINVAL;

	keys = this_cpu_ptr(&fki_soft_keys);
	state->keys[PAC_IA] = (struct pac_key){keys->ia[0], keys->ia[1]};
	state->keys[PAC_IB] = (struct pac_key){keys->ib[0], keys->ib[1]};
	state->keys[PAC_DA] = (struct pac_key){keys->da[0], keys->da[1]};
	state->keys[PAC_DB] = (struct pac_key){keys->db[0], keys->db[1]};
	state->keys[PAC_GA] = (struct pac_key){keys->ga[0], keys->ga[1]};
	state->disabled_keys = PAC_UNSIGNED_KEYS;

	result = pac_execute(state, insn);
	if (result == PAC_EXECUTED)
		return 0;
	if (result == PAC_MEMORY_ACCESS)
		return 1;
	return result == PAC_AUTH_FAILED ? -EFAULT : -EOPNOTSUPP;
}

static int fki_pac_emulate_sysreg(struct pt_regs *regs, u32 insn,
				  enum pac_kind kind)
{
	unsigned int xt = insn & 31;
	unsigned long pc = instruction_pointer(regs);
	struct fki_pac_keys *keys;
	u64 *bank[PAC_KEY_COUNT];
	int reg;

	if (!soft_pac || system_supports_address_auth() || user_mode(regs) ||
	    preemptible())
		return -EOPNOTSUPP;

	if (kind == PAC_FEATURE_REGISTER) {
		/* Preserve native features and report our baseline IMPDEF PAC. */
		if (xt != 31) {
			u64 isar1 = read_sysreg_s(SYS_ID_AA64ISAR1_EL1);

			isar1 &= ~((0xffUL << 4) | (0xffUL << 24));
			regs->regs[xt] = isar1 | (1UL << 8) | (1UL << 28);
		}
	} else {
		keys = this_cpu_ptr(&fki_soft_keys);
		bank[PAC_IA] = keys->ia;
		bank[PAC_IB] = keys->ib;
		bank[PAC_DA] = keys->da;
		bank[PAC_DB] = keys->db;
		bank[PAC_GA] = keys->ga;
		reg = pac_key_register(insn);
		if (insn & 0x00200000U) {
			if (xt != 31)
				regs->regs[xt] = bank[reg / 2][reg % 2];
		} else {
			bank[reg / 2][reg % 2] = xt != 31 ? regs->regs[xt] : 0;
		}
	}

	instruction_pointer_set(regs, pc + 4);
	return 0;
}

int fki_pac_emulate_regs(void *context, unsigned int insn, unsigned int va_bits,
			 int tbi_instruction, int tbi_data)
{
	struct pt_regs *regs = context;
	struct pac_execution state = {
		.va_bits = va_bits,
		.tbi_instruction = tbi_instruction,
		.tbi_data = tbi_data,
	};
	enum pac_kind kind;
	int error;

	if (!regs)
		return -EINVAL;
	kind = pac_decode(insn);
	if (kind == PAC_KEY_REGISTER || kind == PAC_FEATURE_REGISTER)
		return fki_pac_emulate_sysreg(regs, insn, kind);
	state.sp = regs->sp;
	state.pc = instruction_pointer(regs);
	memcpy(state.x, regs->regs, sizeof(state.x));
	error = fki_pac_execute(&state, insn);
	if (error)
		return error;

	memcpy(regs->regs, state.x, sizeof(state.x));
	instruction_pointer_set(regs, state.pc);
	return 0;
}
EXPORT_SYMBOL(fki_pac_emulate_regs);

int fki_pac_pointer(fki_u64 value, fki_u64 modifier, unsigned int key,
		     int authenticate, fki_u64 user_tcr, fki_u64 *result)
{
	struct pac_execution state = {.x = {value, modifier}};
	unsigned int insn;
	int error;

	if (key > PAC_DB || !result)
		return -EINVAL;
	pac_user_address_format(&state, user_tcr);
	insn = 0xdac10020U | (key << 10) | (!!authenticate << 12);
	error = fki_pac_execute(&state, insn);
	if (!error)
		*result = state.x[0];
	return error;
}
EXPORT_SYMBOL(fki_pac_pointer);

int fki_pac_emulate_user(struct fki_utcb_regs *regs, unsigned int insn, fki_u64 user_tcr,
			 struct fki_pac_user_load *load)
{
	struct pac_execution state = {};
	int error;

	if (!regs)
		return -EINVAL;
	pac_user_address_format(&state, user_tcr);
	state.sp = regs->sp;
	state.pc = regs->pc;
	memcpy(state.x, regs->x, sizeof(state.x));
	error = fki_pac_execute(&state, insn);
	if (error == 1) {
		if (!load)
			return -EINVAL;
		load->address = state.memory.address;
		load->rt = state.memory.rt;
		load->rn = state.memory.rn;
		load->writeback = state.memory.writeback;
		return 1;
	}
	if (error)
		return error;
	memcpy(regs->x, state.x, sizeof(state.x));
	regs->pc = state.pc;
	return 0;
}
EXPORT_SYMBOL(fki_pac_emulate_user);

fki_u64 fki_counter_frequency(void)
{
	return arch_timer_get_cntfrq();
}
EXPORT_SYMBOL(fki_counter_frequency);

fki_u64 fki_counter(void)
{
	return __arch_counter_get_cntvct();
}
EXPORT_SYMBOL(fki_counter);

/* ---- foreign kernel faults ---- */

static unsigned long fki_fault_lo, fki_fault_hi;
static int (*fki_fault_handler)(unsigned long far, unsigned long esr, void *regs);

static int fki_fault_pre(struct kprobe *p, struct pt_regs *kregs)
{
	unsigned long far = kregs->regs[0], esr = kregs->regs[1];
	struct pt_regs *regs = (struct pt_regs *)kregs->regs[2];
	int (*h)(unsigned long, unsigned long, void *) = READ_ONCE(fki_fault_handler);

	if (!h || user_mode(regs))
		return 0;
	if ((far < fki_fault_lo || far >= fki_fault_hi) &&
	    (instruction_pointer(regs) < fki_fault_lo || instruction_pointer(regs) >= fki_fault_hi))
		return 0;
	if (h(far, esr, regs))
		return 0;
	instruction_pointer_set(kregs, kregs->regs[30]);	/* __do_kernel_fault returns at once */
	return 1;
}
NOKPROBE_SYMBOL(fki_fault_pre);

unsigned long fki_regs_pc(void *regs) { return instruction_pointer((struct pt_regs *)regs); }
EXPORT_SYMBOL(fki_regs_pc);
unsigned long fki_regs_lr(void *regs) { return ((struct pt_regs *)regs)->regs[30]; }
EXPORT_SYMBOL(fki_regs_lr);
unsigned long fki_regs_pstate(void *regs) { return ((struct pt_regs *)regs)->pstate; }
EXPORT_SYMBOL(fki_regs_pstate);
void fki_regs_set_pc(void *regs, unsigned long pc) { instruction_pointer_set((struct pt_regs *)regs, pc); }
EXPORT_SYMBOL(fki_regs_set_pc);
void fki_regs_set_reg(void *regs, unsigned int n, unsigned long v) { if (n < 31) ((struct pt_regs *)regs)->regs[n] = v; }
EXPORT_SYMBOL(fki_regs_set_reg);
unsigned long fki_regs_reg(void *regs, unsigned int n) { return n < 31 ? ((struct pt_regs *)regs)->regs[n] : 0; }
EXPORT_SYMBOL(fki_regs_reg);

static struct kprobe fki_fault_kp = { .symbol_name = "__do_kernel_fault", .pre_handler = fki_fault_pre };
static int fki_fault_registered;

static DEFINE_XARRAY(fki_pac_text);
static DEFINE_XARRAY(fki_pac_user_text);
static DEFINE_MUTEX(fki_pac_text_lock);
static int fki_die_registered;

int fki_pac_prepare_user_page(const void *source, void *shadow, void *original)
{
	unsigned long a = (unsigned long)source;
	unsigned long b = (unsigned long)shadow;
	unsigned long c = (unsigned long)original;
	const u32 *words = source;
	unsigned long base = b >> 2;
	int count, i, error;

	if (!soft_pac || system_supports_address_auth())
		return -EOPNOTSUPP;
	if (!a || !b || !c || !PAGE_ALIGNED(a | b | c) ||
	    PAGE_SIZE != 4096 || a == b || a == c || b == c)
		return -EINVAL;

	count = pac_user_page_count(source);
	if (count < 0)
		return -EOPNOTSUPP;
	if (count == 0)
		return 0;
	for (i = 0; i < FKI_PAC_PAGE_WORDS; ++i) {
		if (!pac_user_instruction(pac_decode(words[i])))
			continue;
		error = xa_insert(&fki_pac_user_text, base + i,
				  xa_mk_value(words[i]), GFP_ATOMIC);
		if (error) {
			while (i > 0) {
				--i;
				if (pac_user_instruction(pac_decode(words[i])))
					xa_erase(&fki_pac_user_text, base + i);
			}
			return error;
		}
	}
	pac_user_page_rewrite(source, shadow, original);
	flush_icache_range(b, b + PAGE_SIZE);
	return count;
}
EXPORT_SYMBOL(fki_pac_prepare_user_page);

void fki_pac_forget_user_page(const void *shadow)
{
	unsigned long base = (unsigned long)shadow >> 2;

	if (!shadow || !PAGE_ALIGNED((unsigned long)shadow))
		return;
	for (unsigned int i = 0; i < FKI_PAC_PAGE_WORDS; ++i)
		xa_erase(&fki_pac_user_text, base + i);
}
EXPORT_SYMBOL(fki_pac_forget_user_page);

int fki_pac_user_instruction(const void *shadow, fki_u64 user_pc, unsigned int *insn)
{
	unsigned long page = (unsigned long)shadow;
	unsigned long offset = user_pc & (PAGE_SIZE - 1);
	void *entry;

	if (!page || !PAGE_ALIGNED(page) || !insn || (offset & 3))
		return -EINVAL;
	entry = xa_load(&fki_pac_user_text, (page + offset) >> 2);
	if (!entry)
		return -ENOENT;
	*insn = xa_to_value(entry);
	return 0;
}
EXPORT_SYMBOL(fki_pac_user_instruction);

int fki_pac_rewrite_text(void *text, unsigned long size, unsigned int va_bits,
			 int tbi_instruction, int tbi_data)
{
	unsigned long start = (unsigned long)text;
	unsigned long format;
	u32 *words = text;
	unsigned long i, count = size / sizeof(*words);
	int error = 0;

	if (!soft_pac || system_supports_address_auth())
		return 0;
	if ((start | size) & 3 || !size || va_bits < 32 || va_bits > 55)
		return -EINVAL;

	mutex_lock(&fki_pac_text_lock);
	if (!fki_die_registered || start < fki_fault_lo || start >= fki_fault_hi ||
	    size > fki_fault_hi - start) {
		error = -EINVAL;
		goto out;
	}

	format = ((unsigned long)va_bits << 32) |
		 ((unsigned long)!!tbi_instruction << 38) |
		 ((unsigned long)!!tbi_data << 39);
	for (i = 0; i < count; ++i) {
		u32 insn = words[i];
		enum pac_kind kind = pac_decode(insn);

		if (kind == PAC_LOAD || kind == PAC_EXCEPTION_RETURN) {
			error = -EOPNOTSUPP;
			break;
		}
		if (!pac_needs_trap(insn))
			continue;
		error = xa_insert(&fki_pac_text, (start >> 2) + i,
				  xa_mk_value(format | insn), GFP_KERNEL);
		if (error)
			break;
	}
	if (error) {
		while (i > 0) {
			--i;
			if (pac_needs_trap(words[i]))
				xa_erase(&fki_pac_text, (start >> 2) + i);
		}
		goto out;
	}

	for (i = 0; i < count; ++i)
		words[i] = pac_needs_trap(words[i]) ? FKI_PAC_BRK : pac_plain(words[i]);
	flush_icache_range(start, start + size);
out:
	mutex_unlock(&fki_pac_text_lock);
	return error;
}
EXPORT_SYMBOL(fki_pac_rewrite_text);

static int fki_die_pre(struct kprobe *p, struct pt_regs *kregs)
{
	struct pt_regs *regs = (struct pt_regs *)kregs->regs[1];
	unsigned long esr = kregs->regs[2];
	int (*h)(unsigned long, unsigned long, void *) = READ_ONCE(fki_fault_handler);

	if (!h || !regs || user_mode(regs))
		return 0;
	if (instruction_pointer(regs) < fki_fault_lo || instruction_pointer(regs) >= fki_fault_hi)
		return 0;
	if (ESR_ELx_EC(esr) == ESR_ELx_EC_BRK64 &&
	    (esr & 0xffff) == FKI_PAC_BRK_IMM) {
		void *entry = xa_load(&fki_pac_text, instruction_pointer(regs) >> 2);

		if (entry) {
			unsigned long encoded = xa_to_value(entry);
			int error;

			error = fki_pac_emulate_regs(regs, (u32)encoded,
						 (encoded >> 32) & 63,
						 (encoded >> 38) & 1,
						 (encoded >> 39) & 1);
			if (error) {
				pr_err("fki: PAC trap at %px instruction %08x failed: %d\n",
				       (void *)instruction_pointer(regs), (u32)encoded, error);
				return 0;
			}
			goto handled;
		}
	}
	if (ESR_ELx_EC(esr) == ESR_ELx_EC_UNKNOWN) {	/* PAC in text that must keep its bytes (corecrypto's) */
		u32 insn;

		if (!copy_from_kernel_nofault(&insn, (void *)instruction_pointer(regs), sizeof(insn)) &&
		    pac_decode(insn) != PAC_NONE && !fki_pac_emulate_regs(regs, insn, 48, 0, 0))
			goto handled;
	}
	if (h(0, esr, regs))
		return 0;
handled:
	instruction_pointer_set(kregs, kregs->regs[30]);	/* die returns at once */
	return 1;
}
NOKPROBE_SYMBOL(fki_die_pre);
static struct kprobe fki_die_kp = { .symbol_name = "die", .pre_handler = fki_die_pre };
int fki_fault_register(unsigned long lo, unsigned long hi, int (*handler)(unsigned long far, unsigned long esr, void *regs))
{
	int err;

	if (fki_fault_registered)
		return -EBUSY;
	fki_fault_lo = lo;
	fki_fault_hi = hi;
	WRITE_ONCE(fki_fault_handler, handler);
	err = register_kprobe(&fki_fault_kp);
	if (err) {
		WRITE_ONCE(fki_fault_handler, NULL);
		return err;
	}
	fki_fault_registered = 1;
	fki_die_registered = register_kprobe(&fki_die_kp) == 0;	/* best effort */
	if (!fki_die_registered)
		pr_warn("fki: no die() probe: foreign non-abort exceptions oops\n");
	return 0;
}
EXPORT_SYMBOL(fki_fault_register);

void fki_fault_unregister(void)
{
	if (!fki_fault_registered)
		return;
	unregister_kprobe(&fki_fault_kp);
	if (fki_die_registered) {
		unregister_kprobe(&fki_die_kp);
		fki_die_registered = 0;
		memset(&fki_die_kp, 0, sizeof(fki_die_kp));
		fki_die_kp.symbol_name = "die";
		fki_die_kp.pre_handler = fki_die_pre;
	}
	mutex_lock(&fki_pac_text_lock);
	xa_destroy(&fki_pac_text);
	xa_destroy(&fki_pac_user_text);
	mutex_unlock(&fki_pac_text_lock);
	WRITE_ONCE(fki_fault_handler, NULL);
	fki_fault_registered = 0;
	memset(&fki_fault_kp, 0, sizeof(fki_fault_kp));
	fki_fault_kp.symbol_name = "__do_kernel_fault";
	fki_fault_kp.pre_handler = fki_fault_pre;
}
EXPORT_SYMBOL(fki_fault_unregister);

fki_u64 fki_phys_peek(fki_u64 pa)
{
	if (!pfn_valid(PHYS_PFN(pa)))
		return ~0ULL;
	return READ_ONCE(*(u64 *)phys_to_virt(pa & ~7ULL));
}
EXPORT_SYMBOL(fki_phys_peek);

/* ---- contiguous memory and the top foreign window ---- */

static unsigned long carve_base, carve_mb, reserve_mb;
module_param(carve_base, ulong, 0444);
module_param(carve_mb, ulong, 0444);
module_param(reserve_mb, ulong, 0444);
static struct page *resv_pg;
static unsigned long resv_cnt;
static bool resv_used, carve_used;

static void fki_reserve(void)
{
	unsigned long cnt = ALIGN(reserve_mb << 20, SZ_2M) >> PAGE_SHIFT;

	if (carve_mb)
		pr_info("fki: %lu MiB at %#lx for the foreign kernel's DRAM (outside the host's memory)\n", carve_mb, carve_base);
	if (!reserve_mb || fki_resolve() || !p_cma_area || !*p_cma_area || !p_cma_alloc)
		return;
	resv_pg = p_cma_alloc(*p_cma_area, cnt, get_order(SZ_2M), true);
	if (resv_pg)
		resv_cnt = cnt;
	pr_info("fki: %lu MiB for the foreign kernel's DRAM %s\n", reserve_mb, resv_pg ? "reserved" : "NOT reserved (CMA)");
}

static int fki_carve_check(unsigned long base, unsigned long len)
{
	unsigned long end = base + len;

	if (end < base) {
		pr_err("fki: carve-out [%#lx, %#lx) overflows physical address space\n", base, end);
		return -EINVAL;
	}
	/* (-ENOTSUPP: there is no firmware map to ask. An address the map does not have is no memory at all.) */
	if (p_efi_mem_type && p_efi_mem_type(base) != -ENOTSUPP) {
		unsigned long a;

		for (a = base; a < end; a += SZ_2M) {
			int t = p_efi_mem_type(a);

			if (t != EFI_LOADER_CODE && t != EFI_LOADER_DATA && t != EFI_BOOT_SERVICES_CODE &&
			    t != EFI_BOOT_SERVICES_DATA && t != EFI_CONVENTIONAL_MEMORY) {
				pr_err("fki: carve-out [%#lx, %#lx) is not all RAM (EFI type %d at %#lx); refusing to map (check carve_base, carve_mb and the VM's memory size)\n",
				       base, end, t, a);
				return -EINVAL;
			}
		}
	}
	if (p_stext && p_end && p_kimage_voffset) {
		unsigned long k_start = p_stext - *p_kimage_voffset;
		unsigned long k_end = p_end - *p_kimage_voffset;

		if (base < k_end && k_start < end) {
			pr_err("fki: carve-out [%#lx, %#lx) overlaps Linux kernel image [%#lx, %#lx); refusing to map (boot with nokaslr or adjust carve_base)\n",
			       base, end, k_start, k_end);
			return -EBUSY;
		}
	}
	if (region_intersects(base, len, IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE) != REGION_DISJOINT) {
		pr_err("fki: carve-out [%#lx, %#lx) overlaps IORESOURCE_SYSTEM_RAM; refusing to map (check mem= and carve_base)\n",
		       base, end);
		return -EBUSY;
	}
	if (region_intersects(base, len, IORESOURCE_MEM, IORES_DESC_NONE) != REGION_DISJOINT) {
		pr_err("fki: carve-out [%#lx, %#lx) overlaps busy/reserved IORESOURCE_MEM; refusing to map (check /proc/iomem and carve_base)\n",
		       base, end);
		return -EBUSY;
	}
	return 0;
}

/* The carve-out with struct pages, kept until fki goes: a driver may still hold pages of an earlier run. */
static struct dev_pagemap carve_pgmap;
static void *carve_va;
static DEFINE_SPINLOCK(carve_lock);
static unsigned long carve_live;	/* bytes of it a foreign kernel has now */

/* The foreign kernel's page at pa, with a reference; NULL for an address outside the carve-out it has now. */
struct page *fki_foreign_page(unsigned long pa)
{
	struct page *pg = NULL;

	spin_lock(&carve_lock);
	if (!(pa & ~PAGE_MASK) && pa >= carve_base && pa - carve_base < carve_live) {
		pg = pfn_to_page(PHYS_PFN(pa));
		get_page(pg);
	}
	spin_unlock(&carve_lock);
	return pg;
}

/* Whether the host holds the foreign kernel's page at pa (a mapping, a file, a driver's pin); -EFAULT as above. */
int fki_foreign_held(unsigned long pa)
{
	int held = -EFAULT;

	spin_lock(&carve_lock);
	if (!(pa & ~PAGE_MASK) && pa >= carve_base && pa - carve_base < carve_live)
		held = page_count(pfn_to_page(PHYS_PFN(pa))) > 1;
	spin_unlock(&carve_lock);
	return held;
}

static bool fki_carve_held(void)
{
	unsigned long pfn;

	for (pfn = PHYS_PFN(carve_pgmap.range.start); pfn <= PHYS_PFN(carve_pgmap.range.end); pfn++)
		if (page_count(pfn_to_page(pfn)) > 1)
			return true;
	return false;
}

static void *fki_carve_map(void)
{
	void *va;

	if (carve_va)
		return carve_va;
	if (fki_carve_check(carve_base, carve_mb << 20))
		return NULL;
	carve_pgmap.type = MEMORY_DEVICE_GENERIC;
	carve_pgmap.range.start = carve_base;
	carve_pgmap.range.end = carve_base + ALIGN_DOWN(carve_mb << 20, SZ_2M) - 1;
	carve_pgmap.nr_range = 1;
	va = memremap_pages(&carve_pgmap, numa_node_id());
	if (IS_ERR(va)) {
		pr_warn("fki: no pages for the carve-out at %#lx (%ld)\n", carve_base, PTR_ERR(va));
		return NULL;
	}
	carve_va = va;
	return va;
}

int fki_contig_alloc(unsigned long size, struct fki_region *r)
{
	unsigned long n = 1;
	struct page *pg;
	int err = fki_resolve();

	if (err)
		return err;
	if (carve_mb && !carve_used && ALIGN(size, SZ_2M) <= carve_mb << 20 && !(carve_base & (SZ_2M - 1))) {
		unsigned long clen = ALIGN(size, SZ_2M);
		void *va;

		err = fki_carve_check(carve_base, clen);
		if (err)
			return err;
		va = fki_carve_map();
		if (va) {
			carve_used = true;
			r->va = va;
			r->size = clen;
			memset(r->va, 0, r->size);
			r->pa = carve_base;
			r->handle = (void *)4UL;	/* bit 2: the carve-out */
			spin_lock(&carve_lock);
			carve_live = min(clen, (unsigned long)range_len(&carve_pgmap.range));
			spin_unlock(&carve_lock);
			return 0;
		}
		pr_warn("fki: carve-out at %#lx not mappable\n", carve_base);
	}
	if (resv_pg && !resv_used && ALIGN(size, SZ_2M) >> PAGE_SHIFT <= resv_cnt) {
		resv_used = true;
		r->va = page_address(resv_pg);
		r->size = ALIGN(size, SZ_2M);
		memset(r->va, 0, r->size);
		r->pa = page_to_phys(resv_pg);
		r->handle = (void *)((unsigned long)resv_pg | 2);	/* bit 1: the reservation, kept when freed */
		return 0;
	}
	if (size >= (64UL << 20) && p_cma_area && *p_cma_area && p_cma_alloc && p_cma_release) {
		unsigned long cnt = ALIGN(size, SZ_2M) >> PAGE_SHIFT;
		pg = p_cma_alloc(*p_cma_area, cnt, get_order(SZ_2M), true);
		if (pg) {
			r->va = page_address(pg);
			memset(r->va, 0, cnt << PAGE_SHIFT);
			r->pa = page_to_phys(pg);
			r->size = cnt << PAGE_SHIFT;
			r->handle = (void *)((unsigned long)pg | 1);
				return 0;
		}
	}
	if (!p_alloc_contig)
		return -ENOENT;
	while ((n << PAGE_SHIFT) < size)
		n <<= 1;
	pg = p_alloc_contig(n, GFP_KERNEL | __GFP_NOWARN, numa_node_id(), NULL);
	if (!pg)
		return -ENOMEM;
	r->va = page_address(pg);
	memset(r->va, 0, n << PAGE_SHIFT);
	r->pa = page_to_phys(pg);
	r->size = n << PAGE_SHIFT;
	r->handle = pg;
	return 0;
}
EXPORT_SYMBOL(fki_contig_alloc);

void fki_contig_free(struct fki_region *r)
{
	if ((unsigned long)r->handle == 4) {
		spin_lock(&carve_lock);
		carve_live = 0;
		spin_unlock(&carve_lock);
		carve_used = false;
		return;
	}
	if ((unsigned long)r->handle & 2) {
		resv_used = false;	/* back to the reservation, for the next run */
		return;
	}
	if ((unsigned long)r->handle & 1) {
		p_cma_release(*p_cma_area, (struct page *)((unsigned long)r->handle & ~1UL), r->size >> PAGE_SHIFT);
		return;
	}
	if (p_free_contig)
		p_free_contig(page_to_pfn((struct page *)r->handle), r->size >> PAGE_SHIFT);
}
EXPORT_SYMBOL(fki_contig_free);

/* ---- top foreign window ---- */

static bool fki_window_format_supported(void)
{
	u64 tcr;

	if (PAGE_SIZE != SZ_4K)
		return false;
	tcr = read_sysreg(tcr_el1);
	if ((tcr & TCR_TG1_MASK) != TCR_TG1_4K)
		return false;
	if ((tcr & TCR_T1SZ_MASK) != TCR_T1SZ(48))
		return false;
	if (tcr & BIT_ULL(59))	/* TCR_EL1.DS: 52-bit output addresses with 4K pages (FEAT_LPA2) */
		return false;
	return true;
}

int fki_window_l1(unsigned long va, unsigned long long **l1_va, fki_u64 *l1_pa)
{
	u64 ttbr1, l0_pa, e;
	u64 *l0;
	pgd_t *pgdp;
	p4d_t *p4dp;
	unsigned int idx;
	int err;

	if (!l1_va || !l1_pa)
		return -EINVAL;
	if (!fki_window_format_supported()) {
		pr_err("fki: unsupported TTBR1 page-table format (need 4K pages, 4-level 48-bit VA, no LPA2)\n");
		return -EOPNOTSUPP;
	}
	if ((va >> 48) != 0xffffUL)
		return -EINVAL;

	ttbr1 = read_sysreg(ttbr1_el1) & GENMASK_ULL(47, 1);
	l0_pa = ttbr1 & ~0xfffULL;
	l0 = phys_to_virt(l0_pa);
	idx = (va >> 39) & 511;

	e = READ_ONCE(l0[idx]);
	if ((e & P4D_TYPE_MASK) == P4D_TYPE_TABLE) {
		*l1_pa = e & GENMASK_ULL(47, 12);
		*l1_va = phys_to_virt(*l1_pa);
		return 0;
	}
	if (e != 0)
		return -EBUSY;
	if (idx != 511) {
		pr_err("fki: refusing to allocate TTBR1 L1 table outside top L0 slot (L0[%u])\n", idx);
		return -EOPNOTSUPP;
	}

	err = fki_resolve();
	if (err)
		return err;
	if (!p_init_mm || !p_swapper_pg_dir || !p_pud_alloc || !p_kimage_voffset) {
		pr_err("fki: cannot allocate TTBR1 L1 table: missing init_mm/swapper_pg_dir/__pud_alloc\n");
		return -EOPNOTSUPP;
	}
	if (p_init_mm->pgd != p_swapper_pg_dir ||
	    ((unsigned long)p_swapper_pg_dir - *p_kimage_voffset) != l0_pa) {
		pr_err("fki: TTBR1 root %#llx does not match swapper_pg_dir\n", l0_pa);
		return -EOPNOTSUPP;
	}

	pgdp = pgd_offset(p_init_mm, va);
	p4dp = p4d_offset(pgdp, va);
	if ((unsigned long)p4dp != (unsigned long)p_swapper_pg_dir + idx * sizeof(u64)) {
		pr_err("fki: swapper_pg_dir p4d offset mismatch for L0[%u]\n", idx);
		return -EOPNOTSUPP;
	}
	err = p_pud_alloc(p_init_mm, p4dp, va);
	if (err)
		return err;

	e = READ_ONCE(l0[idx]);
	if ((e & P4D_TYPE_MASK) != P4D_TYPE_TABLE)
		return e ? -EBUSY : -EIO;
	*l1_pa = e & GENMASK_ULL(47, 12);
	*l1_va = phys_to_virt(*l1_pa);
	pr_info("fki: Linux allocated L1 table at phys %#llx for TTBR1 L0[%u]\n", *l1_pa, idx);
	return 0;
}
EXPORT_SYMBOL(fki_window_l1);

void fki_window_set(unsigned long long *slot, fki_u64 desc)
{
	WRITE_ONCE(*slot, desc);
	dsb(ishst);
	__tlbi(vmalle1is);
	dsb(ish);
	isb();
}
EXPORT_SYMBOL(fki_window_set);

/* ---- Linux-compliant alternate stack & DAIF preservation ---- */

static void *fki_alt_stack[NR_CPUS];
#define FKI_ALT_STACK_ORDER get_order(2 * THREAD_SIZE)

asm(
"	.pushsection .text\n"
"	.type	fki_run_on_stack, %function\n"
"fki_run_on_stack:\n"
"	hint	#34\n"
"	stp	x29, x30, [sp, #-16]!\n"
"	mov	x29, sp\n"
"	mov	x9, sp\n"
"	mov	sp, x2\n"
"	stp	x9, xzr, [sp, #-16]!\n"
"	mov	x9, x0\n"
"	mov	x0, x1\n"
"	blr	x9\n"
"	ldp	x9, xzr, [sp], #16\n"
"	mov	sp, x9\n"
"	ldp	x29, x30, [sp], #16\n"
"	ret\n"
"	.size	fki_run_on_stack, . - fki_run_on_stack\n"
"	.popsection\n");
void fki_run_on_stack(void (*fn)(void *), void *arg, void *top);

void fki_arch_linux_runs(void (*fn)(void *), void *arg)
{
	unsigned long daif = read_sysreg(daif);
	unsigned long sp = current_stack_pointer;
	int cpu = smp_processor_id();

	if (on_task_stack(current, sp, 1))
		fn(arg);
	else
		fki_run_on_stack(fn, arg, (char *)fki_alt_stack[cpu] + THREAD_SIZE);
	write_sysreg(daif, daif);
}

static void fki_read_mpidr(void *p) { *(u64 *)p = read_cpuid_mpidr(); }

int fki_cpu_mpidr(int cpu, fki_u64 *mpidr)
{
	u64 v = 0;
	int err;

	cpu = fki_cpu_map(cpu);

	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu))
		return -EINVAL;
	err = smp_call_function_single(cpu, fki_read_mpidr, &v, 1);
	*mpidr = v;
	return err;
}
EXPORT_SYMBOL(fki_cpu_mpidr);

/* ---- FKI v1 EL0-host primitives (unsupported on native EL1 arm64) ---- */

int fki_kmem_alloc(unsigned long size, unsigned long high_va, fki_u64 pa_base, struct fki_region *r) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_kmem_alloc);
int fki_kmem_alias(struct fki_region *r, unsigned long va, unsigned long size) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_kmem_alias);
void fki_kmem_free(struct fki_region *r) {}
EXPORT_SYMBOL(fki_kmem_free);
int fki_high_map(unsigned long va, fki_u64 xpa, unsigned long size, int prot) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_high_map);
void fki_high_unmap(unsigned long va, unsigned long size) {}
EXPORT_SYMBOL(fki_high_unmap);
void fki_high_flush(void) {}
EXPORT_SYMBOL(fki_high_flush);
int fki_high_txn_begin(unsigned long va, unsigned long size, void **handle_out)
{
	if (handle_out)
		*handle_out = NULL;
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(fki_high_txn_begin);
void fki_high_txn_restore(void *txn) {}
EXPORT_SYMBOL(fki_high_txn_restore);
void fki_high_txn_end(void *txn) {}
EXPORT_SYMBOL(fki_high_txn_end);
int fki_high_read_u64x2(unsigned long va, fki_u64 *out0, fki_u64 *out1)
{
	fki_u64 pair[2];

	if (!out0 || !out1 || (va & 7UL) || va < 0xffffff8000000000UL || va > 0xfffffffc00000000UL - sizeof(pair))
		return -EFAULT;
	if (copy_from_kernel_nofault(pair, (const void *)va, sizeof(pair)) != 0)
		return -EFAULT;
	*out0 = pair[0];
	*out1 = pair[1];
	return 0;
}
EXPORT_SYMBOL(fki_high_read_u64x2);
void fki_icache_flush(unsigned long va, unsigned long size)
{
	(void)va;
	(void)size;
	asm volatile("dsb ish; ic ialluis; dsb ish; isb" ::: "memory");
}
EXPORT_SYMBOL(fki_icache_flush);

void *fki_as_create(void) { return NULL; }
EXPORT_SYMBOL(fki_as_create);
void fki_as_destroy(void *as) {}
EXPORT_SYMBOL(fki_as_destroy);
int fki_as_map(void *as, unsigned long va, fki_u64 xpa, unsigned long size, int prot) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_as_map);
void fki_as_unmap(void *as, unsigned long va, unsigned long size) {}
EXPORT_SYMBOL(fki_as_unmap);
void fki_as_flush(void *as) {}
EXPORT_SYMBOL(fki_as_flush);

void *fki_utcb_create(void *as) { return NULL; }
EXPORT_SYMBOL(fki_utcb_create);
void fki_utcb_destroy(void *utcb) {}
EXPORT_SYMBOL(fki_utcb_destroy);
int fki_utcb_set_as(void *utcb, void *as) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_set_as);
int fki_utcb_set_pac(void *utcb, const struct fki_pac_keys *keys) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_set_pac);
int fki_utcb_run(void *utcb, struct fki_utcb_regs *regs, struct fki_utcb_stop *stop) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_run);
int fki_utcb_resume(void *utcb, struct fki_utcb_regs *regs, struct fki_utcb_stop *stop) { return -ENOSYS; }
EXPORT_SYMBOL(fki_utcb_resume);
int fki_utcb_sync_regs(void *utcb, struct fki_utcb_regs *regs) { return -ENOSYS; }
EXPORT_SYMBOL(fki_utcb_sync_regs);
int fki_utcb_fpu_read(void *utcb, void *buf, unsigned long len) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_fpu_read);
int fki_utcb_fpu_write(void *utcb, const void *buf, unsigned long len) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_fpu_write);

/* ---- arch init / exit ---- */

static void fki_free_alt_stacks(void)
{
	int cpu;

	for_each_possible_cpu(cpu) {
		if (fki_alt_stack[cpu])
			free_pages((unsigned long)fki_alt_stack[cpu], FKI_ALT_STACK_ORDER);
		fki_alt_stack[cpu] = NULL;
	}
}

#define FKI_TCR_DS	BIT_ULL(59)	/* TCR_EL1.DS: 52-bit output addresses with 4K pages (FEAT_LPA2) */
#define FKI_TCR2_PIE	BIT_ULL(1)	/* TCR2_EL1.PIE: stage 1 permission indirection (FEAT_S1PIE) */

int fki_arch_init(void)
{
	int cpu;

	/*
	 * These hosts are refused here, before a foreign kernel can be started on them (docs/hosted-service.md, 2.1):
	 * - Linux at EL2, a bare-metal kernel with VHE. The foreign kernel is entered at Linux's own exception level and is
	 *   built for EL1. kvm-arm.mode=nvhe on the command line keeps Linux at EL1; a guest is always there.
	 * - no pointer authentication unless software key storage was explicitly selected for rewritten guest code. With
	 *   hardware keys fki_enter() switches them whatever fki_caps() said: without FEAT_PAuth (or with it hidden from this
	 *   kernel) those registers are an undefined instruction, taken in the kernel with interrupts off on the first entry.
	 * - 52-bit addresses with 4K pages (FEAT_LPA2). Descriptor bits 9:8 are then output address bits 51:50, where the
	 *   foreign kernel's descriptors keep their shareability, and with a 52-bit VA Linux's tables have five levels,
	 *   where fki_window_l1() reads four. arm64.nolva on the command line keeps Linux at 48 bits.
	 * - stage 1 permission indirection (FEAT_S1PIE), when Linux has turned it on (TCR2_EL1.PIE). PIR_EL1 then decides
	 *   what the foreign kernel's descriptors allow, by Linux's encoding: the bootstrap window's blocks (UXN, no DBM)
	 *   are Linux's read-only kernel text there, and the image copy into them faults.
	 */
	if (read_sysreg(tcr_el1) & FKI_TCR_DS) {
		pr_err("fki: this kernel uses 52-bit addresses (FEAT_LPA2) and a foreign kernel's page tables have 48: boot with arm64.nolva\n");
		return -ENODEV;
	}
	if (cpuid_feature_extract_unsigned_field(read_sysreg_s(SYS_ID_AA64MMFR3_EL1), ID_AA64MMFR3_EL1_TCRX_SHIFT) &&
	    (read_sysreg_s(SYS_TCR2_EL1) & FKI_TCR2_PIE)) {
		pr_err("fki: stage 1 permission indirection (FEAT_S1PIE) is on, and a foreign kernel's descriptors use the permission bits it reinterprets\n");
		return -ENODEV;
	}
	if (is_kernel_in_hyp_mode()) {
		pr_err("fki: Linux runs at EL2 (VHE) here and a foreign kernel needs it at EL1: boot with kvm-arm.mode=nvhe, or use a guest\n");
		return -ENODEV;
	}
	if (!system_supports_address_auth() && !soft_pac) {
		pr_err("fki: no pointer authentication (FEAT_PAuth) on this CPU, or this kernel does not use it: the foreign kernel's entry switches its keys\n");
		return -ENODEV;
	}
	for_each_possible_cpu(cpu) {
		struct page *pg = alloc_pages(GFP_KERNEL, FKI_ALT_STACK_ORDER);

		if (!pg) {
			fki_free_alt_stacks();
			return -ENOMEM;
		}
		fki_alt_stack[cpu] = page_address(pg);
	}
	fki_reserve();
	return 0;
}

void fki_arch_exit(void)
{
	xa_destroy(&fki_pac_user_text);
	if (resv_pg && !resv_used)
		p_cma_release(*p_cma_area, resv_pg, resv_cnt);
	if (carve_va) {
		unsigned int n = 0;

		while (fki_carve_held()) {	/* a driver's pin outlives the file that gave it the page */
			if (n++ % 100 == 0)
				pr_warn("fki: the host still holds pages of the carve-out; waiting for them\n");
			msleep(100);
		}
		memunmap_pages(&carve_pgmap);
	}
	fki_free_alt_stacks();
}
