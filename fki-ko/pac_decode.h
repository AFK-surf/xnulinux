/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PAC_DECODE_H
#define PAC_DECODE_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
#endif

enum pac_kind {
    PAC_NONE, PAC_HINT, PAC_REGISTER, PAC_STRIP, PAC_GENERIC,
    PAC_BRANCH, PAC_BRANCH_ZERO, PAC_RETURN, PAC_EXCEPTION_RETURN, PAC_LOAD,
    PAC_KEY_REGISTER, PAC_FEATURE_REGISTER,
};

static inline int pac_key_register(uint32_t insn)
{
    uint32_t reg = insn & ~0x0020001fU; /* MRS/MSR bit and Xt */
    if (reg >= 0xd5182100 && reg <= 0xd5182160)
        return (reg - 0xd5182100) >> 5;
    if (reg >= 0xd5182200 && reg <= 0xd5182260)
        return 4 + ((reg - 0xd5182200) >> 5);
    if (reg == 0xd5182300 || reg == 0xd5182320)
        return 8 + ((reg - 0xd5182300) >> 5);
    return -1;
}

static inline enum pac_kind pac_decode(uint32_t insn)
{
    /* These HINT encodings execute silently on a CPU without FEAT_PAuth. */
    if (insn == 0xd50320ff ||
        (insn & 0xffffff3f) == 0xd503211f ||
        (insn & 0xffffff1f) == 0xd503231f)
        return PAC_HINT;

    if ((insn & 0xffffc000) == 0xdac10000 &&
        (!(insn & 0x2000) || (insn & 0x3e0) == 0x3e0))
        return PAC_REGISTER;
    if ((insn & 0xfffffbe0) == 0xdac143e0)
        return PAC_STRIP;
    if ((insn & 0xffe0fc00) == 0x9ac03000)
        return PAC_GENERIC;

    if ((insn & 0xffdff800) == 0xd71f0800)
        return PAC_BRANCH;
    if ((insn & 0xffdff81f) == 0xd61f081f)
        return PAC_BRANCH_ZERO;
    if ((insn & 0xfffffbff) == 0xd65f0bff)
        return PAC_RETURN;
    if ((insn & 0xfffffbff) == 0xd69f0bff)
        return PAC_EXCEPTION_RETURN;
    if ((insn & 0xff200400) == 0xf8200400)
        return PAC_LOAD;

    if (pac_key_register(insn) >= 0)
        return PAC_KEY_REGISTER;
    if ((insn & 0xffffffe0U) == 0xd5380620)
        return PAC_FEATURE_REGISTER;

    return PAC_NONE;
}

#endif
