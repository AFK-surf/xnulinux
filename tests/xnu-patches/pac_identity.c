/* SPDX-License-Identifier: APSL-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "../../xnu-patches/include/linux64_pac_identity.h"

int main(void)
{
    /* Pairs assembled with llvm-mc -mattr=+v8.3a: PAC mnemonic and plain equivalent. */
    static const uint32_t code[][2] = {
        {0xd65f0bff, 0xd65f03c0}, /* retaa -> ret */
        {0xd65f0fff, 0xd65f03c0}, /* retab -> ret */
        {0xd71f0a11, 0xd61f0200}, /* braa x16, x17 -> br x16 */
        {0xd71f0c7f, 0xd61f0060}, /* brab x3, sp -> br x3 */
        {0xd73f0909, 0xd63f0100}, /* blraa x8, x9 -> blr x8 */
        {0xd73f0fc1, 0xd63f03c0}, /* blrab x30, x1 -> blr x30 */
        {0xd61f08bf, 0xd61f00a0}, /* braaz x5 -> br x5 */
        {0xd61f0cdf, 0xd61f00c0}, /* brabz x6 -> br x6 */
        {0xd63f08ff, 0xd63f00e0}, /* blraaz x7 -> blr x7 */
        {0xd63f0f9f, 0xd63f0380}, /* blrabz x28 -> blr x28 */
        {0xdac10230, 0xd503201f}, /* pacia x16, x17 -> nop */
        {0xdac103f0, 0xd503201f}, /* pacia x16, sp -> nop */
        {0xdac10630, 0xd503201f}, /* pacib x16, x17 -> nop */
        {0xdac107f0, 0xd503201f}, /* pacib x16, sp -> nop */
        {0xdac10a30, 0xd503201f}, /* pacda x16, x17 -> nop */
        {0xdac10bf0, 0xd503201f}, /* pacda x16, sp -> nop */
        {0xdac10e30, 0xd503201f}, /* pacdb x16, x17 -> nop */
        {0xdac10ff0, 0xd503201f}, /* pacdb x16, sp -> nop */
        {0xdac11230, 0xd503201f}, /* autia x16, x17 -> nop */
        {0xdac113f0, 0xd503201f}, /* autia x16, sp -> nop */
        {0xdac11630, 0xd503201f}, /* autib x16, x17 -> nop */
        {0xdac117f0, 0xd503201f}, /* autib x16, sp -> nop */
        {0xdac11a30, 0xd503201f}, /* autda x16, x17 -> nop */
        {0xdac11bf0, 0xd503201f}, /* autda x16, sp -> nop */
        {0xdac11e30, 0xd503201f}, /* autdb x16, x17 -> nop */
        {0xdac11ff0, 0xd503201f}, /* autdb x16, sp -> nop */
        {0xdac123e9, 0xd503201f}, /* paciza x9 -> nop */
        {0xdac127e9, 0xd503201f}, /* pacizb x9 -> nop */
        {0xdac12be9, 0xd503201f}, /* pacdza x9 -> nop */
        {0xdac12fe9, 0xd503201f}, /* pacdzb x9 -> nop */
        {0xdac133e9, 0xd503201f}, /* autiza x9 -> nop */
        {0xdac137e9, 0xd503201f}, /* autizb x9 -> nop */
        {0xdac13be9, 0xd503201f}, /* autdza x9 -> nop */
        {0xdac13fe9, 0xd503201f}, /* autdzb x9 -> nop */
        {0xdac143fe, 0xd503201f}, /* xpaci x30 -> nop */
        {0xdac147e0, 0xd503201f}, /* xpacd x0 -> nop */
        {0xd503237f, 0xd503237f}, /* pacibsp */
        {0xd50323ff, 0xd50323ff}, /* autibsp */
        {0xd503233f, 0xd503233f}, /* paciasp */
        {0xd50323bf, 0xd50323bf}, /* autiasp */
        {0xd503211f, 0xd503211f}, /* pacia1716 */
        {0xd50320ff, 0xd50320ff}, /* xpaclri */
        {0xd503201f, 0xd503201f}, /* nop */
        {0xd503245f, 0xd503245f}, /* bti c */
        {0xd65f03c0, 0xd65f03c0}, /* ret */
        {0xd65f00a0, 0xd65f00a0}, /* ret x5 */
        {0xd61f0200, 0xd61f0200}, /* br x16 */
        {0xd63f0100, 0xd63f0100}, /* blr x8 */
        {0xd69f0bff, 0xd69f0bff}, /* eretaa */
        {0xf9400020, 0xf9400020}, /* ldr x0, [x1] */
        {0xdac00020, 0xdac00020}, /* rbit x0, x1 */
        {0xdac01020, 0xdac01020}, /* clz x0, x1 */
        {0xaa0103e0, 0xaa0103e0}, /* mov x0, x1 */
        {0xd5380620, 0xd5380620}, /* mrs x0, ID_AA64ISAR1_EL1 */
        {0xd4001001, 0xd4001001}, /* svc #0x80 */
        {0xd4388e20, 0xd4388e20}, /* brk #0xc471 */
    };
    for (unsigned int i = 0; i < sizeof(code) / sizeof(code[0]); ++i) {
        assert(linux64_pac_identity(code[i][0]) == code[i][1]);
        assert(code[i][0] == code[i][1] || (linux64_pac_is_plain(code[i][1]) && !linux64_pac_is_plain(code[i][0])));
    }
    assert(linux64_pac_identity(0x9ac33041) == 0xaa1f03e1); /* PACGA x1, x2, x3 -> MOV x1, xzr */
    assert(linux64_pac_identity(0x9adf3041) == 0xaa1f03e1); /* PACGA x1, x2, sp -> MOV x1, xzr */
    assert(linux64_pac_is_plain(0xaa1f03e1));
    /* UDF, EOR3 v0, v1, v2, v3, and LDTR x0, [x1] are not plain rewrites */
    assert(!linux64_pac_is_plain(0) && !linux64_pac_is_plain(0xce020c20) && !linux64_pac_is_plain(0xf8400820));

    /* objc_msgSend() method-cache lookup (macOS 27.3): rewrite hit EOR to CBZ x17 -> miss */
    static uint32_t lookup[] = { 0xa8ff25b1, 0xeb01013f, 0x54000081, 0xca01014a, 0xca10014a, 0xd71f0a2a, 0xb4001789, 0xd65f03c0 };
    const unsigned int words = sizeof(lookup) / sizeof(lookup[0]);
    for (unsigned int i = 0; i < words; ++i) {
        assert(linux64_objc_cache_hit(lookup, i, words) == (i == 3 ? 0xb40017f1 : lookup[i])); /* CBZ x17, #0x2fc */
    }
    assert(linux64_objc_cache_hit(lookup, 3, 6) == lookup[3]); /* miss is on next 4 KB */
    assert(linux64_objc_cache_hit(lookup + 1, 2, words - 1) == lookup[3]);
    lookup[4] = 0xca10016b; /* different register: not the check */
    assert(linux64_objc_cache_hit(lookup, 3, words) == lookup[3]);

    static const uint32_t loads[][2] = {
        {0xf8200420, 0xf9400020}, /* ldraa x0, [x1] -> ldr x0, [x1] */
        {0xf8bff7e9, 0xf947ffe9}, /* ldrab x9, [sp, #4088] -> ldr x9, [sp, #4088] */
        {0xf87ff462, 0xf85f8062}, /* ldraa x2, [x3, #-8] -> ldur x2, [x3, #-8] */
        {0xf87e0462, 0xf8500062}, /* ldraa x2, [x3, #-256] -> ldur x2, [x3, #-256] */
        {0xf821fe04, 0xf84f8e04}, /* ldraa x4, [x16, #248]! -> ldr x4, [x16, #248]! */
        {0xf8fe0e25, 0xf8500e25}, /* ldrab x5, [x17, #-256]! -> ldr x5, [x17, #-256]! */
        {0xf8200ce6, 0xf8400ce6}, /* ldraa x6, [x7, #0]! -> ldr x6, [x7, #0]! */
        {0xf87df462, 0xf87df462}, /* ldraa x2, [x3, #-264] */
        {0xf8220e04, 0xf8220e04}, /* ldraa x4, [x16, #256]! */
        {0xf8fdfe04, 0xf8fdfe04}, /* ldrab x4, [x16, #-264]! */
        {0xf8626820, 0xf8626820}, /* ldr x0, [x1, x2] */
        {0xf8200041, 0xf8200041}, /* ldadd x0, x1, [x2] */
        {0xf9400420, 0xf9400420}, /* ldr x0, [x1, #8] */
    };
    for (unsigned int i = 0; i < sizeof(loads) / sizeof(loads[0]); ++i) {
        assert(linux64_pac_identity_load(loads[i][0]) == loads[i][1]);
        assert(linux64_pac_identity(loads[i][0]) == loads[i][0]);
        assert(loads[i][0] == loads[i][1] || (linux64_pac_is_plain(loads[i][1]) && !linux64_pac_is_plain(loads[i][0])));
    }
}
