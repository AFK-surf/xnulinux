/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * xxHash - Fast Hash algorithm
 * Copyright (C) 2012-2016, Yann Collet
 *
 * BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *
 * + Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * + Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following disclaimer
 * in the documentation and/or other materials provided with the
 * distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * You can contact the author at :
 * - xxHash source repository : https://github.com/Cyan4973/xxHash
 */
#ifndef PAC_IMPDEF_H
#define PAC_IMPDEF_H

#ifdef __KERNEL__
#include <linux/types.h>
#define UINT64_C(value) value##ULL
#else
#include <stdbool.h>
#include <stdint.h>
#endif

static inline uint64_t pac_rol64(uint64_t value, unsigned int bits)
{
    return (value << bits) | (value >> (64 - bits));
}

#define QEMU_XXHASH_SEED 1
#define XXH_PRIME64_1   0x9E3779B185EBCA87ULL
#define XXH_PRIME64_2   0xC2B2AE3D27D4EB4FULL
#define XXH_PRIME64_3   0x165667B19E3779F9ULL
#define XXH_PRIME64_4   0x85EBCA77C2B2AE63ULL
#define XXH_PRIME64_5   0x27D4EB2F165667C5ULL

static inline uint64_t XXH64_round(uint64_t acc, uint64_t input)
{
    return pac_rol64(acc + input * XXH_PRIME64_2, 31) * XXH_PRIME64_1;
}

static inline uint64_t XXH64_mergeround(uint64_t acc, uint64_t val)
{
    return (acc ^ XXH64_round(0, val)) * XXH_PRIME64_1 + XXH_PRIME64_4;
}

static inline uint64_t XXH64_mergerounds(uint64_t v1, uint64_t v2,
                                         uint64_t v3, uint64_t v4)
{
    uint64_t h64;

    h64 = pac_rol64(v1, 1) + pac_rol64(v2, 7) + pac_rol64(v3, 12) + pac_rol64(v4, 18);
    h64 = XXH64_mergeround(h64, v1);
    h64 = XXH64_mergeround(h64, v2);
    h64 = XXH64_mergeround(h64, v3);
    h64 = XXH64_mergeround(h64, v4);

    return h64;
}

static inline uint64_t XXH64_avalanche(uint64_t h64)
{
    h64 ^= h64 >> 33;
    h64 *= XXH_PRIME64_2;
    h64 ^= h64 >> 29;
    h64 *= XXH_PRIME64_3;
    h64 ^= h64 >> 32;
    return h64;
}

static inline uint64_t qemu_xxhash64_4(uint64_t a, uint64_t b,
                                       uint64_t c, uint64_t d)
{
    uint64_t v1 = QEMU_XXHASH_SEED + XXH_PRIME64_1 + XXH_PRIME64_2;
    uint64_t v2 = QEMU_XXHASH_SEED + XXH_PRIME64_2;
    uint64_t v3 = QEMU_XXHASH_SEED + 0;
    uint64_t v4 = QEMU_XXHASH_SEED - XXH_PRIME64_1;

    v1 = XXH64_round(v1, a);
    v2 = XXH64_round(v2, b);
    v3 = XXH64_round(v3, c);
    v4 = XXH64_round(v4, d);

    return XXH64_avalanche(XXH64_mergerounds(v1, v2, v3, v4));
}

struct pac_key {
    uint64_t lo;
    uint64_t hi;
};

static inline uint64_t pac_hash(uint64_t pointer, uint64_t modifier,
                                struct pac_key key)
{
    return qemu_xxhash64_4(pointer, modifier, key.lo, key.hi);
}

#define PAC_RANGE_BIT (UINT64_C(1) << 55)

/* shortcut: FEAT_PAuth with no MTX, extend when guest feature discovery supports more. */
static inline uint64_t pac_extension_mask(unsigned int va_bits, bool tbi)
{
    uint64_t top_mask = tbi ? UINT64_C(0x00ffffffffffffff) : (~UINT64_C(0));
    return top_mask & ((~UINT64_C(0)) << va_bits);
}

static inline uint64_t pac_strip(uint64_t pointer, uint64_t extension_mask)
{
    return pointer & PAC_RANGE_BIT ? pointer | extension_mask :
        pointer & ~extension_mask;
}

static inline uint64_t pac_sign(uint64_t pointer, uint64_t modifier,
                               struct pac_key key, unsigned int va_bits, bool tbi)
{
    uint64_t extension_mask = pac_extension_mask(va_bits, tbi);
    uint64_t tag_mask = extension_mask & ~PAC_RANGE_BIT;
    uint64_t range = pointer & (tbi ? PAC_RANGE_BIT : UINT64_C(1) << 63);
    uint64_t extended = range ? pointer | extension_mask :
        pointer & ~extension_mask;
    uint64_t pac = pac_hash(extended, modifier, key);
    uint64_t extension = pointer & extension_mask;

    if (extension && extension != extension_mask)
        pac ^= UINT64_C(1) << (tbi ? 54 : 62);

    return (pointer & ~extension_mask) | (pac & tag_mask) |
        (range ? PAC_RANGE_BIT : 0);
}

static inline bool pac_auth(uint64_t pointer, uint64_t modifier,
                            struct pac_key key, unsigned int va_bits, bool tbi,
                            uint64_t *original)
{
    uint64_t extension_mask = pac_extension_mask(va_bits, tbi);
    uint64_t tag_mask = extension_mask & ~PAC_RANGE_BIT;
    *original = pac_strip(pointer, extension_mask);
    return !((pac_hash(*original, modifier, key) ^ pointer) & tag_mask);
}

#endif
