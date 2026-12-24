/* SPDX-License-Identifier: APSL-2.0 */
#ifndef LINUX64_PAC_IDENTITY_H
#define LINUX64_PAC_IDENTITY_H

/*
 * User pointers stay unsigned on a CPU without FEAT_PAuth. Its PAC hints already execute as NOPs; every other PAC
 * instruction is undefined there and has an equivalent of the same size, returned here. Only authenticated loads whose
 * offset no plain load can hold keep trapping. PACGA gives 0, as in XNU's own arm64e-compat.
 */
#define LINUX64_NOP 0xd503201fU

/* The encodings fixed enough to be translated wherever they appear on a page of code. */
static inline unsigned int
linux64_pac_identity(unsigned int word)
{
	if ((word & 0xfffffbffU) == 0xd65f0bffU) {	/* RETAA, RETAB */
		return 0xd65f03c0U;
	}
	if ((word & 0xffdff800U) == 0xd71f0800U ||	/* BRAA, BRAB, BLRAA, BLRAB */
	    (word & 0xffdff81fU) == 0xd61f081fU) {	/* BRAAZ, BRABZ, BLRAAZ, BLRABZ */
		return 0xd61f0000U | (word & 0x002003e0U);
	}
	if (((word & 0xffffc000U) == 0xdac10000U &&	/* PACIA..PACDB, AUTIA..AUTDB and their zero forms */
	    (!(word & 0x2000U) || (word & 0x3e0U) == 0x3e0U)) ||
	    (word & 0xfffffbe0U) == 0xdac143e0U) {	/* XPACI, XPACD */
		return LINUX64_NOP;
	}
	if ((word & 0xffe0fc00U) == 0x9ac03000U) {	/* PACGA: MOV Xd, XZR */
		return 0xaa1f03e0U | (word & 31);
	}
	return word;
}

/* LDRAA and LDRAB. Data can look like them, so only words known to be instructions belong here. */
static inline unsigned int
linux64_pac_identity_load(unsigned int word)
{
	if ((word & 0xff200400U) != 0xf8200400U) {
		return word;
	}
	int offset = (int)((word >> 12) & 0x1ff) - ((word & 0x400000U) ? 512 : 0);
	unsigned int regs = word & 0x3ffU;
	offset *= 8;
	if (!(word & 0x800U) && offset >= 0) {		/* LDR Xt, [Xn, #offset] */
		return 0xf9400000U | ((unsigned int)offset / 8) << 10 | regs;
	}
	if (offset < -256 || offset > 255) {
		return word;
	}
	return 0xf8400000U | ((unsigned int)offset & 0x1ff) << 12 | (word & 0x800U ? 0xc00U : 0) | regs;
}

/*
 * objc_msgSend() and its kin read a method cache's bucket, {imp, sel}, with one LDP and count on that being one access.
 * On a CPU without FEAT_LSE2 it is not: while another CPU fills the bucket the selector can come without its
 * implementation, and the message went to address 0. After a hit two EORs prepare the check of the imp's signature, which
 * unsigned pointers do not have. The first of them, text[i], becomes CBZ x17 to where a miss goes: it looks the method up.
 *
 *	ldp x17, x9, [x13], #-16; cmp x9, x1; b.ne 1f; eor xN, xN, x1; eor xN, xN, x16; ...; 1: cbz x9, miss
 *
 * Returns text[i] if it is any other instruction. text is words long.
 */
static inline unsigned int
linux64_objc_cache_hit(const volatile unsigned int *text, unsigned int i, unsigned int words)
{
	unsigned int word = text[i], n = word & 31;

	if (word != (0xca010000U | n << 5 | n) || i < 3 || i + 1 >= words || text[i + 1] != (0xca100000U | n << 5 | n) ||
	    text[i - 3] != 0xa8ff25b1U || text[i - 2] != 0xeb01013fU || (text[i - 1] & 0xff80001fU) != 0x54000001U) {
		return word;
	}
	unsigned int cbz = i - 1 + ((text[i - 1] >> 5) & 0x3ffffU);	/* the branch is a forward one */
	if (cbz >= words || (text[cbz] & 0xff00001fU) != 0xb4000009U) {
		return word;
	}
	return 0xb4000011U | (((text[cbz] >> 5) + (cbz - i)) & 0x7ffffU) << 5;
}

/*
 * Whether word is one the functions above return for a PAC instruction. None of those is ever undefined: where one is
 * found at an address that trapped as undefined, another CPU has rewritten it since, and it is to be executed again.
 */
static inline int
linux64_pac_is_plain(unsigned int word)
{
	unsigned int mode = word & 0xc00U;

	return word == LINUX64_NOP || word == 0xd65f03c0U ||
	    (word & 0xffdffc1fU) == 0xd61f0000U ||	/* BR, BLR */
	    (word & 0xffffffe0U) == 0xaa1f03e0U ||	/* MOV Xd, XZR */
	    (word & 0xffc00000U) == 0xf9400000U ||	/* LDR Xt, [Xn, #offset] */
	    ((word & 0xffe00000U) == 0xf8400000U && (mode == 0 || mode == 0xc00U));	/* LDUR; LDR with pre-index */
}
#endif
