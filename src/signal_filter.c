/** @file
    Find signals in IQ samples and filter them to their channel.

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    The envelope and the frequency of unfiltered samples have the noise of the
    whole bandwidth. A signal uses only a small part of it, a filter around the
    signal removes most of the noise:

    - Samples are stored while their average power is above the noise.
    - The correlation with the samples before gives the center and the deviation
      of the signal. Noise has no correlation, this also works for weak signals.
    - Two moving averages filter the samples around the center.
    - FSK with a large deviation is also tried with a filter for each tone, the
      frequency is the difference of the magnitudes.
    - FSK with a small deviation is also tried with a narrow filter and a slow
      low-pass filter for the frequency, such signals have a low bit rate.

    Everything is fixed point, an angle is a uint32_t with a full turn of 2^32.
*/

#include "signal_filter.h"

#include "c_util.h" // for MIN(), MAX()
#include "fatal.h"
#include "fixed_math.h"

#include <stdlib.h>
#include <string.h>

/// Samples for each check of the power.
#define SF_BLOCK 64

/// Blocks to average the power of a signal and of the noise.
#define SF_AVERAGE       64
#define SF_NOISE_AVERAGE 1024

/// Blocks to keep before a signal, and at the start until the noise is known.
#define SF_BEFORE 64
#define SF_START  256

/// Time to wait for more pulses after a signal in ms.
#define SF_HOLD_MS 40

/// Largest number of stored samples.
#define SF_MAX_SAMPLES (1 << 20)

/// Largest number of blocks for the correlation.
#define SF_CORR_BLOCKS 1024

/// Longest filter in samples.
#define SF_MAX_WIDTH 64

/// Half of the bandwidth for the modulation, in addition to the deviation, in Hz.
#define SF_MARGIN 12000

/// Smallest deviation to filter two tones, and largest half of the bandwidth of a tone in Hz.
#define SF_MIN_TONE 12000
#define SF_MAX_TONE 25000

/// Deviations to also filter with a narrow filter, in Hz.
#define SF_MIN_NARROW 1000
#define SF_MAX_NARROW 5000

/// Time constant of the low-pass filter for the frequency in samples, and the largest one
/// for a narrow filter. The FSK pulse detectors don't follow slower edges.
#define SF_SMOOTH     4
#define SF_MAX_SMOOTH 16

/// Magnitude of the filtered signal.
#define SF_LEVEL_BITS 13

typedef struct {
    int32_t i;
    int32_t q;
} iq32_t;

typedef struct {
    int64_t i;
    int64_t q;
} iq64_t;

/// Filter around a carrier, two moving averages.
typedef struct {
    uint32_t angle;
    uint32_t step;
    iq32_t sum[2];
    iq32_t line[2][SF_MAX_WIDTH];
} mixer_t;

struct signal_filter {
    uint32_t samp_rate;
    int sample_size;

    uint8_t *buf;     ///< stored samples in the input format
    uint32_t *powers; ///< power of each block
    unsigned len;     ///< number of stored samples
    unsigned active;  ///< a signal is stored
    unsigned hold;    ///< blocks left to store
    uint64_t power;   ///< average power, 8 fractional bits
    uint64_t floor;   ///< average power of the noise, 8 fractional bits
    unsigned blocks;  ///< number of averaged blocks, up to SF_NOISE_AVERAGE
    int is_ready;     ///< the signal can be read

    uint32_t center;    ///< center of the signal, phase step for each sample
    uint32_t deviation; ///< deviation of the signal, phase step for each sample
    unsigned level;     ///< magnitude of the signal, 16384 is full scale

    mixer_t mixers[2];
    int two_tones;  ///< use both mixers
    int smooth;     ///< time constant of the low-pass filter for the frequency in samples
    unsigned width; ///< length of the filter in samples
    int32_t scale;  ///< scale of the filtered samples, 24 fractional bits
    unsigned pos;   ///< next sample to filter
    unsigned slot;  ///< position in the filter
    iq32_t last;    ///< last filtered sample
    int32_t am;     ///< last magnitude, 8 fractional bits
    int32_t fm;     ///< last frequency, 8 fractional bits

    int16_t sine[SINE_TABLE_SIZE]; ///< a full turn, scaled by 32767
};

signal_filter_t *signal_filter_create(void)
{
    signal_filter_t *sf = calloc(1, sizeof(*sf));
    if (!sf) {
        WARN_CALLOC("signal_filter_create()");
        return NULL;
    }
    fill_sine_table(sf->sine);
    return sf;
}

void signal_filter_free(signal_filter_t *sf)
{
    if (sf) {
        free(sf->buf);
        free(sf->powers);
        free(sf);
    }
}

void signal_filter_reset(signal_filter_t *sf)
{
    sf->samp_rate = 0; // set up again with the next samples
}

static void setup(signal_filter_t *sf, int sample_size, uint32_t samp_rate)
{
    if (!sf->buf || sf->sample_size != sample_size) {
        free(sf->buf);
        sf->buf = malloc((size_t)SF_MAX_SAMPLES * sample_size);
        if (!sf->buf) {
            FATAL_MALLOC("signal_filter_push()");
        }
    }
    if (!sf->powers) {
        sf->powers = malloc(SF_MAX_SAMPLES / SF_BLOCK * sizeof(*sf->powers));
        if (!sf->powers) {
            FATAL_MALLOC("signal_filter_push()");
        }
    }
    sf->samp_rate   = samp_rate;
    sf->sample_size = sample_size;
    sf->len         = 0;
    sf->active      = 1; // the input could start with a signal
    sf->hold        = SF_START;
    sf->blocks      = 0;
    sf->is_ready    = 0;
}

/// A stored sample, scaled to 16 bit.
static inline iq32_t get_sample(signal_filter_t const *sf, unsigned pos)
{
    if (sf->sample_size == 2) {
        uint8_t const *cu8 = sf->buf + 2 * (size_t)pos;
        return (iq32_t){256 * cu8[0] - 32640, 256 * cu8[1] - 32640};
    }
    int16_t const *cs16 = (int16_t const *)sf->buf + 2 * (size_t)pos;
    return (iq32_t){cs16[0], cs16[1]};
}

/// Average of the squares in a block, for samples scaled to 16 bit.
static uint32_t get_power(signal_filter_t const *sf, unsigned pos)
{
    if (sf->sample_size == 2) {
        uint8_t const *cu8 = sf->buf + 2 * (size_t)pos;
        uint32_t sum       = 0;
        for (unsigned n = 0; n < 2 * SF_BLOCK; ++n) {
            int32_t const x = 2 * cu8[n] - 255;
            sum += x * x;
        }
        return sum * (128 * 128 / SF_BLOCK / 2);
    }
    int16_t const *cs16 = (int16_t const *)sf->buf + 2 * (size_t)pos;
    uint64_t sum        = 0;
    for (unsigned n = 0; n < 2 * SF_BLOCK; ++n) {
        sum += (uint32_t)((int32_t)cs16[n] * cs16[n]);
    }
    return (uint32_t)(sum / (2 * SF_BLOCK));
}

/// Check the power of a block, returns 1 if there is a signal.
static int check_power(signal_filter_t *sf, uint32_t block)
{
    uint64_t power = (uint64_t)block << 8;
    if (sf->blocks == 0) {
        sf->power = power;
        sf->floor = power;
    }
    // limited, to see the end of a strong signal soon
    power      = MIN(power, sf->floor * 3 / 2 + 1);
    sf->blocks = MIN(sf->blocks + 1, SF_NOISE_AVERAGE);
    sf->power += ((int64_t)power - (int64_t)sf->power) / (int)MIN(sf->blocks, SF_AVERAGE);

    unsigned average = sf->blocks;
    if (sf->power * 5 < sf->floor * 4) {
        average = SF_AVERAGE / 4; // the signal was there from the start
    }
    else if (sf->active && sf->blocks > SF_START) {
        average *= 4;
    }
    sf->floor += ((int64_t)sf->power - (int64_t)sf->floor) / (int)average;

    return sf->power * 20 > sf->floor * 21;
}

unsigned signal_filter_push(signal_filter_t *sf, void const *iq_buf, int sample_size, unsigned len, uint32_t samp_rate, unsigned busy, int *ready)
{
    *ready = 0;
    if (len == 0 && !sf->samp_rate) {
        return 0;
    }
    if (len > 0 && (sf->samp_rate != samp_rate || sf->sample_size != sample_size)) {
        setup(sf, sample_size, samp_rate);
    }
    if (sf->is_ready) {
        sf->is_ready = 0;
        sf->active   = 0;
        sf->len      = 0;
    }
    if (len == 0) {
        sf->is_ready = sf->active && sf->len > 0;
        *ready       = sf->is_ready;
        return 0;
    }

    unsigned const after = MAX(SF_HOLD_MS * (samp_rate / 1000) / SF_BLOCK, SF_BEFORE);

    unsigned pos = 0;
    while (pos < len) {
        // blocks end at multiples of the size
        unsigned const block = sf->len / SF_BLOCK;
        unsigned const num   = MIN((block + 1) * SF_BLOCK - sf->len, len - pos);
        memcpy(sf->buf + (size_t)sf->len * sample_size, (uint8_t const *)iq_buf + (size_t)pos * sample_size, (size_t)num * sample_size);
        sf->len += num;
        pos += num;
        if (sf->len % SF_BLOCK) {
            break; // block not complete
        }

        sf->powers[block] = get_power(sf, block * SF_BLOCK);
        if (check_power(sf, sf->powers[block])) {
            sf->hold   = after;
            sf->active = 1;
        }
        else if (sf->hold > 0) {
            sf->hold -= 1;
        }

        if (sf->active && ((sf->hold == 0 && pos + busy <= len) || sf->len >= SF_MAX_SAMPLES)) {
            sf->is_ready = 1;
            *ready       = 1;
            break;
        }
        if (!sf->active && sf->len >= 2 * SF_BEFORE * SF_BLOCK) {
            // keep some samples before the signal
            unsigned const keep = SF_BEFORE * SF_BLOCK;
            memcpy(sf->buf, sf->buf + (size_t)keep * sample_size, (size_t)keep * sample_size);
            memcpy(sf->powers, sf->powers + SF_BEFORE, SF_BEFORE * sizeof(*sf->powers));
            sf->len = keep;
        }
    }
    return pos;
}

unsigned signal_filter_len(signal_filter_t const *sf)
{
    return sf->len;
}

/// Add the correlation of a block with the samples one and two lags before.
static void add_correlation(signal_filter_t const *sf, unsigned pos, unsigned lag, iq64_t corr[2])
{
    for (unsigned n = pos; n < pos + SF_BLOCK; ++n) {
        iq32_t const v = get_sample(sf, n);
        iq32_t const a = get_sample(sf, n - lag);
        iq32_t const b = get_sample(sf, n - 2 * lag);
        corr[0].i += (int64_t)v.i * a.i + (int64_t)v.q * a.q;
        corr[0].q += (int64_t)v.q * a.i - (int64_t)v.i * a.q;
        corr[1].i += (int64_t)v.i * b.i + (int64_t)v.q * b.q;
        corr[1].q += (int64_t)v.q * b.i - (int64_t)v.i * b.q;
    }
}

/// Get the average correlation and the average power of the loud blocks.
static uint64_t get_correlation(signal_filter_t const *sf, uint64_t limit, unsigned num_loud, unsigned lag, iq64_t corr[2])
{
    unsigned const blocks     = sf->len / SF_BLOCK;
    unsigned const skip_loud  = (num_loud + SF_CORR_BLOCKS - 1) / SF_CORR_BLOCKS;
    unsigned const skip_quiet = (blocks - num_loud + SF_CORR_BLOCKS / 4 - 1) / (SF_CORR_BLOCKS / 4);

    iq64_t loud[2]   = {{0}};
    iq64_t quiet[2]  = {{0}};
    unsigned loud_n  = 0;
    unsigned quiet_n = 0;
    uint64_t power   = 0;
    // the first block has no samples before
    for (unsigned n = 1, l = 0, q = 0; n < blocks; ++n) {
        if (sf->powers[n] > limit) {
            if (l++ % skip_loud == 0) {
                add_correlation(sf, n * SF_BLOCK, lag, loud);
                power += sf->powers[n];
                loud_n += 1;
            }
        }
        else if (q++ % skip_quiet == 0) {
            add_correlation(sf, n * SF_BLOCK, lag, quiet);
            quiet_n += 1;
        }
    }
    loud_n = MAX(loud_n, 1);
    for (unsigned k = 0; k < 2; ++k) {
        corr[k].i = loud[k].i / (int)loud_n;
        corr[k].q = loud[k].q / (int)loud_n;
        // the quiet blocks have the correlation of other carriers
        if (quiet_n >= 32) {
            corr[k].i -= quiet[k].i / (int)quiet_n;
            corr[k].q -= quiet[k].q / (int)quiet_n;
        }
    }
    return power / loud_n;
}

/// The part of a vector in the direction of the x axis.
static int64_t get_x(signal_filter_t const *sf, uint32_t mag, uint32_t angle)
{
    unsigned const n = (angle + HALF_TURN / SINE_TABLE_SIZE) >> (32 - SINE_TABLE_BITS);
    return ((int64_t)mag * sf->sine[(n + SINE_TABLE_SIZE / 4) % SINE_TABLE_SIZE]) >> 15;
}

/// Find the center and the deviation from the correlation.
///
/// Two tones at c +- d have a correlation of exp(j c) cos(d) with the samples
/// one lag before and of exp(j 2 c) cos(2 d) with the samples two lags before.
static int find_channel(signal_filter_t const *sf, iq64_t const corr[2], uint32_t *center, uint32_t *deviation)
{
    uint64_t top = 0;
    for (unsigned k = 0; k < 2; ++k) {
        top |= (uint64_t)llabs(corr[k].i) | (uint64_t)llabs(corr[k].q);
    }
    unsigned shift = 0;
    while (top >> shift >= 1 << 25) {
        shift += 1;
    }
    uint32_t angle1, angle2;
    uint32_t const mag1 = polar((int32_t)(corr[0].i >> shift), (int32_t)(corr[0].q >> shift), &angle1);
    uint32_t const mag2 = polar((int32_t)(corr[1].i >> shift), (int32_t)(corr[1].q >> shift), &angle2);

    uint32_t c = angle1;
    if (mag2 / 2 > mag1 || (mag2 > mag1 && get_x(sf, mag2, angle2 - 2 * angle1) < 0)) {
        // the tones are about half of the sample rate apart, the first angle is not usable
        c = (angle2 + HALF_TURN) / 2;
        if (get_x(sf, mag1, angle1 - c) < 0) {
            c += HALF_TURN;
        }
    }
    int64_t const r1 = MAX(get_x(sf, mag1, angle1 - c), 0);
    int64_t const r2 = get_x(sf, mag2, angle2 - 2 * c);
    if (r1 == 0 && r2 >= 0) {
        return 0;
    }
    // cos(d) = (r2 + sqrt(r2^2 + 8 r1^2)) / (4 r1)
    int64_t const root = isqrt64(r2 * r2 + 8 * r1 * r1);
    int64_t const x    = r2 < 0 ? (2 * r1 << 20) / (root - r2) : ((r2 + root) << 20) / (4 * r1);
    int64_t const cosd = MIN(x, 1 << 20);
    uint32_t d;
    polar((int32_t)cosd, (int32_t)isqrt64(((uint64_t)1 << 40) - cosd * cosd), &d);
    *deviation = d < HALF_TURN ? d : 0; // can be just below 0
    *center = c;
    return 1;
}

static unsigned step_to_hz(signal_filter_t const *sf, uint32_t step)
{
    return (unsigned)(((uint64_t)step * sf->samp_rate) >> 32);
}

unsigned signal_filter_analyze(signal_filter_t *sf, int32_t *offset_hz, unsigned *level)
{
    unsigned const blocks = sf->len / SF_BLOCK;
    uint64_t const limit  = sf->floor * 5 / 4 >> 8;
    unsigned num_loud     = 0;
    for (unsigned n = 0; n < blocks; ++n) {
        num_loud += sf->powers[n] > limit;
    }
    // some blocks are loud with noise only
    if (num_loud <= blocks / 32 + 4) {
        return 0;
    }

    iq64_t corr[2];
    uint64_t const power = get_correlation(sf, limit, num_loud, 1, corr);
    if (!find_channel(sf, corr, &sf->center, &sf->deviation)) {
        return 0;
    }
    // a longer lag is more exact, up to an eighth of a turn for the deviation
    unsigned const half = step_to_hz(sf, sf->deviation) + SF_MARGIN / 2;
    unsigned const lag  = MIN(sf->samp_rate / 8 / half, SF_BLOCK / 2);
    uint32_t center, deviation;
    if (lag > 1) {
        get_correlation(sf, limit, num_loud, lag, corr);
        if (find_channel(sf, corr, &center, &deviation)) {
            sf->center += (int32_t)(center - sf->center * lag) / (int)lag;
            sf->deviation = deviation / lag;
        }
    }

    // a magnitude of 16384 is full scale for samples of 16 bit
    uint64_t const noise = sf->floor >> 8;
    sf->level            = MAX(isqrt64(power > noise ? (power - noise) * 2 : 0) / 2, 64);

    *level     = sf->level;
    *offset_hz = (int32_t)(((int64_t)(int32_t)sf->center * sf->samp_rate) >> 32);
    unsigned const hz = step_to_hz(sf, sf->deviation);
    return hz > SF_MIN_TONE || (hz >= SF_MIN_NARROW && hz <= SF_MAX_NARROW) ? 2 : 1;
}

void signal_filter_start(signal_filter_t *sf, unsigned filter)
{
    unsigned const deviation = step_to_hz(sf, sf->deviation);

    int const narrow     = filter > 0 && deviation <= SF_MAX_NARROW;
    sf->two_tones        = filter > 0 && !narrow;
    unsigned const half  = sf->two_tones ? MIN(deviation, SF_MAX_TONE)
             : narrow                    ? deviation * 5 / 4 + SF_MARGIN / 3
                                         : deviation * 5 / 4 + SF_MARGIN;
    // a bit is usually not shorter than 1 / (2 * deviation), use up to a third of that
    int const third      = (int)(sf->samp_rate / 6 / MAX(deviation, SF_MIN_NARROW));
    sf->smooth           = narrow ? MIN(MAX(third, SF_SMOOTH), SF_MAX_SMOOTH) : SF_SMOOTH;
    unsigned const width = sf->samp_rate / 10 * 3 / half;
    sf->width            = MIN(MAX(width, 1), SF_MAX_WIDTH);
    sf->scale            = (int32_t)(((int64_t)1 << (24 + SF_LEVEL_BITS - 1)) / (sf->width * sf->width * sf->level));

    uint32_t const tone = sf->two_tones ? sf->deviation : 0;
    sf->mixers[0]       = (mixer_t){.step = -(sf->center + tone)};
    sf->mixers[1]       = (mixer_t){.step = -(sf->center - tone)};
    sf->pos             = 0;
    sf->slot            = 0;
    sf->last            = (iq32_t){0};
    sf->am              = 0;
    sf->fm              = 0;
}

/// Mix and filter a sample.
static inline iq32_t mix(signal_filter_t const *sf, mixer_t *m, iq32_t v)
{
    unsigned const n = m->angle >> (32 - SINE_TABLE_BITS);
    int32_t const c  = sf->sine[(n + SINE_TABLE_SIZE / 4) % SINE_TABLE_SIZE];
    int32_t const s  = sf->sine[n];
    m->angle += m->step;

    // 16 bit samples and 15 bit sine
    iq32_t x = {(v.i * c - v.q * s) >> 15, (v.i * s + v.q * c) >> 15};
    for (unsigned k = 0; k < 2; ++k) {
        iq32_t *old = &m->line[k][sf->slot];
        m->sum[k].i += x.i - old->i;
        m->sum[k].q += x.q - old->q;
        *old = x;
        x    = m->sum[k];
    }
    // limited, products have to fit in 32 bit
    int64_t const i = ((int64_t)x.i * sf->scale) >> 24;
    int64_t const q = ((int64_t)x.q * sf->scale) >> 24;
    return (iq32_t){(int32_t)MIN(MAX(i, -INT16_MAX), INT16_MAX), (int32_t)MIN(MAX(q, -INT16_MAX), INT16_MAX)};
}

/// 122/128, 51/128 magnitude estimator.
static inline int32_t get_magnitude(iq32_t v)
{
    int32_t const x = abs(v.i);
    int32_t const y = abs(v.q);
    return (122 * MAX(x, y) + 51 * MIN(x, y)) >> 7;
}

/// Angle of a vector, INT16_MAX is half of a turn.
static inline int32_t get_angle(int32_t y, int32_t x)
{
    int32_t const abs_y = abs(y);
    int32_t const abs_x = abs(x);
    int32_t const div   = (int32_t)(((uint32_t)abs_x + (uint32_t)abs_y) >> 13) + 1;
    int32_t const part  = (abs_x - abs_y) / div;
    int32_t const angle = x >= 0 ? 8192 - part : 24575 + part;
    return y < 0 ? -angle : angle;
}

unsigned signal_filter_read(signal_filter_t *sf, int16_t *am, int16_t *fm, unsigned len)
{
    int32_t const tone = (int32_t)MIN(sf->deviation >> 16, INT16_MAX);

    unsigned num = 0;
    // the filter has a delay, continue with zeros at the end
    while (num < len && sf->pos < sf->len + sf->width - 1) {
        iq32_t const v = sf->pos < sf->len ? get_sample(sf, sf->pos) : (iq32_t){0};
        iq32_t const x = mix(sf, &sf->mixers[0], v);
        int32_t mag    = get_magnitude(x);
        int32_t freq;
        if (sf->two_tones) {
            int32_t const mag2 = get_magnitude(mix(sf, &sf->mixers[1], v));
            freq               = tone * (mag - mag2) / MAX(mag + mag2, 1);
            mag                = MAX(mag, mag2);
        }
        else {
            freq     = get_angle(x.q * sf->last.i - x.i * sf->last.q, x.i * sf->last.i + x.q * sf->last.q);
            sf->last = x;
        }
        sf->slot = sf->slot + 1 < sf->width ? sf->slot + 1 : 0;

        // remove the noise outside of the filter
        mag = MIN((int32_t)((uint32_t)mag * sf->level >> SF_LEVEL_BITS), INT16_MAX);
        sf->am += (mag * 256 - sf->am) * 37 / 256;
        sf->fm += (freq * 256 - sf->fm) / sf->smooth;
        if (sf->pos++ < sf->width - 1) {
            continue; // delay
        }
        am[num] = sf->am / 256;
        fm[num] = sf->fm / 256;
        num += 1;
    }
    return num;
}
