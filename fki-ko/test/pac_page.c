/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "pac_rewrite.h"
#include "../../xnu-patches/include/linux64_pac_hint.h"

int main(void)
{
    static uint32_t source[FKI_PAC_PAGE_WORDS], shadow[FKI_PAC_PAGE_WORDS];
    static uint32_t original[FKI_PAC_PAGE_WORDS];

    source[0] = 0xd503233f; /* PACIASP */
    source[1] = 0xd5380620; /* ID register read stays native in userspace */
    source[2] = FKI_PAC_BRK; /* An existing breakpoint gets no metadata */
    source[3] = 0xd69f0bff; /* ERETAA, unsupported */
    source[1023] = 0xd65f0bff; /* RETAA */
    assert(pac_user_page_count(source) == -1);
    assert(shadow[0] == 0 && original[0] == 0);
    source[3] = 0xd65f03c0;
    assert(pac_user_page_count(source) == 2);
    pac_user_page_rewrite(source, shadow, original);
    assert(shadow[0] == FKI_PAC_BRK && original[0] == source[0]);
    assert(shadow[1023] == FKI_PAC_BRK && original[1023] == source[1023]);
    assert(shadow[1] == source[1] && original[1] == 0);
    assert(shadow[2] == source[2] && original[2] == 0);
    assert(shadow[3] == source[3] && original[3] == 0);
    assert(source[0] == 0xd503233f && source[1023] == 0xd65f0bff);

    /* Register forms assembled independently from the corresponding HINT mnemonics. */
    assert(linux64_pac_hint_register(0xd50320ff) == 0xdac143fe); /* xpaclri */
    assert(linux64_pac_hint_register(0xd503211f) == 0xdac10211); /* pacia1716 */
    assert(linux64_pac_hint_register(0xd503233f) == 0xdac103fe); /* paciasp */
    assert(linux64_pac_hint_register(0xd503231f) == 0xdac123fe); /* paciaz */
    assert(linux64_pac_hint_register(0xd503215f) == 0xdac10611); /* pacib1716 */
    assert(linux64_pac_hint_register(0xd503237f) == 0xdac107fe); /* pacibsp */
    assert(linux64_pac_hint_register(0xd503235f) == 0xdac127fe); /* pacibz */
    assert(linux64_pac_hint_register(0xd503219f) == 0xdac11211); /* autia1716 */
    assert(linux64_pac_hint_register(0xd50323bf) == 0xdac113fe); /* autiasp */
    assert(linux64_pac_hint_register(0xd503239f) == 0xdac133fe); /* autiaz */
    assert(linux64_pac_hint_register(0xd50321df) == 0xdac11611); /* autib1716 */
    assert(linux64_pac_hint_register(0xd50323ff) == 0xdac117fe); /* autibsp */
    assert(linux64_pac_hint_register(0xd50323df) == 0xdac137fe); /* autibz */
    assert(linux64_pac_hint_register(0xd503201f) == 0xd503201f); /* NOP */
    assert(linux64_pac_hint_register(0xd503245f) == 0xd503245f); /* BTI c */
}
