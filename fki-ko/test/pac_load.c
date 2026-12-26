/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "pac_execute.h"

int main(void)
{
    struct pac_execution state = {
        .va_bits = 48, .pc = 0x100000,
        .keys = {[PAC_DA] = {1, 2}, [PAC_DB] = {3, 4}},
    };
    pac_user_address_format(&state, 17 | (UINT64_C(1) << 37) | (UINT64_C(1) << 51));
    assert(state.va_bits == 47 && state.tbi_data && !state.tbi_instruction);
    pac_user_address_format(&state, 16 | (UINT64_C(1) << 37));
    assert(state.va_bits == 48 && state.tbi_data && state.tbi_instruction);
    pac_user_address_format(&state, 16);
    assert(state.va_bits == 48 && !state.tbi_data && !state.tbi_instruction);
    uint64_t base = 0x12000;
    uint64_t signed_base = pac_sign(base, 0, state.keys[PAC_DA], 48, false);

    state.x[1] = signed_base;
    /* LDRAA x0, [x1, #-4096] */
    assert(pac_execute(&state, 0xf8600420) == PAC_MEMORY_ACCESS);
    assert(state.memory.address == 0x11000 && !state.memory.writeback);
    assert(state.pc == 0x100000 && state.x[1] == signed_base);
    pac_complete_load(&state, 0xfeed);
    assert(state.pc == 0x100004 && state.x[0] == 0xfeed);
    assert(state.x[1] == signed_base);

    state.sp = pac_sign(base, 0, state.keys[PAC_DB], 48, false);
    /* LDRAB x9, [sp, #4088]! */
    assert(pac_execute(&state, 0xf8bfffe9) == PAC_MEMORY_ACCESS);
    assert(state.memory.address == 0x12ff8 && state.memory.writeback);
    pac_complete_load(&state, 0xcafe);
    assert(state.pc == 0x100008 && state.x[9] == 0xcafe);
    assert(state.sp == 0x12ff8);

    state.x[1] = signed_base ^ (UINT64_C(1) << 63);
    assert(pac_execute(&state, 0xf8600420) == PAC_AUTH_FAILED);
    assert(state.pc == 0x100008 && state.x[0] == 0xfeed);

    /* dyld authenticates its section pointer with AUTDA x16, x17. */
    state.x[17] = UINT64_C(0x9abf000100f7c220);
    state.x[16] = pac_sign(base, state.x[17], state.keys[PAC_DA], 48, false);
    uint64_t signed_section = state.x[16];
    assert(pac_execute(&state, 0xdac11a30) == PAC_EXECUTED);
    assert(state.pc == 0x10000c && state.x[16] == base);
    state.x[16] = signed_section;
    state.x[17] ^= 1;
    assert(pac_execute(&state, 0xdac11a30) == PAC_EXECUTED);
    assert(state.pc == 0x100010 && (state.x[16] >> 61 & 3) == 1);

    /* The dyld prologue and epilogue use the same SP and B key. */
    state.sp = 0x16f897e18;
    state.x[30] = 0x10075a548;
    assert(pac_execute(&state, 0xd503237f) == PAC_EXECUTED); /* PACIBSP */
    assert(state.x[30] != 0x10075a548);
    state.sp -= 16;
    assert(pac_execute(&state, 0xd65f0fff) == PAC_AUTH_FAILED); /* RETAB */
    assert(state.pc == 0x100014);
    state.sp += 16;
    assert(pac_execute(&state, 0xd65f0fff) == PAC_EXECUTED);
    assert(state.pc == 0x10075a548);

    /* User code: the prologue's PACIBSP ran as a NOP, so the return, call and load take the pointers as they are. */
    struct pac_execution user = {
        .va_bits = 47, .pc = 0x100000, .sp = 0x16f897e18,
        .disabled_keys = PAC_UNSIGNED_KEYS,
        .keys = {[PAC_IA] = {1, 2}, [PAC_IB] = {3, 4}, [PAC_DA] = {5, 6}},
    };
    user.x[30] = 0x10075a548;
    assert(pac_execute(&user, 0xd65f0fff) == PAC_EXECUTED); /* RETAB */
    assert(user.pc == 0x10075a548);
    user.x[8] = 0x184bbac80;
    assert(pac_execute(&user, 0xd73f0909) == PAC_EXECUTED); /* BLRAA x8, x9 */
    assert(user.pc == 0x184bbac80 && user.x[30] == 0x10075a54c);
    user.x[16] = base;
    assert(pac_execute(&user, 0xdac10a30) == PAC_EXECUTED); /* PACDA x16, x17 */
    assert(user.x[16] == base);
    assert(pac_execute(&user, 0xdac11a30) == PAC_EXECUTED); /* AUTDA x16, x17 */
    assert(user.x[16] == base);
    user.x[1] = base;
    assert(pac_execute(&user, 0xf8600420) == PAC_MEMORY_ACCESS); /* LDRAA x0, [x1, #-4096] */
    assert(user.memory.address == 0x11000);
}
