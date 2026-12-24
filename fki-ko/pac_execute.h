/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PAC_EXECUTE_H
#define PAC_EXECUTE_H

#include "pac_decode.h"
#include "pac_impdef.h"

enum pac_result { PAC_UNHANDLED, PAC_EXECUTED, PAC_AUTH_FAILED, PAC_MEMORY_ACCESS };
enum pac_key_slot { PAC_IA, PAC_IB, PAC_DA, PAC_DB, PAC_GA, PAC_KEY_COUNT };

struct pac_memory_access {
    uint64_t address;
    unsigned int rt, rn;
    bool writeback;
};

struct pac_execution {
    uint64_t x[31];
    uint64_t sp;
    uint64_t pc;
    unsigned int va_bits;
    unsigned int disabled_keys;
    bool tbi_instruction;
    bool tbi_data;
    struct pac_key keys[PAC_KEY_COUNT];
    struct pac_memory_access memory;
};

/*
 * Pointers stay unsigned, the kernel's as well as the user's: the host CPU executes PAC hints as NOPs, so a key that
 * signed or checked in the instructions that do trap would reject every return address a hint left alone. PACGA gives 0.
 */
#define PAC_UNSIGNED_KEYS ((1U << PAC_IA) | (1U << PAC_IB) | (1U << PAC_DA) | (1U << PAC_DB) | (1U << PAC_GA))

/* TTBR0 pointer formats follow the guest TCR_EL1 saved on the world switch. */
static inline void pac_user_address_format(struct pac_execution *state, uint64_t tcr)
{
    state->va_bits = 64 - (tcr & 63);
    state->tbi_data = !!(tcr & (UINT64_C(1) << 37)); /* TBI0 */
    state->tbi_instruction = state->tbi_data && !(tcr & (UINT64_C(1) << 51)); /* TBID0 */
}

static inline uint64_t pac_read_reg(const struct pac_execution *state,
                                   unsigned int reg, bool use_sp)
{
    return reg != 31 ? state->x[reg] : use_sp ? state->sp : 0;
}

/* Resolve the effective address first; commit register writes only after the guest load succeeds. */
static inline enum pac_result pac_prepare_load(struct pac_execution *state,
                                               uint32_t insn)
{
    unsigned int rn = (insn >> 5) & 31;
    unsigned int key = insn & (1U << 23) ? PAC_DB : PAC_DA;
    uint64_t base = pac_read_reg(state, rn, true);
    uint64_t address = base;
    int offset = (insn >> 12) & 0x1ff;
    bool writeback = !!(insn & (1U << 11));

    if (insn & (1U << 22))
        offset -= 512;
    if (rn == 31 && (base & 15))
        return PAC_AUTH_FAILED;
    if (!(state->disabled_keys & (1U << key)) &&
        !pac_auth(base, 0, state->keys[key], state->va_bits, state->tbi_data,
                  &address))
        return PAC_AUTH_FAILED;
    state->memory = (struct pac_memory_access){
        .address = address + (int64_t)offset * 8,
        .rt = insn & 31,
        .rn = rn,
        .writeback = writeback,
    };
    return PAC_MEMORY_ACCESS;
}

static inline void pac_complete_load(struct pac_execution *state, uint64_t value)
{
    const struct pac_memory_access *load = &state->memory;

    if (load->rt != 31)
        state->x[load->rt] = value;
    if (load->writeback) {
        if (load->rn == 31)
            state->sp = load->address;
        else
            state->x[load->rn] = load->address;
    }
    state->pc += 4;
}

static inline enum pac_result pac_execute(struct pac_execution *state,
                                          uint32_t insn)
{
    enum pac_kind kind = pac_decode(insn);
    unsigned int rd = insn & 31;
    unsigned int rn = (insn >> 5) & 31;
    unsigned int key;
    uint64_t modifier;
    bool authenticate;
    bool branch = false;
    bool link = false;

    /* Reject unsupported forms before changing the saved frame. */
    switch (kind) {
    case PAC_LOAD:
        return pac_prepare_load(state, insn);
    case PAC_REGISTER:
        key = (insn >> 10) & 3;
        modifier = insn & 0x2000 ? 0 : pac_read_reg(state, rn, true);
        authenticate = !!(insn & 0x1000);
        break;
    case PAC_HINT:
        if (insn == 0xd50320ff) {
            state->x[30] = pac_strip(state->x[30],
                pac_extension_mask(state->va_bits, state->tbi_instruction));
            state->pc += 4;
            return PAC_EXECUTED;
        }
        if ((insn & 0xffffff3f) == 0xd503211f) {
            rd = 17;
            modifier = state->x[16];
            key = (insn >> 6) & 1;
            authenticate = !!(insn & 0x80);
        } else {
            rd = 30;
            modifier = insn & 0x20 ? state->sp : 0;
            key = (insn >> 6) & 1;
            authenticate = !!(insn & 0x80);
        }
        break;
    case PAC_STRIP:
        if (rd != 31)
            state->x[rd] = pac_strip(state->x[rd],
                pac_extension_mask(state->va_bits, insn & 0x400 ?
                    state->tbi_data : state->tbi_instruction));
        state->pc += 4;
        return PAC_EXECUTED;
    case PAC_GENERIC:
        if (rd != 31) {
            unsigned int rm = (insn >> 16) & 31;
            state->x[rd] = state->disabled_keys & (1U << PAC_GA) ? 0 :
                pac_hash(pac_read_reg(state, rn, false),
                    pac_read_reg(state, rm, true), state->keys[PAC_GA]) &
                UINT64_C(0xffffffff00000000);
        }
        state->pc += 4;
        return PAC_EXECUTED;
    case PAC_BRANCH:
    case PAC_BRANCH_ZERO:
    case PAC_RETURN:
        key = (insn >> 10) & 1;
        modifier = kind == PAC_RETURN ? state->sp : kind == PAC_BRANCH ?
            pac_read_reg(state, rd, true) : 0;
        rd = kind == PAC_RETURN ? 30 : rn;
        authenticate = true;
        branch = true;
        link = kind != PAC_RETURN && (insn & 0x200000);
        break;
    default:
        return PAC_UNHANDLED;
    }

    bool tbi = key >= PAC_DA ? state->tbi_data : state->tbi_instruction;
    uint64_t input = pac_read_reg(state, rd, false);
    uint64_t result;

    if (state->disabled_keys & (1U << key)) {
        result = input;
    } else if (authenticate) {
        if (!pac_auth(input, modifier, state->keys[key], state->va_bits,
                      tbi, &result)) {
            if (branch)
                return PAC_AUTH_FAILED;
            unsigned int error_shift = tbi ? 53 : 61;
            uint64_t error = (key & 1) ? 2 : 1;
            result = (result & ~(UINT64_C(3) << error_shift)) |
                (error << error_shift);
        }
    } else {
        result = pac_sign(input, modifier, state->keys[key],
                          state->va_bits, tbi);
    }

    if (branch) {
        if (link)
            state->x[30] = state->pc + 4;
        state->pc = result;
    } else {
        if (rd != 31)
            state->x[rd] = result;
        state->pc += 4;
    }
    return PAC_EXECUTED;
}

#endif
