/** @file
    BPSK demodulation.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "psk_demod.h"

#include "c_util.h" // for MIN(), MAX()
#include "fatal.h"

#include <math.h>
#include <stdlib.h>

/// Longest filter in processed samples.
#define PSK_MAX_WIDTH 64

/// Samples processed at a time, quiet blocks are skipped.
#define PSK_BLOCK 64

/// Size of the sine table, a power of 2.
#define PSK_SINE_BITS 10
#define PSK_SINE_SIZE (1 << PSK_SINE_BITS)

// Angles are 32 bit, a full turn is 2^32 and overflows are fine.
#define QUARTER_TURN 0x40000000U
#define HALF_TURN    0x80000000U

typedef struct {
    int32_t i;
    int32_t q;
} iq_t;

/// Running average, the sum is scaled by the length.
typedef struct {
    int64_t i;
    int64_t q;
} iq_avg_t;

struct psk_demod {
    float bit_width;    ///< shortest bit period in us
    uint32_t samp_rate; ///< sample rate of the current setup
    unsigned decim;     ///< input samples for each processed sample
    unsigned width;     ///< filter length in processed samples, half of the shortest bit
    unsigned avg_shift; ///< length of the running averages, about 10 bits, as power of 2
    unsigned hold;      ///< blocks left to process after a signal

    int32_t acc_i; ///< sum of input samples for the next processed sample
    int32_t acc_q;
    unsigned acc_n;
    int16_t y;     ///< last output
    int16_t noise; ///< magnitude of the last quiet block

    iq_t last;      ///< last processed sample
    iq_avg_t step;  ///< average change between two samples, a coarse estimate of the carrier offset
    uint32_t freq;  ///< used carrier offset, phase step for each sample
    uint32_t nco;   ///< phase of the oscillator to remove the carrier offset

    unsigned pos;                  ///< position in the filter
    int32_t hist_i[PSK_MAX_WIDTH]; ///< mixed samples in the filter
    int32_t hist_q[PSK_MAX_WIDTH];
    int32_t sum_i;
    int32_t sum_q;

    unsigned square_pos;
    iq_t squares[2 * PSK_MAX_WIDTH]; ///< last squared samples, this removes the modulation
    iq_avg_t square_step; ///< average change of the squared signal over a bit
    iq_avg_t square;      ///< average of the squared signal, without the remaining offset
    int32_t turn;         ///< remaining carrier offset, phase step for each sample
    uint32_t turned;      ///< sum of the remaining phase steps
    uint32_t carrier;     ///< carrier phase
    int32_t level;        ///< average magnitude
    int phase;            ///< current phase, 1 or 0

    int16_t sine[PSK_SINE_SIZE]; ///< a full turn, scaled by 32767
};

/// Add a * conj(b) to a running average.
static inline void average_mul_conj(iq_avg_t *avg, iq_t a, iq_t b, unsigned shift)
{
    avg->i += (int64_t)a.i * b.i + (int64_t)a.q * b.q - (avg->i >> shift);
    avg->q += (int64_t)a.q * b.i - (int64_t)a.i * b.q - (avg->q >> shift);
}

/// Cosine and sine of an angle, scaled by 32767.
static inline iq_t from_angle(psk_demod_t const *psk, uint32_t angle)
{
    unsigned const idx = angle >> (32 - PSK_SINE_BITS);
    return (iq_t){psk->sine[(idx + PSK_SINE_SIZE / 4) % PSK_SINE_SIZE], psk->sine[idx]};
}

/// Rotate by a negative angle, the magnitude of x has to be less than 65536.
static inline iq_t rotate_back(psk_demod_t const *psk, iq_t x, uint32_t angle)
{
    iq_t const r = from_angle(psk, angle);
    return (iq_t){(x.i * r.i + x.q * r.q) >> 15, (x.q * r.i - x.i * r.q) >> 15};
}

/// Angle of a vector with the CORDIC algorithm.
static uint32_t to_angle(iq_avg_t v)
{
    static uint32_t const steps[16] = {
        536870912, 316933406, 167458907, 85004756, 42667331, 21354465,
        10679838, 5340245, 2670163, 1335087, 667544, 333772,
        166886, 83443, 41722, 20861};

    // scale to 28 bits
    int64_t const max = MAX(v.i < 0 ? -v.i : v.i, v.q < 0 ? -v.q : v.q);
    if (max == 0) {
        return 0;
    }
    int down = 0;
    while (max >> down >= 1 << 28) {
        ++down;
    }
    int up = 0;
    while (max << up < 1 << 27) {
        ++up;
    }
    int32_t x = down ? v.i >> down : v.i * (1 << up);
    int32_t y = down ? v.q >> down : v.q * (1 << up);

    uint32_t angle = 0;
    if (x < 0) {
        x     = -x;
        y     = -y;
        angle = HALF_TURN;
    }
    for (int k = 0; k < 16; ++k) {
        int32_t const dx = x >> k;
        int32_t const dy = y >> k;
        if (y > 0) {
            x += dy;
            y -= dx;
            angle += steps[k];
        }
        else {
            x -= dy;
            y += dx;
            angle -= steps[k];
        }
    }
    return angle;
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

/// Magnitude of a vector, within 4%.
static uint32_t magnitude(int32_t i, int32_t q)
{
    uint32_t const a  = i < 0 ? -i : i;
    uint32_t const b  = q < 0 ? -q : q;
    uint32_t const hi = MAX(a, b);
    uint32_t const lo = MIN(a, b);
    return MAX(hi, hi - hi / 8 + lo / 2);
}

psk_demod_t *psk_demod_create(float bit_width)
{
    psk_demod_t *psk = calloc(1, sizeof(*psk));
    if (!psk) {
        WARN_CALLOC("psk_demod_create()");
        return NULL;
    }
    psk->bit_width = bit_width;
    return psk;
}

void psk_demod_free(psk_demod_t *psk)
{
    free(psk);
}

void psk_demod_reset(psk_demod_t *psk)
{
    *psk = (psk_demod_t){.bit_width = psk->bit_width};
}

static void psk_demod_setup(psk_demod_t *psk, uint32_t samp_rate)
{
    psk_demod_reset(psk);
    psk->samp_rate = samp_rate;
    for (unsigned n = 0; n < PSK_SINE_SIZE; ++n) {
        psk->sine[n] = (int16_t)lrintf(32767.0f * sinf(2.0f * (float)M_PI * n / PSK_SINE_SIZE));
    }

    // 8 samples per bit are enough, but keep 125 kHz of bandwidth for the carrier offset
    float const samples   = psk->bit_width * samp_rate * 1e-6f;
    unsigned const decim  = fminf(samples / 8, samp_rate / 125000);
    psk->decim            = MAX(decim, 1);
    unsigned const width  = fminf(samples / psk->decim / 2, PSK_MAX_WIDTH);
    psk->width            = MAX(width, 2);
    psk->avg_shift        = (unsigned)lrintf(log2f(20 * psk->width));
}

/// Demodulate a block of decimated samples.
static void demod_block(psk_demod_t *psk, iq_t const *in, int16_t *out, unsigned len)
{
    unsigned const width     = psk->width;
    unsigned const lag       = 2 * width; // the shortest bit
    unsigned const avg_shift = psk->avg_shift;
    // full scale is 32768 for the input and 16384 for the output
    int32_t const scale = 32768 / width;

    for (unsigned n = 0; n < len; ++n) {
        iq_t x = in[n];

        // the phase changes are fast and up or down, the average step is the carrier offset
        average_mul_conj(&psk->step, x, psk->last, avg_shift);
        psk->last = x;

        if (n % 16 == 0) {
            // The coarse estimate depends on the data. Use it to find a signal, then follow the fine one.
            int32_t const diff = to_angle(psk->step) - psk->freq;
            if (abs(diff / 2) > (int32_t)(HALF_TURN / 5 / lag)) { // more than 1/5 turn for a bit
                psk->freq += diff;
                psk->square      = (iq_avg_t){0};
                psk->square_step = (iq_avg_t){0};
                psk->turn        = 0;
            }
            else {
                psk->turn = (int32_t)to_angle(psk->square_step) / (int32_t)(2 * lag);
                psk->freq += psk->turn * 2 / (int32_t)(5 * lag); // slow, over 40 bits
            }
        }

        // remove the carrier offset
        x = rotate_back(psk, x, psk->nco);
        psk->nco += psk->freq;

        // moving average
        unsigned const pos = psk->pos;
        psk->sum_i += x.i - psk->hist_i[pos];
        psk->sum_q += x.q - psk->hist_q[pos];
        psk->hist_i[pos] = x.i;
        psk->hist_q[pos] = x.q;
        psk->pos         = pos + 1 < width ? pos + 1 : 0;
        iq_t const avg   = {(psk->sum_i * scale) >> 16, (psk->sum_q * scale) >> 16};

        // the phase of the squared signal is twice the carrier phase
        iq_t const square = {(avg.i * avg.i - avg.q * avg.q) >> 14, (2 * avg.i * avg.q) >> 14};
        average_mul_conj(&psk->square_step, square, psk->squares[psk->square_pos], avg_shift);
        psk->squares[psk->square_pos] = square;
        psk->square_pos               = psk->square_pos + 1 < lag ? psk->square_pos + 1 : 0;

        iq_t const still = from_angle(psk, 2 * psk->turned);
        average_mul_conj(&psk->square, square, still, avg_shift);
        psk->turned += psk->turn;
        psk->carrier += psk->turn;
        if (n % 4 == 0) {
            // keep the closer one of the two possible phases
            uint32_t carrier = to_angle(psk->square) / 2 + psk->turned;
            if (carrier - psk->carrier + QUARTER_TURN >= HALF_TURN) {
                carrier += HALF_TURN;
            }
            psk->carrier = carrier;
        }
        if (n % 16 == 0) {
            // remove the scale of the average and the sine
            int32_t const power = magnitude((int32_t)(psk->square.i >> (avg_shift + 6)), (int32_t)(psk->square.q >> (avg_shift + 6)));
            psk->level          = isqrt64((uint64_t)power << 5); // the shifts are 14 for the square, -15 for the sine and 6 here
        }

        // the phases are opposite, decide at zero with a hysteresis
        int32_t const y = rotate_back(psk, avg, psk->carrier).i;
        if (y > psk->level / 3) {
            psk->phase = 1;
        }
        else if (y < -psk->level / 3) {
            psk->phase = 0;
        }
        out[n] = psk->phase ? MAX(psk->level, psk->noise) : psk->noise;
    }
}

unsigned psk_demod_bpsk(psk_demod_t *psk, void const *iq_buf, int sample_size, int16_t *y_buf, unsigned len, uint32_t samp_rate, float min_level)
{
    if (psk->samp_rate != samp_rate) {
        psk_demod_setup(psk, samp_rate);
    }
    unsigned const decim  = psk->decim;
    // the input full scale is twice the output
    uint32_t const min_power = (uint32_t)fminf(4.0f * min_level * min_level, (float)INT32_MAX);
    // CU8 is scaled to 16 bit
    int32_t const scale = (sample_size == 2 ? 128 * 65536 : 65536) / decim;

    uint8_t const *cu8  = iq_buf;
    int16_t const *cs16 = iq_buf;

    for (unsigned start = 0; start < len;) {
        iq_t in[PSK_BLOCK];
        int16_t out[PSK_BLOCK];

        // decimate
        unsigned const skip = decim - psk->acc_n; // input samples up to the first processed one
        unsigned pos        = start;
        unsigned count      = 0;
        uint32_t power      = 0;
        uint64_t power_sum  = 0;
        while (count < PSK_BLOCK && pos < len) {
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
                iq_t const x      = {((int64_t)psk->acc_i * scale) >> 16, ((int64_t)psk->acc_q * scale) >> 16};
                in[count++]       = x;
                uint32_t const p  = (uint32_t)(x.i * x.i) + (uint32_t)(x.q * x.q);
                power             = MAX(power, p);
                power_sum += p;
                psk->acc_i        = 0;
                psk->acc_q        = 0;
                psk->acc_n        = 0;
            }
        }

        // only process signals that the pulse detector can see
        if (power >= min_power) {
            psk->hold = 2;
        }
        if (psk->hold > 0) {
            psk->hold -= 1;
            demod_block(psk, in, out, count);
        }
        else if (count > 0) {
            // the pulse detector needs the noise level
            psk->noise = isqrt64(power_sum / count) / 2;
            for (unsigned n = 0; n < count; ++n) {
                out[n] = psk->noise;
            }
        }

        // repeat the output for each input sample
        unsigned next = start + skip - 1;
        for (unsigned n = 0; n < count; ++n) {
            while (start < next) {
                y_buf[start++] = psk->y;
            }
            psk->y = out[n];
            next += decim;
        }
        while (start < pos) {
            y_buf[start++] = psk->y;
        }
    }

    return psk->width * decim;
}
