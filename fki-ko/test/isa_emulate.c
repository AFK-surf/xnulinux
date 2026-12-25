/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * linux64_isa_emulate against a CPU that has the instructions: random operands and register numbers, every encoding
 * class. On another machine: aarch64-linux-gnu-gcc -O2 -static isa_emulate.c -o t && qemu-aarch64 -cpu max ./t
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../xnu-patches/include/linux64_isa_emulate.h"

static const struct { const char *name; uint32_t fixed, vary; } class[] = {
	{ "EOR3", 0xce000000, 0x001f7fff }, { "BCAX", 0xce200000, 0x001f7fff }, { "RAX1", 0xce608c00, 0x001f03ff },
	{ "XAR", 0xce800000, 0x001fffff }, { "SHA512H", 0xce608000, 0x001f03ff }, { "SHA512H2", 0xce608400, 0x001f03ff },
	{ "SHA512SU0", 0xcec08000, 0x000003ff }, { "SHA512SU1", 0xce608800, 0x001f03ff },
	{ "RMIF", 0xba000520, 0x001f800f }, { "SETF8", 0x3a00092d, 0 }, { "SETF16", 0x3a00492d, 0 },
	{ "FJCVTZS", 0x1e7e000a, 0x000003e0 },
	{ "FCADD H", 0x2e40e400, 0x401f13ff }, { "FCADD S", 0x2e80e400, 0x401f13ff }, { "FCADD D", 0x6ec0e400, 0x001f13ff },
	{ "FCMLA H", 0x2e40c400, 0x401f1bff }, { "FCMLA S", 0x2e80c400, 0x401f1bff }, { "FCMLA D", 0x6ec0c400, 0x001f1bff },
	{ "FCMLA H elem", 0x6f401000, 0x003f6bff }, { "FCMLA H elem half", 0x2f401000, 0x003f63ff },
	{ "FCMLA S elem", 0x6f801000, 0x001f6bff },
	{ "FMLAL", 0x0e20ec00, 0x401f03ff }, { "FMLSL", 0x0ea0ec00, 0x401f03ff },
	{ "FMLAL2", 0x2e20cc00, 0x401f03ff }, { "FMLSL2", 0x2ea0cc00, 0x401f03ff },
	{ "FMLAL elem", 0x0f800000, 0x403f4bff }, { "FMLAL2 elem", 0x2f808000, 0x403f4bff },
	{ "FRINTTS S", 0x1e284000, 0x000183ff }, { "FRINTTS D", 0x1e684000, 0x000183ff },
	{ "FRINTTS 2S/4S", 0x0e21e800, 0x600013ff }, { "FRINTTS 2D", 0x4e61e800, 0x200013ff },
};

static uint64_t rnd(void)
{
	static uint64_t s = 0x9e3779b97f4a7c15ULL;

	s ^= s << 13; s ^= s >> 7; s ^= s << 17;
	return s * 0x2545f4914f6cdd1dULL;
}

/* a value for a register: random bits, or lanes of numbers and special cases of one width */
static uint64_t value(void)
{
	static const double number[] = { 0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -2.5, 2147483647.0, 2147483648.0, -2147483648.0,
	    -2147483649.0, 9223372036854775808.0, -9223372036854775808.0, 4294967296.5, 1e300, 1.0 / 0.0, -1.0 / 0.0, 0.0 / 0.0, 65504.0 };
	uint64_t r = 0;

	switch (rnd() % 5) {
	case 0: {
		double d = number[rnd() % 20];
		memcpy(&r, &d, 8);
		return r;
	}
	case 1:
		for (int i = 0; i < 2; i++) {
			float f = (float)number[rnd() % 20];
			memcpy((char *)&r + 4 * i, &f, 4);
		}
		return r;
	case 2:
		for (int i = 0; i < 4; i++) {
			static const uint16_t half[] = { 0, 0x8000, 0x3c00, 0xbc00, 0x3800, 0x7bff, 0x7c00, 0xfc00, 0x7e00, 1, 0x4248 };
			r |= (uint64_t)half[rnd() % 11] << 16 * i;
		}
		return r;
	case 3: {
		double d = (double)(int64_t)rnd() / (double)(1ULL << (rnd() % 63));
		memcpy(&r, &d, 8);
		return r;
	}
	default:
		return rnd();
	}
}

/* loads V0-V31, x9 and the flags, runs the instruction at code (its result, if general, is in x10), and stores them again */
static void native(void *code, uint64_t v[32][2], uint64_t x[2], uint64_t *nzcv, uint64_t fpcr)
{
	register uint64_t *a __asm__("x19") = &v[0][0], *b __asm__("x20") = x, *c __asm__("x21") = nzcv;
	register void *f __asm__("x22") = code;
	register uint64_t cr __asm__("x23") = fpcr;

	__asm__ volatile (
		"msr fpcr, x23\n"
		"mov x8, x19\n"
		"ld1 {v0.2d-v3.2d}, [x8], #64\n ld1 {v4.2d-v7.2d}, [x8], #64\n ld1 {v8.2d-v11.2d}, [x8], #64\n ld1 {v12.2d-v15.2d}, [x8], #64\n"
		"ld1 {v16.2d-v19.2d}, [x8], #64\n ld1 {v20.2d-v23.2d}, [x8], #64\n ld1 {v24.2d-v27.2d}, [x8], #64\n ld1 {v28.2d-v31.2d}, [x8]\n"
		"ldr x9, [x20]\n mov x10, #0\n ldr x8, [x21]\n msr nzcv, x8\n"
		"blr x22\n"
		"mrs x8, nzcv\n str x8, [x21]\n str x10, [x20, #8]\n mov x8, x19\n"
		"st1 {v0.2d-v3.2d}, [x8], #64\n st1 {v4.2d-v7.2d}, [x8], #64\n st1 {v8.2d-v11.2d}, [x8], #64\n st1 {v12.2d-v15.2d}, [x8], #64\n"
		"st1 {v16.2d-v19.2d}, [x8], #64\n st1 {v20.2d-v23.2d}, [x8], #64\n st1 {v24.2d-v27.2d}, [x8], #64\n st1 {v28.2d-v31.2d}, [x8]\n"
		"msr fpcr, xzr\n"
		: : "r"(a), "r"(b), "r"(c), "r"(f), "r"(cr)
		: "x8", "x9", "x10", "x30", "cc", "memory",
		  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
		  "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
}

/*
 * FMLAL and its kin: a NaN is a NaN. Of several NaN inputs the emulation may hand on another than the CPU does, since it
 * widens the half precision ones first, which quiets them.
 */
static bool same_singles(const uint64_t *a, const uint64_t *b)
{
	uint32_t x[4], y[4];

	memcpy(x, a, 16);
	memcpy(y, b, 16);
	for (int i = 0; i < 4; i++)
		if (x[i] != y[i] && ((x[i] & 0x7fffffff) <= 0x7f800000 || (y[i] & 0x7fffffff) <= 0x7f800000))
			return false;
	return true;
}

int main(int argc, char **argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 3000, bad = 0;
	uint32_t *code = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (code == MAP_FAILED)
		return perror("mmap"), 1;
	code[1] = 0xd65f03c0;
	for (unsigned int k = 0; k < sizeof(class) / sizeof(class[0]); k++) {
		int wrong = 0;

		for (int i = 0; i < rounds && wrong < 3; i++) {
			static uint64_t in[32][2], hw[32][2], sw[32][2];
			uint32_t insn = class[k].fixed | ((uint32_t)rnd() & class[k].vary);
			uint64_t x[2] = { rnd() % 4 ? rnd() : rnd() % 512, 0 }, nzcv = rnd() & 0xf0000000;
			uint64_t fpcr = rnd() % 4 ? 0 : (rnd() & 3) << 22;	/* the rounding mode */
			struct linux64_isa_state s = { .v = sw, .xn = x[0], .nzcv = (uint32_t)nzcv, .fpcr = (uint32_t)fpcr };

			for (int r = 0; r < 64; r++)
				in[r / 2][r % 2] = value();
			memcpy(hw, in, sizeof(in));
			memcpy(sw, in, sizeof(in));
			code[0] = insn;
			__builtin___clear_cache((char *)code, (char *)(code + 2));
			native(code, hw, x, &nzcv, fpcr);
			bool did = linux64_isa_emulate(&s, insn);
			if (!strncmp(class[k].name, "FML", 3) && same_singles(hw[insn & 31], sw[insn & 31]))
				memcpy(hw[insn & 31], sw[insn & 31], 16);
			if (!did || memcmp(hw, sw, sizeof(hw)) || s.nzcv != nzcv || (s.sets_xd ? s.xd : 0) != x[1]) {
				unsigned int d = insn & 31, n = insn >> 5 & 31, m = insn >> 16 & 31;

				wrong++;
				printf("%s %08x%s: d %016lx%016lx n %016lx%016lx m %016lx%016lx x9 %lx fpcr %lx\n  is %016lx%016lx flags %x x %lx\n  not %016lx%016lx flags %lx x %lx\n",
				       class[k].name, insn, did ? "" : " not emulated", in[d][1], in[d][0], in[n][1], in[n][0], in[m][1], in[m][0], x[0], fpcr,
				       sw[d][1], sw[d][0], s.nzcv, s.xd, hw[d][1], hw[d][0], nzcv, x[1]);
			}
		}
		bad += wrong != 0;
	}
	/* what the host has, or nobody, is refused */
	static const uint32_t other[] = { 0xd503201f, 0x4e20d400, 0x1e204000, 0x6e200400, 0x00201000, 0xffffffff, 0x2ec0e400, 0x0e61e800 };
	for (unsigned int i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
		static uint64_t v[32][2];
		struct linux64_isa_state s = { .v = v };

		if (linux64_isa_emulate(&s, other[i]))
			bad++, printf("%08x is not one to emulate\n", other[i]);
	}
	printf("isa_emulate: %d classes, %d rounds each, %d wrong\n", (int)(sizeof(class) / sizeof(class[0])), rounds, bad);
	return bad != 0;
}
