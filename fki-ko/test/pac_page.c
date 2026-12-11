/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "pac_rewrite.h"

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
}
