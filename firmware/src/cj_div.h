/* SPDX-License-Identifier: GPL-3.0-only
 * Chord Jam FM-1: a 64-bit number divided by a 32-bit one (the FM-1's toolchain links no 64-bit division). */
#ifndef CJ_DIV_H
#define CJ_DIV_H
#include <stdint.h>
static uint64_t cj_udiv(uint64_t n, uint32_t d)
{
    uint64_t q = 0, r = 0;
    uint32_t i;
    if (!d) return 0;
    if (!(n >> 32)) return (uint32_t)n / d;
    for (i = 0; i < 64u; i++) { r = (r << 1) | (n >> 63); n <<= 1; q <<= 1; if (r >= d) { r -= d; q |= 1u; } }
    return q;
}
static int64_t cj_sdiv(int64_t n, int32_t d)    /* towards zero, as C divides */
{
    uint64_t q = cj_udiv(n < 0 ? (uint64_t)-n : (uint64_t)n, d < 0 ? (uint32_t)-d : (uint32_t)d);
    return (n < 0) != (d < 0) ? -(int64_t)q : (int64_t)q;
}
#endif
