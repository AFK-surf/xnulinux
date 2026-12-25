/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "pac_rewrite.h"
#include "../../xnu-patches/include/linux64_pac_identity.h"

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

    /* Pairs assembled independently from the PAC mnemonic and its plain equivalent. */
    static const uint32_t code[][2] = {
#include "pac_identity_cases.h"
    };
    for (unsigned int i = 0; i < sizeof(code) / sizeof(code[0]); ++i) {
        assert(linux64_pac_identity(code[i][0]) == code[i][1] && pac_plain(code[i][0]) == code[i][1]);
        assert(code[i][0] == code[i][1] || (linux64_pac_is_plain(code[i][1]) && !linux64_pac_is_plain(code[i][0])));
    }
    assert(pac_plain(0xd503237f) == 0xd503237f); /* PACIBSP executes as a NOP */
    assert(pac_plain(0x9ac33041) == 0x9ac35c41); /* PACGA x1, x2, x3 becomes CRC32CX w1, w2, x3 in the kernel */
    assert(linux64_pac_identity(0x9ac33041) == 0xaa1f03e1); /* and MOV x1, xzr for a user */
    assert(pac_needs_trap(0x9adf3041) && linux64_pac_identity(0x9adf3041) == 0xaa1f03e1); /* PACGA x1, x2, sp */
    assert(!pac_needs_trap(0x9ac33041) && !pac_needs_trap(0xd65f0fff) && !pac_needs_trap(0xd503201f));
    assert(pac_needs_trap(0xd5182100) && pac_needs_trap(0xd5380620)); /* MSR APIAKeyLo_EL1, MRS ID_AA64ISAR1_EL1 */
    assert(linux64_pac_is_plain(0xaa1f03e1));
    /* UDF, EOR3 v0, v1, v2, v3 and LDTR x0, [x1]: undefined, or not a word the rewriting writes */
    assert(!linux64_pac_is_plain(0) && !linux64_pac_is_plain(0xce020c20) && !linux64_pac_is_plain(0xf8400820));
    /* objc_msgSend()'s look into the method cache (macOS 27.3): the first EOR of a hit goes where the miss goes */
    static uint32_t lookup[] = { 0xa8ff25b1, 0xeb01013f, 0x54000081, 0xca01014a, 0xca10014a, 0xd71f0a2a, 0xb4001789, 0xd65f03c0 };
    const unsigned int words = sizeof(lookup) / sizeof(lookup[0]);
    for (unsigned int i = 0; i < words; ++i) {
        assert(linux64_objc_cache_hit(lookup, i, words) == (i == 3 ? 0xb40017f1 : lookup[i])); /* CBZ x17, #0x2fc */
    }
    assert(linux64_objc_cache_hit(lookup, 3, 6) == lookup[3]); /* the miss is on the next 4 KB */
    assert(linux64_objc_cache_hit(lookup + 1, 2, words - 1) == lookup[3]);
    lookup[4] = 0xca10016b; /* another register: not the check */
    assert(linux64_objc_cache_hit(lookup, 3, words) == lookup[3]);
    static const uint32_t loads[][2] = {
#include "pac_identity_loads.h"
    };
    for (unsigned int i = 0; i < sizeof(loads) / sizeof(loads[0]); ++i) {
        assert(linux64_pac_identity_load(loads[i][0]) == loads[i][1]);
        assert(linux64_pac_identity(loads[i][0]) == loads[i][0]);
        assert(loads[i][0] == loads[i][1] || (linux64_pac_is_plain(loads[i][1]) && !linux64_pac_is_plain(loads[i][0])));
    }
}
