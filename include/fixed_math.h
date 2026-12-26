/** @file
    Fixed point math for the demodulators.

    An angle is a uint32_t, a full turn is 2^32.

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#ifndef INCLUDE_FIXED_MATH_H_
#define INCLUDE_FIXED_MATH_H_

#include <stdint.h>

#define HALF_TURN (1U << 31)

/// Size of the sine table, a power of 2.
#define SINE_TABLE_BITS 10
#define SINE_TABLE_SIZE (1 << SINE_TABLE_BITS)

/// Fill a sine table with a full turn, scaled by 32767.
static inline void fill_sine_table(int16_t table[SINE_TABLE_SIZE])
{
    // turn a vector in steps, 30 fractional bits
    int64_t const step_c = 1073721611;
    int64_t const step_s = 6588356;
    int64_t c            = 1 << 30;
    int64_t s            = 0;
    for (unsigned n = 0; n < SINE_TABLE_SIZE; ++n) {
        table[n]         = (s * 32767 + (1 << 29)) >> 30;
        int64_t const c1 = (c * step_c - s * step_s + (1 << 29)) >> 30;
        s                = (s * step_c + c * step_s + (1 << 29)) >> 30;
        c                = c1;
    }
}

/// Magnitude and angle of a vector with a magnitude of less than 2^27.
static inline uint32_t polar(int32_t i, int32_t q, uint32_t *angle)
{
    // the angles with a tangent of 1, 1/2, 1/4, ...
    static uint32_t const angles[] = {
            536870912, 316933406, 167458907, 85004756, 42667331, 21354465, 10679838,
            5340245, 2670163, 1335087, 667544, 333772, 166886};

    int32_t x  = i * 8;
    int32_t y  = q * 8;
    uint32_t a = 0;
    if (x < 0) {
        x = -x;
        y = -y;
        a = HALF_TURN;
    }
    // CORDIC, turn the vector to the x axis
    for (unsigned k = 0; k < sizeof(angles) / sizeof(*angles); ++k) {
        int32_t const dx = y >> k;
        int32_t const dy = x >> k;
        if (y >= 0) {
            x += dx;
            y -= dy;
            a += angles[k];
        }
        else {
            x -= dx;
            y += dy;
            a -= angles[k];
        }
    }
    *angle = a;
    return ((uint64_t)x * 39797) >> 19; // remove the gain of 1.647 and the scale
}

/// Square root, rounded down.
static inline uint32_t isqrt64(uint64_t x)
{
    uint64_t root = 0;
    for (uint64_t bit = (uint64_t)1 << 62; bit; bit >>= 2) {
        if (x >= root + bit) {
            x -= root + bit;
            root = (root >> 1) + bit;
        }
        else {
            root >>= 1;
        }
    }
    return (uint32_t)root;
}

#endif /* INCLUDE_FIXED_MATH_H_ */
