/* SPDX-License-Identifier: APSL-2.0 */
#ifndef LINUX64_PAC_HINT_H
#define LINUX64_PAC_HINT_H

/* Equivalent register forms trap on CPUs that silently execute PAC hints as NOPs. */
static inline unsigned int
linux64_pac_hint_register(unsigned int word)
{
	if (word == 0xd50320ff) { /* XPACLRI -> XPACI X30 */
		return 0xdac143fe;
	}
	unsigned int operation = ((word & 0x80) << 5) | ((word & 0x40) << 4);
	if ((word & 0xffffff3f) == 0xd503211f) {
		return 0xdac10000 | operation | (16 << 5) | 17;
	}
	if ((word & 0xffffff1f) == 0xd503231f) {
		/* With bit 5 set use SP, otherwise the zero-modifier form. */
		return 0xdac103fe | operation | ((word & 0x20) ? 0 : 0x2000);
	}
	return word;
}
#endif
