/** @file
    BPSK demodulation.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    How it works:

    - The samples are stored while the average power is above the noise.
      This is done once for all bit rates.
    - The square of a BPSK signal has no modulation. A signal is found if the
      phase of the squared bits changes evenly in a window of 64 bits.
    - The bit rate with the most energy is used for a signal. Bits that are too
      short have the same energy, so the longest one is used.
    - The bit timing with the largest magnitude is used for the whole signal.
    - The phase of a bit is compared to the average of the bits around it.
    - Transmitters filter the signal, it is weak between two bits with a phase
      change. The Viterbi algorithm finds the phases that fit best to the
      center of the bits and to the parts between them.

    Everything is fixed point:

    - An angle is a uint32_t, a full turn is 2^32.
    - A position or a width in samples has 16 fractional bits.
*/

#include "psk_demod.h"

#include "c_util.h" // for MIN(), MAX()
#include "fatal.h"

#include <stdlib.h>
#include <string.h>

/// Samples for each check of the power.
#define PSK_BLOCK 64

/// Blocks to keep before and after a signal.
#define PSK_HOLD 64

/// Blocks to keep at the start of the input, until the power of the noise is known.
#define PSK_START 256

/// Blocks to average the power of a signal and of the noise.
#define PSK_AVERAGE       64
#define PSK_NOISE_AVERAGE 1024

/// Bits in a window to look for a signal, half of it is new.
#define PSK_WINDOW 64

/// Bit phases to check in a window.
#define PSK_PHASES 4

/// Bits before and after for the carrier phase.
#define PSK_SMOOTH 8

/// Largest number of bits in a signal, the phase can change with each bit.
#define PSK_MAX_BITS (2 * PD_MAX_PULSES)

/// Bits to measure a clock error.
#define PSK_CLOCK_BITS 32

/// The center of a bit, the rest is between two bits. Transmitters filter the signal there.
#define PSK_CENTER(width)  ((width) / 8 * 5)
#define PSK_BETWEEN(width) ((width) / 8 * 3)

/// Size of the sine table, a power of 2.
#define PSK_SINE_BITS 10
#define PSK_SINE_SIZE (1 << PSK_SINE_BITS)

#define HALF_TURN (1U << 31)
#define DEGREE    11930465U

typedef struct {
    int16_t i;
    int16_t q;
} iq16_t;

typedef struct {
    int32_t i;
    int32_t q;
} iq32_t;

typedef struct {
    int64_t i;
    int64_t q;
} iq64_t;

typedef struct {
    unsigned width_ns; ///< bit period
    unsigned decim;    ///< stored samples for each sample
    uint32_t width;    ///< bit period in samples
    unsigned shift;    ///< scale of the integrated samples
    uint64_t noise;    ///< noise power, 16 fractional bits
    unsigned next;     ///< next position in the stored samples
    int is_done;       ///< no more signals
    // the next signal
    int is_found;
    int is_cut;        ///< it continues after the stored samples
    unsigned first;    ///< first stored sample
    unsigned last;     ///< end of the signal in the stored samples
    int32_t step;      ///< carrier offset, phase step for each sample
    int64_t energy;    ///< energy without the noise, to compare the bit rates
} psk_rate_t;

/// Bits in the samples of a bit rate.
typedef struct {
    uint32_t start; ///< position of the first bit
    uint32_t width; ///< measured bit period
    unsigned num;   ///< number of bits
} bits_t;

struct psk_demod {
    psk_rate_t rates[PSK_MAX_RATES];
    unsigned num_rates;

    uint32_t samp_rate; ///< sample rate of the current setup
    unsigned decim;     ///< input samples for each stored sample
    int32_t acc_i;      ///< sum of input samples for the next stored sample
    int32_t acc_q;
    unsigned acc_n;

    iq16_t *buf;     ///< stored samples
    unsigned size;   ///< size of the buffers in samples
    unsigned len;    ///< number of stored samples
    unsigned active; ///< a signal is stored
    unsigned hold;   ///< blocks left to store
    uint64_t power;  ///< average power, 16 fractional bits
    uint64_t floor;  ///< average power of the noise, 16 fractional bits
    unsigned blocks; ///< number of averaged blocks, up to PSK_NOISE_AVERAGE
    int is_ready;    ///< waits for the demodulation
    int is_cut;      ///< the signal could continue after the stored samples
    unsigned keep;   ///< first position that is needed again

    iq16_t *work;          ///< samples for a bit rate
    psk_rate_t *work_rate; ///< bit rate of the samples, NULL if not valid
    uint32_t *sums;        ///< sums of the mixed samples, I and Q
    iq32_t points[PSK_MAX_BITS];  ///< integrated samples
    iq32_t squares[PSK_MAX_BITS]; ///< squares of the points

    int16_t sine[PSK_SINE_SIZE]; ///< a full turn, scaled by 32767
};

/// Magnitude and angle of a vector with a magnitude of less than 2^27.
static uint32_t polar(int32_t i, int32_t q, uint32_t *angle)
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

/// Magnitude and angle of a large vector.
static uint64_t polar64(iq64_t v, uint32_t *angle)
{
    unsigned shift = 0;
    while (((v.i < 0 ? -v.i : v.i) | (v.q < 0 ? -v.q : v.q)) >> shift >= 1 << 25) {
        ++shift;
    }
    return (uint64_t)polar((int32_t)(v.i >> shift), (int32_t)(v.q >> shift), angle) << shift;
}

static uint32_t isqrt64(uint64_t x)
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

/// Cosine and sine of an angle, scaled by 32767.
static inline iq32_t unit(psk_demod_t const *psk, uint32_t angle)
{
    unsigned const idx = angle >> (32 - PSK_SINE_BITS);
    return (iq32_t){psk->sine[(idx + PSK_SINE_SIZE / 4) % PSK_SINE_SIZE], psk->sine[idx]};
}

/// Turn a vector back by an angle.
static inline iq32_t turn_back(psk_demod_t const *psk, iq32_t v, uint32_t angle)
{
    iq32_t const u = unit(psk, angle);
    return (iq32_t){((int64_t)v.i * u.i + (int64_t)v.q * u.q) >> 15, ((int64_t)v.q * u.i - (int64_t)v.i * u.q) >> 15};
}

/// Magnitude of a vector, within 4%.
static inline uint32_t magnitude(iq32_t v)
{
    uint32_t const a  = v.i < 0 ? -v.i : v.i;
    uint32_t const b  = v.q < 0 ? -v.q : v.q;
    uint32_t const hi = MAX(a, b);
    uint32_t const lo = MIN(a, b);
    return MAX(hi, hi - hi / 8 + lo / 2);
}

/// The square with about the magnitude of the input, this removes the modulation.
static inline iq32_t squared(iq32_t v)
{
    uint32_t m     = magnitude(v);
    unsigned shift = 0;
    while (m >= 1 << 15) {
        m >>= 1;
        ++shift;
    }
    int32_t const i = v.i >> shift;
    int32_t const q = v.q >> shift;
    int32_t const d = (1 << 30) / (int32_t)MAX(m, 1);
    int32_t const x = ((int64_t)(i * i - q * q) * d) >> 30;
    int32_t const y = ((int64_t)(2 * i * q) * d) >> 30;
    return (iq32_t){x * (1 << shift), y * (1 << shift)};
}

/// Sum up the products of a vector and a conjugated one, the angle is the difference.
static inline void add_product(iq64_t *sum, iq32_t a, iq32_t b)
{
    sum->i += (int64_t)a.i * b.i + (int64_t)a.q * b.q;
    sum->q += (int64_t)a.q * b.i - (int64_t)a.i * b.q;
}

/// Phase change of a bit for a carrier offset, in full range.
static inline int64_t bit_turn(int32_t step, uint32_t width)
{
    return ((int64_t)step * width) >> 16;
}

/// Average power of the samples, 16 fractional bits.
static uint64_t get_power(iq16_t const *in, unsigned len)
{
    if (len == 0) {
        return 0;
    }
    uint64_t sum = 0;
    for (unsigned n = 0; n < len; ++n) {
        sum += (uint32_t)(in[n].i * in[n].i) + (uint32_t)(in[n].q * in[n].q);
    }
    // at most 20 bits for the length and 31 bits for the power
    return (sum << 12) / len << 4;
}

psk_demod_t *psk_demod_create(void)
{
    psk_demod_t *psk = calloc(1, sizeof(*psk));
    if (!psk) {
        WARN_CALLOC("psk_demod_create()");
        return NULL;
    }
    // turn a vector in steps, 30 fractional bits
    int64_t const step_c = 1073721611;
    int64_t const step_s = 6588356;
    int64_t c            = 1 << 30;
    int64_t s            = 0;
    for (unsigned n = 0; n < PSK_SINE_SIZE; ++n) {
        psk->sine[n]     = (s * 32767 + (1 << 29)) >> 30;
        int64_t const c1 = (c * step_c - s * step_s + (1 << 29)) >> 30;
        s                = (s * step_c + c * step_s + (1 << 29)) >> 30;
        c                = c1;
    }
    return psk;
}

static void free_buffers(psk_demod_t *psk)
{
    free(psk->buf);
    free(psk->work);
    free(psk->sums);
    psk->buf  = NULL;
    psk->work = NULL;
    psk->sums = NULL;
}

void psk_demod_free(psk_demod_t *psk)
{
    if (psk) {
        free_buffers(psk);
        free(psk);
    }
}

int psk_demod_add_rate(psk_demod_t *psk, unsigned bit_width_ns)
{
    for (unsigned n = 0; n < psk->num_rates; ++n) {
        if (psk->rates[n].width_ns == bit_width_ns) {
            return 1;
        }
    }
    // up to 10 ms for a bit
    if (psk->num_rates >= PSK_MAX_RATES || bit_width_ns == 0 || bit_width_ns > 10000000) {
        return 0;
    }
    psk->rates[psk->num_rates++] = (psk_rate_t){.width_ns = bit_width_ns};
    psk->samp_rate               = 0;
    return 1;
}

void psk_demod_reset(psk_demod_t *psk)
{
    psk->samp_rate = 0; // set up again with the next samples
}

/// 8 samples per bit are enough, but keep 125 kHz of bandwidth for the carrier offset.
static unsigned get_decim(unsigned width_ns, uint32_t samp_rate)
{
    uint64_t const decim = MIN((uint64_t)width_ns * samp_rate / 8000000000, samp_rate / 125000);
    return MAX((unsigned)decim, 1);
}

static void psk_demod_setup(psk_demod_t *psk, uint32_t samp_rate)
{
    free_buffers(psk);
    psk->samp_rate = samp_rate;
    psk->acc_i     = 0;
    psk->acc_q     = 0;
    psk->acc_n     = 0;
    psk->len       = 0;
    psk->active    = 1; // the input could start with a signal
    psk->hold      = PSK_START;
    psk->power     = 0;
    psk->floor     = 0;
    psk->blocks    = 0;
    psk->is_ready  = 0;
    psk->work_rate = NULL;

    unsigned shortest = psk->rates[0].width_ns;
    unsigned longest  = psk->rates[0].width_ns;
    for (unsigned n = 1; n < psk->num_rates; ++n) {
        shortest = MIN(shortest, psk->rates[n].width_ns);
        longest  = MAX(longest, psk->rates[n].width_ns);
    }
    psk->decim = get_decim(shortest, samp_rate);

    for (unsigned n = 0; n < psk->num_rates; ++n) {
        psk_rate_t *r  = &psk->rates[n];
        r->decim       = get_decim(r->width_ns, samp_rate / psk->decim);
        uint64_t width = ((uint64_t)r->width_ns * samp_rate / 1000000 << 16) / 1000 / (psk->decim * r->decim);
        r->width       = (uint32_t)MIN(width, 1 << 28);
        r->shift       = 0;
        while (r->width >> r->shift > 64 << 16) {
            r->shift += 1;
        }
        r->next     = 0;
        r->is_done  = 0;
        r->is_found = 0;
    }

    // room for 1500 bits
    uint64_t const size = (uint64_t)longest * samp_rate / 1000000 * 1500 / 1000 / psk->decim;
    psk->size           = (unsigned)MIN(size, 1 << 20) / PSK_BLOCK * PSK_BLOCK;
    psk->size           = MAX(psk->size, 8 * PSK_HOLD * PSK_BLOCK);

    psk->buf = malloc(psk->size * sizeof(*psk->buf));
    if (!psk->buf) {
        FATAL_MALLOC("psk_demod_setup()");
    }
    psk->work = malloc(psk->size * sizeof(*psk->work));
    if (!psk->work) {
        FATAL_MALLOC("psk_demod_setup()");
    }
    psk->sums = malloc((psk->size + 1) * 2 * sizeof(*psk->sums));
    if (!psk->sums) {
        FATAL_MALLOC("psk_demod_setup()");
    }
}

/// Remove the demodulated samples.
static void psk_demod_done(psk_demod_t *psk)
{
    unsigned const keep = psk->is_cut ? MIN(psk->keep, psk->len) : psk->len;
    memmove(psk->buf, psk->buf + keep, (psk->len - keep) * sizeof(*psk->buf));
    psk->len -= keep;
    for (unsigned n = 0; n < psk->num_rates; ++n) {
        psk_rate_t *r = &psk->rates[n];
        r->next -= MIN(r->next, keep);
        r->is_done  = 0;
        r->is_found = 0;
    }
    psk->active   = psk->is_cut;
    psk->is_ready = 0;
}

static void set_ready(psk_demod_t *psk, int is_cut)
{
    psk->is_ready  = 1;
    psk->is_cut    = is_cut;
    psk->keep      = psk->len;
    psk->work_rate = NULL;
}

/// Check the power of the last block, returns 1 if there is a signal.
static int check_power(psk_demod_t *psk, unsigned min_level)
{
    uint64_t power = get_power(psk->buf + psk->len - PSK_BLOCK, PSK_BLOCK);
    if (psk->blocks == 0) {
        psk->power = power;
        psk->floor = power;
    }
    // limited, to see the end of a strong signal soon
    power       = MIN(power, psk->floor * 3 / 2);
    psk->blocks = MIN(psk->blocks + 1, PSK_NOISE_AVERAGE);
    psk->power += ((int64_t)power - (int64_t)psk->power) / (int)MIN(psk->blocks, PSK_AVERAGE);

    unsigned average = psk->blocks;
    if (psk->power * 5 < psk->floor * 4) {
        average = PSK_AVERAGE / 4; // the signal was there from the start
    }
    else if (psk->active && psk->blocks > PSK_START) {
        average *= 4;
    }
    psk->floor += ((int64_t)psk->power - (int64_t)psk->floor) / (int)average;

    uint64_t const min_power = (uint64_t)min_level * min_level << 18; // the samples are twice the level
    return psk->power * 25 > psk->floor * 26 && psk->power > min_power;
}

unsigned psk_demod_push(psk_demod_t *psk, void const *iq_buf, int sample_size, unsigned len, uint32_t samp_rate, unsigned min_level, int *ready)
{
    *ready = 0;
    if (psk->samp_rate != samp_rate) {
        if (!psk->num_rates) {
            return len;
        }
        psk_demod_setup(psk, samp_rate);
    }
    if (psk->is_ready) {
        psk_demod_done(psk);
    }
    if (len == 0) {
        if (psk->active && psk->len) {
            set_ready(psk, 0);
            *ready = 1;
        }
        return 0;
    }

    unsigned const decim = psk->decim;
    int32_t const scale  = (sample_size == 2 ? 128 * 65536 : 65536) / decim; // CU8 is scaled to 16 bit

    uint8_t const *cu8  = iq_buf;
    int16_t const *cs16 = iq_buf;

    unsigned pos = 0;
    while (pos < len) {
        // blocks end at multiples of the size
        unsigned const stop = psk->len - psk->len % PSK_BLOCK + PSK_BLOCK;
        while (psk->len < stop && pos < len) {
            unsigned const end = MIN(pos + decim - psk->acc_n, len);
            psk->acc_n += end - pos;
            for (; pos < end; ++pos) {
                if (sample_size == 2) {
                    psk->acc_i += 2 * cu8[2 * pos] - 255;
                    psk->acc_q += 2 * cu8[2 * pos + 1] - 255;
                }
                else {
                    psk->acc_i += cs16[2 * pos];
                    psk->acc_q += cs16[2 * pos + 1];
                }
            }
            if (psk->acc_n == decim) {
                psk->buf[psk->len++] = (iq16_t){((int64_t)psk->acc_i * scale) >> 16, ((int64_t)psk->acc_q * scale) >> 16};
                psk->acc_i           = 0;
                psk->acc_q           = 0;
                psk->acc_n           = 0;
            }
        }
        if (psk->len < stop) {
            break; // block not complete
        }

        if (check_power(psk, min_level)) {
            psk->hold   = PSK_HOLD;
            psk->active = 1;
        }
        else if (psk->hold > 0) {
            psk->hold -= 1;
        }

        if (psk->active && (psk->hold == 0 || psk->len >= psk->size)) {
            set_ready(psk, psk->hold > 0);
            *ready = 1;
            break;
        }
        if (!psk->active && psk->len >= 2 * PSK_HOLD * PSK_BLOCK) {
            // keep some samples before the signal
            psk->len = PSK_HOLD * PSK_BLOCK;
            memcpy(psk->buf, psk->buf + PSK_HOLD * PSK_BLOCK, PSK_HOLD * PSK_BLOCK * sizeof(*psk->buf));
        }
    }
    return pos;
}

/// Get the samples for a bit rate.
static void prepare(psk_demod_t *psk, psk_rate_t *r)
{
    if (psk->work_rate == r) {
        return;
    }
    psk->work_rate       = r;
    unsigned const decim = r->decim;
    int32_t const scale  = 65536 / decim;
    for (unsigned n = 0; n < psk->len / decim; ++n) {
        int32_t i = 0;
        int32_t q = 0;
        for (unsigned k = 0; k < decim; ++k) {
            i += psk->buf[n * decim + k].i;
            q += psk->buf[n * decim + k].q;
        }
        psk->work[n] = (iq16_t){((int64_t)i * scale) >> 16, ((int64_t)q * scale) >> 16};
    }
    // the samples before or after the signals are noise
    unsigned const part = 8 * PSK_BLOCK;
    r->noise            = UINT64_MAX;
    for (unsigned n = 0; n == 0 || n + part <= psk->len / decim; n += part) {
        r->noise = MIN(r->noise, get_power(psk->work + n, MIN(part, psk->len / decim)));
    }
}

/// Mix with a carrier and sum up.
static void mix(psk_demod_t *psk, unsigned start, unsigned len, int32_t step)
{
    iq16_t const *in = psk->work + start;
    uint32_t *sums   = psk->sums;
    uint32_t angle   = 0;
    uint32_t sum_i   = 0;
    uint32_t sum_q   = 0;
    for (unsigned n = 0; n < len; ++n) {
        iq32_t const u  = unit(psk, angle);
        sums[2 * n]     = sum_i;
        sums[2 * n + 1] = sum_q;
        // the sums can overflow, the differences don't
        sum_i += (in[n].i * (u.i >> 1) + in[n].q * (u.q >> 1)) >> 14;
        sum_q += (in[n].q * (u.i >> 1) - in[n].i * (u.q >> 1)) >> 14;
        angle += (uint32_t)step;
    }
    sums[2 * len]     = sum_i;
    sums[2 * len + 1] = sum_q;
}

/// Sum of the mixed samples up to a position, a fractional sample is interpolated.
static inline uint32_t sum_at(uint32_t const *sums, uint64_t pos)
{
    unsigned const n = (unsigned)(pos >> 16);
    int32_t const f  = pos >> 2 & 0x3fff;
    return sums[2 * n] + (((int32_t)(sums[2 * n + 2] - sums[2 * n]) * f) >> 14);
}

/// Integrate the mixed samples.
static inline iq32_t integrate(uint32_t const *sums, uint64_t from, uint32_t width, unsigned shift)
{
    int32_t const i = (int32_t)(sum_at(sums, from + width) - sum_at(sums, from));
    int32_t const q = (int32_t)(sum_at(sums + 1, from + width) - sum_at(sums + 1, from));
    return (iq32_t){i >> shift, q >> shift};
}

/// The sums at the last positions, for the integral over a whole bit at each bit phase.
typedef struct {
    uint32_t i[PSK_PHASES];
    uint32_t q[PSK_PHASES];
} integral_t;

/// Integrate over a whole bit, starts at bit phase n. Call this for each n from 0.
static inline iq32_t next_integral(uint32_t const *sums, integral_t *last, unsigned n, psk_rate_t const *r)
{
    for (unsigned k = n ? PSK_PHASES : 0; k < PSK_PHASES; ++k) {
        uint64_t const pos = (uint64_t)r->width * k / PSK_PHASES;
        last->i[k]         = sum_at(sums, pos);
        last->q[k]         = sum_at(sums + 1, pos);
    }
    uint64_t const pos = (uint64_t)r->width * (n + PSK_PHASES) / PSK_PHASES;
    uint32_t const i   = sum_at(sums, pos);
    uint32_t const q   = sum_at(sums + 1, pos);
    unsigned const k   = n % PSK_PHASES;
    iq32_t const x     = {(int32_t)(i - last->i[k]) >> r->shift, (int32_t)(q - last->q[k]) >> r->shift};
    last->i[k]         = i;
    last->q[k]         = q;
    return x;
}

/// Carrier offset as phase step for each sample, from the average phase change over some samples.
static int32_t coarse_step(iq16_t const *in, unsigned len, uint32_t width)
{
    uint32_t step = 0;
    for (unsigned lag = 1; lag == 1 || 3 * lag <= width >> 16; lag *= 2) {
        iq64_t sum = {0};
        for (unsigned n = lag; n < len; ++n) {
            iq16_t const a = in[n];
            iq16_t const b = in[n - lag];
            sum.i += a.i * b.i / 2 + a.q * b.q / 2;
            sum.q += a.q * b.i / 2 - a.i * b.q / 2;
        }
        uint32_t angle;
        polar64(sum, &angle);
        step += (int32_t)(angle - lag * step) / (int)lag;
    }
    return (int32_t)step;
}

/// Check a window for a signal, returns the coherence between the bits, scaled by 256.
///
/// The carrier offset can be off by multiples of half the bit rate.
static unsigned check_window(psk_demod_t *psk, psk_rate_t const *r, unsigned start, unsigned len, int32_t *step, int64_t *energy)
{
    *step = coarse_step(psk->work + start, len, r->width);
    mix(psk, start, len, *step);

    uint32_t const width = r->width;
    unsigned const num   = (unsigned)((((uint64_t)(len - 1) << 16) - width) * PSK_PHASES / width);
    iq32_t *squares      = psk->squares;
    uint32_t mags[PSK_WINDOW * PSK_PHASES];
    integral_t bit            = {{0}, {0}};
    iq64_t next[PSK_PHASES]   = {{0}};
    uint64_t norm[PSK_PHASES] = {0};
    for (unsigned n = 0; n < num; ++n) {
        squares[n] = squared(next_integral(psk->sums, &bit, n, r));
        mags[n]    = magnitude(squares[n]);
        if (n >= PSK_PHASES) {
            add_product(&next[n % PSK_PHASES], squares[n], squares[n - PSK_PHASES]);
            norm[n % PSK_PHASES] += (uint64_t)mags[n] * mags[n - PSK_PHASES];
        }
    }
    unsigned best    = 0;
    uint32_t angle   = 0;
    uint64_t largest = 0;
    for (unsigned p = 0; p < PSK_PHASES; ++p) {
        uint32_t a;
        uint64_t const m = polar64(next[p], &a);
        if (m > largest) {
            largest = m;
            angle   = a;
            best    = p;
        }
    }
    *energy = 0;
    if (!norm[best]) {
        return 0;
    }
    // The square has twice the phase change. The result can be off by half the bit rate.
    int32_t const turn = (int32_t)angle / 2;
    *step += (int64_t)turn * 65536 / (int64_t)width;

    unsigned const coherence = (unsigned)((largest << 8) / norm[best]);

    // a carrier without phase changes is not PSK, e.g. a DC offset, OOK, or FSK
    iq64_t sum     = {0};
    iq32_t was     = {0};
    uint64_t power = 0;
    for (unsigned n = best; n < num; n += PSK_PHASES) {
        iq32_t const x = integrate(psk->sums, (uint64_t)width * n / PSK_PHASES, width, r->shift);
        add_product(&sum, x, was);
        was = x;
        // the energy of a bit is the square divided by the width, less the noise
        power += (uint64_t)mags[n] * mags[n];
        *energy -= (int64_t)(r->noise >> 16);
    }
    *energy += (int64_t)((power / (width >> 8) << 2 * r->shift) << 8);
    *energy *= r->decim;
    uint64_t const same = polar64(sum, &angle);
    int32_t const along = unit(psk, angle - (uint32_t)turn).i;
    if (along > 0 && (same >> 8) * along > (norm[best] >> 8) * (32768 / 4 * 3)) {
        return 0;
    }
    return coherence;
}

/// Find the next signal of a bit rate.
static void find_signal(psk_demod_t *psk, psk_rate_t *r)
{
    prepare(psk, r);
    unsigned const len = psk->len / r->decim;
    unsigned const win = (unsigned)((uint64_t)r->width * PSK_WINDOW >> 16);
    unsigned const hop = win / 2;

    unsigned pos      = r->next / r->decim;
    unsigned first    = 0;
    unsigned last     = 0;
    int found         = 0;
    int missed        = 0;
    iq64_t turns      = {0};
    int64_t steps     = 0;
    int64_t weight    = 0;
    int64_t energy    = 0;
    for (; pos + hop < len; pos += hop) {
        if (found >= PSK_MAX_BITS * 2 / PSK_WINDOW - 6) {
            break; // too long, the rest is the next signal
        }
        int32_t step;
        int64_t e;
        int64_t const coherence = check_window(psk, r, pos, MIN(win, len - pos), &step, &e);
        if (coherence > 90) {
            // the offset can be off by half the bit rate, compare twice the phase change of a bit
            iq32_t const x = unit(psk, (uint32_t)(2 * bit_turn(step, r->width)));
            iq64_t diff    = {turns.i * x.i + turns.q * x.q, turns.i * x.q - turns.q * x.i};
            uint32_t angle = 0;
            if (found) {
                polar64(diff, &angle);
                angle = MIN(angle, -angle);
            }
            if (found > 1 && angle > 70 * DEGREE) {
                break; // a different signal
            }
            if (!found || angle > 34 * DEGREE * MIN(found, 5)) {
                // a new signal, or the first window was noise
                first  = pos;
                found  = 0;
                turns  = (iq64_t){0};
                steps  = 0;
                weight = 0;
                energy = 0;
            }
            int64_t const w = coherence * coherence;
            found += 1;
            missed = 0;
            last   = MIN(pos + win, len);
            turns.i += w * x.i;
            turns.q += w * x.q;
            steps += w * step;
            weight += w;
            energy += e;
        }
        else if (found > 1) {
            if (++missed > 1) {
                break;
            }
        }
        else {
            found = 0;
        }
    }
    if (found < 2) {
        // a signal needs two windows, look again at the end with more samples
        r->next    = (found ? first : pos) * r->decim;
        r->is_done = 1;
        return;
    }

    // the average, and the multiple of half the bit rate that is the closest to the coarse offsets
    uint32_t angle;
    polar64(turns, &angle);
    int64_t turn = (int32_t)angle / 2;
    turn += ((bit_turn((int32_t)(steps / weight), r->width) - turn + HALF_TURN / 2) >> 31) * HALF_TURN;
    r->step = (int32_t)(uint32_t)(turn * 65536 / (int64_t)r->width);

    r->energy   = energy;
    r->next     = MAX(pos, last - hop) * r->decim;
    r->first    = (first > hop ? first - hop : 0) * r->decim;
    r->last     = MIN(last + hop, len) * r->decim;
    r->is_cut   = psk->is_cut && last + hop >= len && first > len / 4;
    r->is_found = 1;
}

/// Find the bits and integrate the center of each one, returns the average magnitude.
static uint64_t find_bits(psk_demod_t *psk, psk_rate_t const *r, unsigned start, unsigned len, int32_t step, bits_t *bits)
{
    mix(psk, start, len, step);

    // the magnitude is the largest if integrated over a whole bit
    uint32_t const width = r->width;
    unsigned const num   = (unsigned)((((uint64_t)(len - 1) << 16) - width) / width) * PSK_PHASES;
    iq32_t *parts        = psk->points; // not used yet
    unsigned num_parts   = 0;
    integral_t bit       = {{0}, {0}};
    iq64_t part          = {0};
    iq64_t drift         = {0};
    uint32_t angle;
    for (unsigned n = 0; n < num; ++n) {
        uint32_t const m = magnitude(next_integral(psk->sums, &bit, n, r));
        iq32_t const u   = unit(psk, n % PSK_PHASES * (HALF_TURN / (PSK_PHASES / 2)));
        part.i += (int64_t)m * u.i;
        part.q += (int64_t)m * u.q;
        if ((n + 1) % (PSK_CLOCK_BITS * PSK_PHASES) == 0 || n + 1 == num) {
            parts[num_parts] = (iq32_t){part.i >> 18, part.q >> 18};
            if (num_parts > 0) {
                add_product(&drift, parts[num_parts], parts[num_parts - 1]);
            }
            num_parts += 1;
            part = (iq64_t){0};
        }
    }
    // the clock error is a change of the timing
    int32_t slope = 0;
    if (num_parts > 3) {
        polar64(drift, &angle);
        slope = (int32_t)angle;
    }
    iq64_t sum = {0};
    for (unsigned n = 0; n < num_parts; ++n) {
        iq32_t const x = turn_back(psk, parts[n], n * (uint32_t)slope);
        sum.i += x.i;
        sum.q += x.q;
    }
    polar64(sum, &angle);
    // the timing is for the middle of the parts
    angle -= (uint32_t)(slope / 2);
    bits->width = width + (int32_t)((int64_t)width * slope / PSK_CLOCK_BITS >> 32);
    bits->start = (uint32_t)(((uint64_t)width * angle) >> 32);

    uint64_t total = 0;
    uint64_t pos   = bits->start;
    bits->num      = 0;
    for (; pos + 2 * (uint64_t)bits->width + 65536 < (uint64_t)len << 16 && bits->num < PSK_MAX_BITS; pos += bits->width) {
        iq32_t const x           = integrate(psk->sums, pos + PSK_BETWEEN(bits->width) / 2, PSK_CENTER(bits->width), r->shift);
        psk->points[bits->num++] = x;
        total += magnitude(x);
    }
    return bits->num ? total / bits->num : 0;
}

/// Get the squares of the points, returns the remaining phase change of the carrier for each bit.
static int32_t get_squares(psk_demod_t *psk, unsigned num)
{
    iq32_t *squares = psk->squares;
    iq64_t turn     = {0};
    uint32_t angle;
    for (unsigned n = 0; n < num; ++n) {
        squares[n] = squared(psk->points[n]);
        if (n > 0) {
            add_product(&turn, squares[n], squares[n - 1]);
        }
    }
    polar64(turn, &angle);
    int32_t const rest = (int32_t)angle / 2;
    for (unsigned n = 0; n < num; ++n) {
        squares[n] = turn_back(psk, squares[n], 2 * n * (uint32_t)rest);
    }
    return rest;
}

/// Find the first bit and the end of the signal, returns 0 if there is none.
static int trim_noise(psk_demod_t *psk, unsigned num, unsigned *first, unsigned *end)
{
    iq32_t const *squares = psk->squares;
    *first                = num;
    *end                  = 0;
    uint32_t limit        = 0;
    for (int pass = 0; pass < 2; ++pass) {
        iq32_t around = {0};
        uint32_t mags = 0;
        for (unsigned n = 0; n < num + PSK_SMOOTH; ++n) {
            if (n < num) {
                around.i += squares[n].i;
                around.q += squares[n].q;
                mags += magnitude(squares[n]);
            }
            if (n > 2 * PSK_SMOOTH) {
                iq32_t const old = squares[n - 2 * PSK_SMOOTH - 1];
                around.i -= old.i;
                around.q -= old.q;
                mags -= magnitude(old);
            }
            uint32_t const m = magnitude(around);
            if (n < PSK_SMOOTH || m * 5 < mags * 2) {
                continue;
            }
            if (pass == 0) {
                limit = MAX(limit, m * 2 / 5);
            }
            else if (m >= limit) {
                *first = MIN(*first, n - PSK_SMOOTH);
                *end   = n - PSK_SMOOTH + 1;
            }
        }
    }
    if (*first >= *end) {
        return 0;
    }
    *first = *first > PSK_SMOOTH ? *first - PSK_SMOOTH : 0;
    *end   = MIN(*end + 2 * PSK_SMOOTH, num); // the data can be weaker than the preamble
    return 1;
}

/// Demodulate a signal, returns 0 if there is none.
static int slice(psk_demod_t *psk, psk_rate_t *r, pulse_data_t *pulses)
{
    prepare(psk, r);
    unsigned const start = r->first / r->decim;
    unsigned const len   = r->last / r->decim - start;

    // The carrier offset can be off by half the bit rate, the right one has the largest magnitude.
    int32_t const half  = (int32_t)(((uint64_t)HALF_TURN << 16) / r->width);
    int32_t const steps[] = {
            (int32_t)((uint32_t)r->step - (uint32_t)half),
            (int32_t)((uint32_t)r->step + (uint32_t)half),
            r->step,
    };
    bits_t bits   = {0};
    uint64_t best = 0;
    unsigned use  = 0;
    for (unsigned k = 0; k < 3; ++k) {
        uint64_t const m = find_bits(psk, r, start, len, steps[k], &bits);
        if (m > best) {
            best = m;
            use  = k;
        }
    }
    if (use != 2) {
        find_bits(psk, r, start, len, steps[use], &bits);
    }

    int32_t const rest = get_squares(psk, bits.num);
    unsigned first;
    unsigned end;
    if (!trim_noise(psk, bits.num, &first, &end)) {
        return 0;
    }

    // turn each bit with the average carrier phase of the bits around it
    iq32_t *points        = psk->points;
    iq32_t const *squares = psk->squares;
    iq32_t around         = {0};
    uint32_t carrier      = 0;
    uint64_t strength     = 0;
    uint32_t angle;
    for (unsigned n = first; n < MIN(first + PSK_SMOOTH, end); ++n) {
        around.i += squares[n].i;
        around.q += squares[n].q;
    }
    for (unsigned n = first; n < end; ++n) {
        if (n + PSK_SMOOTH < end) {
            around.i += squares[n + PSK_SMOOTH].i;
            around.q += squares[n + PSK_SMOOTH].q;
        }
        if (n > first + PSK_SMOOTH) {
            around.i -= squares[n - PSK_SMOOTH - 1].i;
            around.q -= squares[n - PSK_SMOOTH - 1].q;
        }
        // keep the closer one of the two possible phases
        polar(around.i, around.q, &angle);
        angle /= 2;
        carrier = angle + ((carrier - angle + HALF_TURN / 2) & HALF_TURN);

        uint32_t const back  = n * (uint32_t)rest + carrier;
        uint64_t const pos   = bits.start + (uint64_t)bits.width * (n + 1) - PSK_BETWEEN(bits.width) / 2;
        iq32_t const between = integrate(psk->sums, pos, PSK_BETWEEN(bits.width), r->shift);
        points[n]            = (iq32_t){turn_back(psk, points[n], back).i, turn_back(psk, between, back).i};
        strength += (uint32_t)abs(points[n].i);
    }

    // Find the most likely phases. The signal between two bits is weak if the phase changes.
    int64_t const same = strength * 3 / (10 * (end - first)); // half of the expected magnitude
    uint8_t *from      = (uint8_t *)psk->squares; // not used anymore
    int64_t up         = points[first].i;
    int64_t down       = -points[first].i;
    for (unsigned n = first + 1; n < end; ++n) {
        int64_t const up_same   = up + points[n - 1].q - same;
        int64_t const down_same = down - points[n - 1].q - same;
        // a bit for each phase, set if the phase changes
        from[n]              = (down > up_same) | (up > down_same) << 1;
        int64_t const was_up = up;
        up                   = MAX(up_same, down) + points[n].i;
        down                 = MAX(down_same, was_up) - points[n].i;
    }
    unsigned state = down > up;
    for (unsigned n = end - 1; n > first; --n) {
        from[n] = from[n] >> state & 1;
        state ^= from[n];
    }

    // pulses and gaps are the two phases
    unsigned const scale = r->decim * psk->decim;
    unsigned edges       = 0;
    unsigned was         = 0;
    pulse_data_clear(pulses);
    for (unsigned n = first; n <= end; ++n) {
        if (n > first && n < end && !from[n]) {
            continue;
        }
        unsigned const pos = (unsigned)(((bits.start + (uint64_t)bits.width * n) * scale + 32768) >> 16);
        if (n > first) {
            int *widths             = edges % 2 ? pulses->pulse : pulses->gap;
            widths[(edges - 1) / 2] = (int)(pos - was);
        }
        else {
            pulses->start_ago = psk->len * psk->decim - start * scale - pos;
        }
        pulses->end_ago = psk->len * psk->decim - start * scale - pos;
        was             = pos;
        edges += 1;
    }
    pulses->num_pulses  = edges / 2;
    pulses->sample_rate = psk->samp_rate;

    unsigned const from_pos = start + (unsigned)((bits.start + (uint64_t)bits.width * first) >> 16);
    unsigned const to_pos   = start + (unsigned)((bits.start + (uint64_t)bits.width * end) >> 16);
    uint64_t const power    = get_power(psk->work + from_pos, to_pos - from_pos);

    // the level is half the magnitude of the samples
    uint64_t const noise      = MIN(r->noise, power);
    pulses->ook_high_estimate = (int)isqrt64((power - noise) >> 2) >> 8;
    pulses->ook_low_estimate  = (int)isqrt64(noise >> 2) >> 8;
    int64_t const step        = steps[use] + (int64_t)rest * 65536 / (int64_t)bits.width;
    pulses->fsk_f1_est        = (int)(step / (int)scale / 65536);
    return 1;
}

/// Compare signals of two bit rates.
static int is_better(psk_rate_t const *a, psk_rate_t const *b)
{
    // Bits that are too short have the same energy, too long ones less than half of it.
    return a->width_ns > b->width_ns ? a->energy > b->energy / 10 * 7 : a->energy / 10 * 7 >= b->energy;
}

/// Find the next signal, with the best one of the bit rates.
static psk_rate_t *find_best(psk_demod_t *psk)
{
    psk_rate_t *best = NULL;
    for (unsigned n = 0; n < psk->num_rates; ++n) {
        psk_rate_t *r = &psk->rates[n];
        if (r->width < 2 << 16) {
            r->is_done = 1; // sample rate too low
            r->next    = psk->len;
        }
        if (!r->is_found && !r->is_done) {
            find_signal(psk, r);
        }
        if (r->is_found && (!best || r->first < best->first)) {
            best = r;
        }
    }
    // compare to all signals of the other bit rates at the same time
    unsigned n = 0;
    while (best && n < psk->num_rates) {
        psk_rate_t *r = &psk->rates[n];
        if (r != best && !r->is_found && !r->is_done) {
            find_signal(psk, r);
        }
        if (r == best || !r->is_found || r->first >= best->last) {
            ++n;
        }
        else if (r->last <= best->first) {
            best = r; // an earlier one
            n    = 0;
        }
        else if (is_better(r, best)) {
            best->is_found = 0;
            best           = r;
            n              = 0;
        }
        else {
            r->is_found = 0;
        }
    }
    return best;
}

int psk_demod_next(psk_demod_t *psk, pulse_data_t *pulses)
{
    while (psk->is_ready) {
        psk_rate_t *best = find_best(psk);
        if (!best || best->is_cut) {
            // go on with more samples
            unsigned keep = best ? best->first : psk->len;
            for (unsigned n = 0; n < psk->num_rates; ++n) {
                psk_rate_t *r = &psk->rates[n];
                if (best) {
                    r->next = keep;
                }
                keep = MIN(keep, r->next);
            }
            psk->keep = keep;
            return 0;
        }

        int const ret  = slice(psk, best, pulses);
        best->is_found = 0;
        for (unsigned n = 0; n < psk->num_rates; ++n) {
            psk_rate_t *r = &psk->rates[n];
            if (r != best && !r->is_found && !r->is_done) {
                r->next = MAX(r->next, best->last);
            }
        }
        if (ret) {
            return 1;
        }
    }
    return 0;
}
