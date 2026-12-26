/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal Linux arm64 stand-ins for testing fki_arm64.c's soft_pac paths in user space. */
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
typedef uint64_t u64;

#include "fki.h"
#include "pac_execute.h"
#include "pac_rewrite.h"

#define EXPORT_SYMBOL(x)
#define NOKPROBE_SYMBOL(x)
#define module_param(name, type, perm)
#define MODULE_PARM_DESC(name, desc)

#define PAGE_SIZE 4096UL
#define PAGE_ALIGNED(addr) (((addr) & (PAGE_SIZE - 1)) == 0)
#define GFP_KERNEL 0
#define GFP_ATOMIC 1

#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) do { *(volatile __typeof__(x) *)&(x) = (v); } while (0)
#define pr_err(fmt, ...)  do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define pr_warn(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)

#define ESR_ELx_EC_SHIFT 26
#define ESR_ELx_EC(esr) (((esr) >> ESR_ELx_EC_SHIFT) & 0x3fUL)
#define ESR_ELx_EC_UNKNOWN 0x00UL
#define ESR_ELx_EC_BRK64   0x3cUL
#define SYS_ID_AA64ISAR1_EL1 1

#define DEFINE_PER_CPU(type, name) type name
#define this_cpu_ptr(p) (p)

struct mutex { int locked; };
#define DEFINE_MUTEX(name) struct mutex name = { 0 }
static inline void mutex_lock(struct mutex *m) { m->locked++; }
static inline void mutex_unlock(struct mutex *m) { m->locked--; }

struct pt_regs {
	u64 regs[31];
	u64 sp;
	u64 pc;
	u64 pstate;
};
static inline unsigned long instruction_pointer(const struct pt_regs *r) { return (unsigned long)r->pc; }
static inline void instruction_pointer_set(struct pt_regs *r, unsigned long pc) { r->pc = pc; }
static inline bool user_mode(const struct pt_regs *r) { return (r->pstate & 0xf) == 0; }

struct kprobe {
	const char *symbol_name;
	int (*pre_handler)(struct kprobe *, struct pt_regs *);
};
int register_kprobe(struct kprobe *kp);
void unregister_kprobe(struct kprobe *kp);

bool system_supports_address_auth(void);
bool preemptible(void);
u64 read_sysreg_s(int reg);
void flush_icache_range(unsigned long start, unsigned long end);
long copy_from_kernel_nofault(void *dst, const void *src, size_t size);

/* Minimal deterministic XArray stand-in (dynamic array of (index, value) entries) */
struct xa_entry { unsigned long index; void *val; };
struct xarray { struct xa_entry *items; size_t len, cap; };
#define DEFINE_XARRAY(name) struct xarray name = { 0 }

static inline void *xa_mk_value(unsigned long v) { return (void *)((v << 1) | 1UL); }
static inline unsigned long xa_to_value(const void *entry) { return (unsigned long)entry >> 1; }

int xa_insert(struct xarray *xa, unsigned long index, void *entry, int gfp);
void *xa_load(struct xarray *xa, unsigned long index);
void *xa_erase(struct xarray *xa, unsigned long index);
void xa_destroy(struct xarray *xa);
