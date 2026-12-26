/* SPDX-License-Identifier: APSL-2.0 */
#ifndef LINUX64_ISA_EMULATE_H
#define LINUX64_ISA_EMULATE_H

/*
 * Apple Silicon baseline extensions assumed by macOS without probing but absent on Armv8.2 (Cortex-A78):
 * FEAT_SHA3, FEAT_SHA512, FEAT_FCMA, FEAT_FHM, FEAT_JSCVT, FEAT_FRINTTS, FEAT_FlagM.
 */
#ifdef __KERNEL__	/* xnu.ko: linux64_isa_emulate_int only, without FP or Linux headers */
#ifndef _LINUX_TYPES_H
typedef __UINT64_TYPE__ uint64_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT16_TYPE__ uint16_t;
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L
typedef _Bool bool;
#define true 1
#define false 0
#endif
#endif
#else
#include <stdbool.h>
#include <stdint.h>
#endif

struct linux64_isa_state {
	uint64_t (*v)[2];		/* V0-V31 */
	uint64_t xn;			/* the general register named by bits 9:5 */
	uint64_t xd;			/* set when sets_xd: the one named by bits 4:0 */
	bool sets_xd;
	uint32_t nzcv;			/* in PSTATE's bits */
	uint32_t fpcr, fpsr;
};

union linux64_isa_v {
	uint64_t d[2];
	uint32_t s[4];
	uint16_t h[8];
};

static inline uint64_t
linux64_isa_ror(uint64_t value, unsigned int by)
{
	return by ? value >> by | value << (64 - by) : value;
}

/* Execute host FP ops under the guest's FPCR/FPSR. */
#define LINUX64_ISA_FP(s, dst, op1, op2, code) do {						\
	uint64_t host_, cr_ = (s)->fpcr, sr_ = (s)->fpsr;				\
	__asm__ volatile (								\
		"mrs %0, fpcr\n msr fpcr, %1\n msr fpsr, %2\n"				\
		"ldr q0, [%3]\n ldr q1, [%4]\n ldr q2, [%5]\n" code "\n str q0, [%3]\n"	\
		"mrs %2, fpsr\n msr fpcr, %0"						\
		: "=&r"(host_), "+r"(cr_), "+r"(sr_)					\
		: "r"((dst)->d), "r"((op1)->d), "r"((op2)->d)				\
		: "v0", "v1", "v2", "memory");						\
	(s)->fpsr = (uint32_t)sr_;							\
} while (0)

static inline bool
linux64_isa_emulate_int(struct linux64_isa_state *s, uint32_t insn)
{
	uint64_t *d = s->v[insn & 31], *n = s->v[(insn >> 5) & 31];
	uint64_t *m = s->v[(insn >> 16) & 31], *a = s->v[(insn >> 10) & 31];
	uint64_t r0, r1;

	if ((insn & 0xffe08000U) == 0xce000000U) {		/* EOR3 */
		r0 = n[0] ^ m[0] ^ a[0];
		r1 = n[1] ^ m[1] ^ a[1];
	} else if ((insn & 0xffe08000U) == 0xce200000U) {	/* BCAX */
		r0 = n[0] ^ (m[0] & ~a[0]);
		r1 = n[1] ^ (m[1] & ~a[1]);
	} else if ((insn & 0xffe0fc00U) == 0xce608c00U) {	/* RAX1 */
		r0 = n[0] ^ linux64_isa_ror(m[0], 63);
		r1 = n[1] ^ linux64_isa_ror(m[1], 63);
	} else if ((insn & 0xffe00000U) == 0xce800000U) {	/* XAR */
		r0 = linux64_isa_ror(n[0] ^ m[0], (insn >> 10) & 63);
		r1 = linux64_isa_ror(n[1] ^ m[1], (insn >> 10) & 63);
#define LINUX64_ISA_SIGMA(x, i, j, k) (linux64_isa_ror(x, i) ^ linux64_isa_ror(x, j) ^ linux64_isa_ror(x, k))
	} else if ((insn & 0xffe0fc00U) == 0xce608000U) {	/* SHA512H */
		r1 = ((m[1] & n[0]) ^ (~m[1] & n[1])) + LINUX64_ISA_SIGMA(m[1], 14, 18, 41) + d[1];
		uint64_t t = r1 + m[0];
		r0 = ((t & m[1]) ^ (~t & n[0])) + LINUX64_ISA_SIGMA(t, 14, 18, 41) + d[0];
	} else if ((insn & 0xffe0fc00U) == 0xce608400U) {	/* SHA512H2 */
		r1 = ((n[0] & m[1]) ^ (n[0] & m[0]) ^ (m[1] & m[0])) + LINUX64_ISA_SIGMA(m[0], 28, 34, 39) + d[1];
		r0 = ((r1 & m[0]) ^ (r1 & m[1]) ^ (m[1] & m[0])) + LINUX64_ISA_SIGMA(r1, 28, 34, 39) + d[0];
	} else if ((insn & 0xfffffc00U) == 0xcec08000U) {	/* SHA512SU0 */
		r0 = d[0] + (linux64_isa_ror(d[1], 1) ^ linux64_isa_ror(d[1], 8) ^ d[1] >> 7);
		r1 = d[1] + (linux64_isa_ror(n[0], 1) ^ linux64_isa_ror(n[0], 8) ^ n[0] >> 7);
	} else if ((insn & 0xffe0fc00U) == 0xce608800U) {	/* SHA512SU1 */
		r0 = d[0] + (linux64_isa_ror(n[0], 19) ^ linux64_isa_ror(n[0], 61) ^ n[0] >> 6) + m[0];
		r1 = d[1] + (linux64_isa_ror(n[1], 19) ^ linux64_isa_ror(n[1], 61) ^ n[1] >> 6) + m[1];
	} else if ((insn & 0xffe07c10U) == 0xba000400U) {	/* RMIF */
		uint32_t mask = (insn & 15) << 28;
		s->nzcv = (s->nzcv & ~mask) | ((uint32_t)linux64_isa_ror(s->xn, (insn >> 15) & 63) << 28 & mask);
		return true;
	} else if ((insn & 0xffffbc1fU) == 0x3a00080dU) {	/* SETF8, SETF16 */
		unsigned int top = insn & 0x4000 ? 15 : 7;
		uint32_t value = (uint32_t)s->xn;
		s->nzcv = (s->nzcv & 1U << 29) | (value >> top & 1) << 31 | ((value & ((2U << top) - 1)) == 0) << 30 |
		    ((value >> top ^ value >> (top + 1)) & 1) << 28;
		return true;
	} else if ((insn & 0xfffffc00U) == 0x1e7e0000U) {	/* FJCVTZS: the integer part modulo 2^32, Z when nothing was lost */
		uint64_t value = n[0], fraction = (value & ((1ULL << 52) - 1)) | 1ULL << 52;
		int exponent = (int)(value >> 52 & 0x7ff) - 1075;	/* of the fraction's lowest bit */
		uint64_t whole = exponent >= 64 || exponent <= -53 ? 0 : exponent >= 0 ? fraction << exponent : fraction >> -exponent;
		bool special = (value >> 52 & 0x7ff) == 0x7ff;
		bool negative = value >> 63;
		bool lost = value == 1ULL << 63 || special || ((value & ~(1ULL << 63)) != 0 &&
		    (exponent >= 11 || exponent <= -53 || (exponent < 0 && whole << -exponent != fraction) ||
		    whole > (negative ? 1ULL << 31 : (1ULL << 31) - 1)));
		s->xd = (uint32_t)(special ? 0 : negative ? 0 - whole : whole);
		s->sets_xd = true;
		s->nzcv = lost ? 0 : 1U << 30;
		return true;
	} else {
		return false;
	}
	d[0] = r0;
	d[1] = r1;
	return true;
}

#ifndef __KERNEL__
/* FCADD/FCMLA: arrange complex lane pairs, then run host add/FMA. */
static inline bool
linux64_isa_emulate_complex(struct linux64_isa_state *s, uint32_t insn)
{
	bool add = (insn & 0xbf20ec00U) == 0x2e00e400U, element = (insn & 0xbf009400U) == 0x2f001000U;
	unsigned int size = (insn >> 22) & 3, full = insn >> 30 & 1, rot;
	union linux64_isa_v d, n, m, x, y;

	if ((!add && !element && (insn & 0xbf20e400U) != 0x2e00c400U) || size == 0 || (size == 3 && (element || !full)) ||
	    (element && size == 2 && (!full || (insn & 0x200000)))) {
		return false;
	}
	rot = add ? (insn >> 12 & 1 ? 3 : 1) : element ? insn >> 13 & 3 : insn >> 11 & 3;
	for (int i = 0; i < 2; i++) {
		uint64_t keep = i <= (int)full ? ~0ULL : 0;
		d.d[i] = s->v[insn & 31][i] & keep;
		n.d[i] = s->v[insn >> 5 & 31][i] & keep;
		m.d[i] = s->v[insn >> 16 & 31][i];
	}
	unsigned int pair = insn >> 11 & 1;
	pair = size == 1 ? pair << 1 | (insn >> 21 & 1) : pair;
	/* y: m lanes rotated per pair with sign flip; x: corresponding n factor. */
#define LINUX64_ISA_LANES(f, count, sign) do {							\
	for (unsigned int i = 0; i < (count); i++) {						\
		unsigned int from = element ? 2 * pair + (i & 1) : i;				\
		x.f[i] = add ? n.f[i] : n.f[(i & ~1U) + (rot & 1)];				\
		y.f[i] = m.f[from ^ (rot & 1)] ^						\
		    ((i & 1 ? rot == 2 || rot == 3 : rot == 1 || rot == 2) ? (sign) : 0);	\
	}											\
} while (0)
	if (size == 1) {
		LINUX64_ISA_LANES(h, 8, 0x8000U);
	} else if (size == 2) {
		LINUX64_ISA_LANES(s, 4, 0x80000000U);
	} else {
		LINUX64_ISA_LANES(d, 2, 1ULL << 63);
	}
	if (!full) {
		x.d[1] = y.d[1] = 0;
	}
	if (size == 1) {
		if (add) {
			LINUX64_ISA_FP(s, &d, &x, &y, ".arch_extension fp16\n fadd v0.8h, v1.8h, v2.8h");
		} else {
			LINUX64_ISA_FP(s, &d, &x, &y, ".arch_extension fp16\n fmla v0.8h, v1.8h, v2.8h");
		}
	} else if (size == 2) {
		if (add) {
			LINUX64_ISA_FP(s, &d, &x, &y, "fadd v0.4s, v1.4s, v2.4s");
		} else {
			LINUX64_ISA_FP(s, &d, &x, &y, "fmla v0.4s, v1.4s, v2.4s");
		}
	} else if (add) {
		LINUX64_ISA_FP(s, &d, &x, &y, "fadd v0.2d, v1.2d, v2.2d");
	} else {
		LINUX64_ISA_FP(s, &d, &x, &y, "fmla v0.2d, v1.2d, v2.2d");
	}
	s->v[insn & 31][0] = d.d[0];
	s->v[insn & 31][1] = d.d[1];
	return true;
}

/* FMLAL, FMLAL2, FMLSL, FMLSL2: half precision factors, single precision sums */
static inline bool
linux64_isa_emulate_widen(struct linux64_isa_state *s, uint32_t insn)
{
	bool element = (insn & 0x9f400400U) == 0x0f000000U, high, subtract;
	unsigned int full = insn >> 30 & 1;
	union linux64_isa_v d, n, m, x, y;

	if (element) {
		if ((insn & 0xbfc0b400U) != 0x0f800000U && (insn & 0xbfc0b400U) != 0x2f808000U) {
			return false;
		}
		high = insn >> 29 & 1;
		subtract = insn >> 14 & 1;
	} else {
		if ((insn & 0xbf60fc00U) != 0x0e20ec00U && (insn & 0xbf60fc00U) != 0x2e20cc00U) {
			return false;
		}
		high = insn >> 29 & 1;
		subtract = insn >> 23 & 1;
	}
	for (int i = 0; i < 2; i++) {
		d.d[i] = i <= (int)full ? s->v[insn & 31][i] : 0;
		n.d[i] = s->v[insn >> 5 & 31][i];
		m.d[i] = s->v[insn >> 16 & (element ? 15 : 31)][i];
		x.d[i] = y.d[i] = 0;
	}
	unsigned int lanes = full ? 4 : 2, first = high ? lanes : 0;
	unsigned int index = (insn >> 11 & 1) << 2 | (insn >> 21 & 1) << 1 | (insn >> 20 & 1);
	for (unsigned int i = 0; i < lanes; i++) {
		x.h[i] = n.h[first + i] ^ (subtract ? 0x8000 : 0);
		y.h[i] = m.h[element ? index : first + i];
	}
	LINUX64_ISA_FP(s, &d, &x, &y, "fcvtl v1.4s, v1.4h\n fcvtl v2.4s, v2.4h\n fmla v0.4s, v1.4s, v2.4s");
	s->v[insn & 31][0] = d.d[0];
	s->v[insn & 31][1] = d.d[1];
	return true;
}

/* FRINT{32,64}{X,Z}: out-of-range values clamp to INT_MIN. */
static inline bool
linux64_isa_emulate_round(struct linux64_isa_state *s, uint32_t insn)
{
	bool scalar = (insn & 0xffbe7c00U) == 0x1e284000U, wide = insn >> 22 & 1, current, to64;
	union linux64_isa_v d, n;

	if (scalar) {
		current = insn >> 15 & 1;
		to64 = insn >> 16 & 1;
	} else if ((insn & 0x9fbfec00U) == 0x0e21e800U && (!wide || insn >> 30 & 1)) {
		current = insn >> 29 & 1;
		to64 = insn >> 12 & 1;
	} else {
		return false;
	}
	n.d[0] = s->v[insn >> 5 & 31][0];
	n.d[1] = !scalar && insn >> 30 & 1 ? s->v[insn >> 5 & 31][1] : 0;
	if (scalar) {
		n.d[0] = wide ? n.d[0] : (uint32_t)n.d[0];
	}
	d = n;
	if (wide) {
		if (current) {
			LINUX64_ISA_FP(s, &d, &n, &n, "frintx v0.2d, v1.2d");
		} else {
			LINUX64_ISA_FP(s, &d, &n, &n, "frintz v0.2d, v1.2d");
		}
		for (int i = 0; i < 2; i++) {
			if ((d.d[i] >> 52 & 0x7ff) >= 1023U + (to64 ? 63 : 31)) {
				d.d[i] = to64 ? 0xc3e0000000000000ULL : 0xc1e0000000000000ULL;
			}
		}
	} else {
		if (current) {
			LINUX64_ISA_FP(s, &d, &n, &n, "frintx v0.4s, v1.4s");
		} else {
			LINUX64_ISA_FP(s, &d, &n, &n, "frintz v0.4s, v1.4s");
		}
		for (int i = 0; i < 4; i++) {
			if ((d.s[i] >> 23 & 0xff) >= 127U + (to64 ? 63 : 31)) {
				d.s[i] = to64 ? 0xdf000000U : 0xcf000000U;
			}
		}
	}
	s->v[insn & 31][0] = d.d[0];
	s->v[insn & 31][1] = d.d[1];
	return true;
}

static inline bool
linux64_isa_emulate(struct linux64_isa_state *s, uint32_t insn)
{
	s->sets_xd = false;
	return linux64_isa_emulate_int(s, insn) || linux64_isa_emulate_complex(s, insn) ||
	    linux64_isa_emulate_widen(s, insn) || linux64_isa_emulate_round(s, insn);
}
#endif /* !__KERNEL__ */
#endif
