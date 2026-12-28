/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RANS_H
#define RANS_H

#include <stdint.h>

/* rANS, range asymmetric numeral system, the entropy coder both formats share
 * not part of the interface, only nbc.c and nbl.c use it */

#define FREQ_BITS 20
#define RANS_LOW (1ull << 31)
#define RANS_FIRST (1 << 16)
#define STATE_BYTES_MIN 5

static inline void write32(uint8_t *p, uint32_t v)
{
    p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}

static inline uint32_t read32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void rans_put(uint64_t *state, uint8_t **out, uint32_t start, uint32_t freq, int bits)
{
    if (*state >= ((RANS_LOW >> bits) << 32) * freq) {
        *out -= 4;
        write32(*out, (uint32_t)*state);
        *state >>= 32;
    }
    *state = ((*state / freq) << bits) + *state % freq + start;
}

static inline void rans_refill(uint64_t *state, const uint8_t **in, const uint8_t *end)
{
    if (*state < RANS_LOW && *in < end) {
        *state = *state << 32 | read32(*in);
        *in += 4;
    }
}

#endif
