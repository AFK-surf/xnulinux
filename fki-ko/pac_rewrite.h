/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FKI_PAC_REWRITE_H
#define FKI_PAC_REWRITE_H

#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "pac_decode.h"

#define FKI_PAC_BRK_IMM 0x6ac0
#define FKI_PAC_BRK (0xd4200000U | (FKI_PAC_BRK_IMM << 5))
#define FKI_PAC_PAGE_WORDS 1024

static inline bool pac_user_instruction(enum pac_kind kind)
{
    return kind != PAC_NONE && kind != PAC_KEY_REGISTER &&
        kind != PAC_FEATURE_REGISTER;
}

/* Count first so a failing page leaves both caller-owned outputs intact. */
static inline int pac_user_page_count(const uint32_t source[FKI_PAC_PAGE_WORDS])
{
    int count = 0;

    for (unsigned int i = 0; i < FKI_PAC_PAGE_WORDS; ++i) {
        enum pac_kind kind = pac_decode(source[i]);

        if (kind == PAC_EXCEPTION_RETURN)
            return -1;
        if (pac_user_instruction(kind))
            ++count;
    }
    return count;
}

/* Call only after a successful count, with disjoint buffers and an immutable source. */
static inline void pac_user_page_rewrite(const uint32_t source[FKI_PAC_PAGE_WORDS],
                                        uint32_t shadow[FKI_PAC_PAGE_WORDS],
                                        uint32_t original[FKI_PAC_PAGE_WORDS])
{
    for (unsigned int i = 0; i < FKI_PAC_PAGE_WORDS; ++i) {
        uint32_t insn = source[i];
        enum pac_kind kind = pac_decode(insn);
        bool rewrite = pac_user_instruction(kind);

        shadow[i] = rewrite ? FKI_PAC_BRK : insn;
        original[i] = rewrite ? insn : 0;
    }
}

#endif
