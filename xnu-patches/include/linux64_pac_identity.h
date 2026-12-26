/* SPDX-License-Identifier: APSL-2.0 */
#ifndef LINUX64_PAC_IDENTITY_H
#define LINUX64_PAC_IDENTITY_H

/*
 * Unsigned user pointers on CPUs without FEAT_PAuth: PAC hints are NOPs; other PAC instructions trap and map to
 * same-size plain equivalents here (except authenticated loads whose offset overflows plain loads). PACGA yields 0
 * (matching XNU arm64e-compat).
 */
#define LINUX64_NOP 0xd503201fU

/* Encodings unambiguous enough to rewrite anywhere in a code page. */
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

/* LDRAA/LDRAB: data can match these encodings, so call only on known instructions. */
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
 * objc_msgSend() reads a cache bucket {imp, sel} with one LDP, assuming FEAT_LSE2 atomicity. Without LSE2, a
 * concurrent fill can yield sel with imp=0 and jump to 0. On hit, two EORs prepare unsigned-pointer auth; replace the
 * first (text[i]) with CBZ x17 to the miss target to retry lookup:
 *
 *	ldp x17, x9, [x13], #-16; cmp x9, x1; b.ne 1f; eor xN, xN, x1; eor xN, xN, x16; ...; 1: cbz x9, miss
 *
 * Returns text[i] unchanged otherwise. text has `words` entries.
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
 * True if word is a plain replacement produced above (never undefined): seeing one at a trapping PC means another CPU
 * already rewrote it, so retry execution.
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
