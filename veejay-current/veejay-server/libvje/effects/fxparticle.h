/*
 * Linux VeeJay
 *
 * Copyright(C)2026 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License , or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307 , USA.
 */

/* small helpers shared by the particle based effects (shatter):
   a per-instance xorshift generator, a stateless hash generator that gives
   the same value regardless of which thread asks, and the spring + 1/r
   pair force law */

#ifndef VJE_FXPARTICLE_H
#define VJE_FXPARTICLE_H

#include <stdint.h>

static inline uint32_t vjp_xorshift(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return (uint32_t)(x >> 32);
}

static inline void vjp_xorshift_seed(uint64_t *state, int seed)
{
    uint64_t x = 0x9E3779B97F4A7C15ULL ^ ((uint64_t)(uint32_t)(seed + 1) * 0xD1B54A32D192ED03ULL);
    if(x == 0)
        x = 0x2545F4914F6CDD1DULL;
    *state = x;
    for(int i = 0; i < 8; i++)
        (void) vjp_xorshift(state);
}

static inline double vjp_unit(uint64_t *state)
{
    return (double) vjp_xorshift(state) * (1.0 / 4294967296.0);
}

static inline uint64_t vjp_hash64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

/* uniform [0,1) from three keys, e.g. seed, frame and particle index */
static inline float vjp_hash_unit(uint64_t a, uint64_t b, uint64_t c)
{
    const uint64_t h = vjp_hash64(a ^ vjp_hash64(b ^ vjp_hash64(c)));
    return (float)(h >> 40) * (1.0f / 16777216.0f);
}

/* spring + 1/r law: positive pushes apart, zero at d == r0 */
static inline float vjp_pair_force(float d, float r0sq, float k)
{
    return k * (r0sq / d - d);
}

#endif
