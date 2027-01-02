// SPDX-License-Identifier: GPL-2.0-or-later
// libxnu_m2v's C interface (xnu_m2v.h) over a byte stream.
//
// A call is a message: struct xr_hdr, then its arguments in 8-byte slots (a handle is the id the caller gave the object
// when it made it, so making an object needs no answer), strings and structures padded to 8 bytes, and for some a raw
// tail. A message with req != 0 is answered: struct xr_ans with the same req, then the answer's bytes. The server also
// sends answers nobody asked for: req == XR_CALLBACK, a shared event's notification (token, value).
#ifndef XR_PROTO_H
#define XR_PROTO_H
#include <stdint.h>
#include "gen_ops.h"
struct xr_hdr { uint32_t op; uint32_t pad; uint64_t len; uint64_t req; };	// len: the bytes after the header
struct xr_ans { uint64_t req; uint64_t len; };
#define XR_CALLBACK (~0ull)
#define XR_PAGE 4096ull	// the unit a buffer's changes are found and sent in
#define XR_VERSION 7
#define OP_LIBRARY_BY_HASH 0x7f01u
#define XR_MAX_MSG ((4ull << 30) + (1 << 20))	// a buffer's first contents are one message, and a buffer is 4 GB at most
// A page's fingerprint: bit-exact 64-bit dual-CRC32 (low=CRC32C, high=IEEE CRC32).
// Uses ARMv8 FEAT_CRC32 instructions on aarch64 (Cortex-A72, Neoverse-N1, Apple Silicon) with a bit-exact software fallback.
#include <pthread.h>
static uint32_t xr_crc32c_tab[256], xr_crc32_tab[256];
static pthread_once_t xr_crc32_once = PTHREAD_ONCE_INIT;
static void xr_crc32_init_once(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t cc = i, ci = i;
        for (int b = 0; b < 8; b++) {
            cc = (cc & 1u) ? ((cc >> 1) ^ 0x82F63B78u) : (cc >> 1);
            ci = (ci & 1u) ? ((ci >> 1) ^ 0xEDB88320u) : (ci >> 1);
        }
        xr_crc32c_tab[i] = cc; xr_crc32_tab[i] = ci;
    }
}
static inline uint64_t xr_hash_sw(const uint8_t *p, uint64_t n) {
    pthread_once(&xr_crc32_once, xr_crc32_init_once);
    uint32_t cc = 0xFFFFFFFFu, ci = 0xFFFFFFFFu;
    for (uint64_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        cc = (cc >> 8) ^ xr_crc32c_tab[(cc ^ b) & 0xFFu];
        ci = (ci >> 8) ^ xr_crc32_tab[(ci ^ b) & 0xFFu];
    }
    return ((uint64_t)(ci ^ 0xFFFFFFFFu) << 32) | (uint64_t)(cc ^ 0xFFFFFFFFu);
}
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
static __attribute__((noinline, target("+crc"))) uint64_t xr_hash_arm64_crc(const uint8_t *p, uint64_t n) {
    uint32_t cc = 0xFFFFFFFFu, ci = 0xFFFFFFFFu;
    uint64_t i = 0;
    while (i + 8 <= n) {
        uint64_t w; __builtin_memcpy(&w, p + i, 8);
        __asm__("crc32cx %w0, %w0, %x1" : "+r"(cc) : "r"(w));
        __asm__("crc32x %w0, %w0, %x1" : "+r"(ci) : "r"(w));
        i += 8;
    }
    while (i < n) {
        uint32_t b = p[i++];
        __asm__("crc32cb %w0, %w0, %w1" : "+r"(cc) : "r"(b));
        __asm__("crc32b %w0, %w0, %w1" : "+r"(ci) : "r"(b));
    }
    return ((uint64_t)(ci ^ 0xFFFFFFFFu) << 32) | (uint64_t)(cc ^ 0xFFFFFFFFu);
}
#endif
static inline uint64_t xr_hash(const uint8_t *p, uint64_t n) {
#if defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
    return xr_hash_arm64_crc(p, n);
#else
    return xr_hash_sw(p, n);
#endif
}

// A region of a texture in the caller's memory: `rows` rows of `rowlen` bytes, `stride` apart, in each of `d` images
// `image` apart; the caller need have no more than up to the last row's end. On the wire the rows go packed
// (`packed` bytes). rowlen 0: the format's bytes are not known, and the region is taken to fill bytes_per_row * height
// (or bytes_per_image) * depth bytes, as the bridge takes its slice. `mem`: the bytes the bridge is handed.
struct xr_lay { uint64_t rowlen, rows, d, stride, image, packed, mem; };
static inline bool xr_layout(struct xr_lay *L, uint64_t bpr, uint64_t bpi, uint64_t h, uint64_t d, uint64_t rowlen, uint64_t rows) {
    const uint64_t lim = 1ull << 31;
    if (!h) h = 1;
    if (!d) d = 1;
    if (bpr > lim || bpi > lim || h > lim || d > lim || rowlen > lim || rows > lim) return false;
    uint64_t old = bpi ? bpi : bpr * h;
    if (old > lim || (old *= d) > lim) return false;
    L->d = d; L->rowlen = rowlen; L->rows = rowlen ? rows : 0; L->stride = bpr; L->image = bpi; L->packed = L->mem = old;
    if (!rowlen) return true;
    if (!rows || rows > h) return false;
    if (!bpr) L->stride = rowlen;
    if (rowlen > L->stride) return false;
    uint64_t one = (rows - 1) * L->stride + rowlen;
    if (!bpi) L->image = L->stride * rows;
    if (one > L->image || L->image > lim || L->image * d > lim) return false;
    L->packed = rowlen * rows * d;
    if (L->image * d > L->mem) L->mem = L->image * d;
    return true;
}
// The caller's memory is the packed form itself.
static inline bool xr_lay_dense(const struct xr_lay *L) { return !L->rowlen || (L->stride == L->rowlen && L->image == L->stride * L->rows); }
// The rows out of memory laid out as L (which may be `packed` itself), and back into it.
static inline void xr_lay_pack(const struct xr_lay *L, uint8_t *packed, const uint8_t *mem) {
    for (uint64_t z = 0; z < L->d; z++) for (uint64_t r = 0; r < L->rows; r++)
        __builtin_memmove(packed + (z * L->rows + r) * L->rowlen, mem + z * L->image + r * L->stride, L->rowlen);
}
static inline void xr_lay_unpack(const struct xr_lay *L, uint8_t *mem, const uint8_t *packed) {
    for (uint64_t z = 0; z < L->d; z++) for (uint64_t r = 0; r < L->rows; r++)
        __builtin_memcpy(mem + z * L->image + r * L->stride, packed + (z * L->rows + r) * L->rowlen, L->rowlen);
}
// n bytes at `off` of the packed form into memory laid out as L.
static inline void xr_lay_put(const struct xr_lay *L, uint8_t *mem, uint64_t off, const uint8_t *src, uint64_t n) {
    while (n) {
        uint64_t row = off / L->rowlen, in = off % L->rowlen, k = L->rowlen - in < n ? L->rowlen - in : n;
        __builtin_memcpy(mem + row / L->rows * L->image + row % L->rows * L->stride + in, src, k);
        off += k; src += k; n -= k;
    }
}
#endif
