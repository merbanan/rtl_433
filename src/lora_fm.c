/** @file
    Fixed-point LoRa demodulation in instantaneous-frequency space.

    This receiver uses the output of the frequency discriminator that also
    feeds the FSK pulse detectors. A LoRa upchirp is a linear ramp there, and
    a symbol is a cyclic shift of that ramp.

    1. Search: a frequency reset, followed by four chirps that rise at the rate
       of a SF/bandwidth combination and that are all the same.
    2. Template: the average of these four chirps. It has the nonlinearity of
       the discriminator, the filter response, and the carrier offset in it, so
       none of these need a correction.
    3. Symbols: the mean level difference to the shifted template gives the
       remaining shift. The noise of a discriminator is the derivative of the
       phase noise and mostly cancels in the mean over all samples.
    4. Clock: one filter tracks the timing from the preamble through the last
       symbol.

    The work is integer only, linear in the number of samples, and done symbol
    by symbol, a frame is not buffered. The PHY header gives the length and the
    payload CRC is mandatory.

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "lora_fm.h"

#include <stdlib.h>
#include <string.h>

#define LORA_FM_MIN_SF 7U
#define LORA_FM_SF_COUNT 6U
#define LORA_FM_BANDWIDTH_COUNT 4U
#define LORA_FM_MIN_OVERSAMPLING 2U
#define LORA_FM_MAX_OVERSAMPLING 16U
#define LORA_FM_MAX_SYMBOLS 640U
#define LORA_FM_HEADER_SYMBOLS 8U
#define LORA_FM_TEMPLATE_CHIRPS 4U
/* Samples until the low-pass filter of the discriminator has settled after a frequency reset. */
#define LORA_FM_SETTLE 14U
#define LORA_FM_REPAIR_TRIALS 64U

/// The PHY parameters of a candidate or a frame in units of the discriminator output.
typedef struct {
    unsigned spreading_factor;
    uint32_t bandwidth;
    unsigned oversampling; ///< samples per chip
    unsigned period;       ///< samples per symbol
    int32_t span;          ///< levels per bandwidth, a power of two
} lora_fm_phy_t;

/// Timing offset of the symbols in chips.
typedef struct {
    int32_t phase_q16;
    int32_t drift_q16; ///< per symbol
    int32_t count;
} lora_fm_clock_t;

enum lora_fm_state {
    LORA_FM_SEARCH = 0,
    LORA_FM_PREAMBLE,
    LORA_FM_SYNC,
    LORA_FM_DATA,
};

struct lora_fm_demod {
    int16_t *samples;
    size_t sample_count;
    size_t capacity;
    uint64_t sample_offset;
    uint32_t sample_rate;
    size_t scan[LORA_FM_SF_COUNT][LORA_FM_BANDWIDTH_COUNT]; ///< search position of each candidate

    /* The frame that is received. */
    enum lora_fm_state state;
    lora_fm_phy_t phy;
    int16_t *chirp; ///< the template
    unsigned chirp_capacity;
    int32_t chirp_rise; ///< level difference over the settled part of the template
    size_t position;    ///< start of the next symbol
    uint64_t frame_start;
    unsigned sync_word;
    lora_fm_clock_t clock;
    lora_fm_clock_t data_clock; ///< at the first data symbol
    unsigned symbol_count;
    unsigned expected_symbols;
    int32_t matched_q8[LORA_FM_MAX_SYMBOLS];
    uint16_t symbols[LORA_FM_MAX_SYMBOLS];
};

static uint32_t const lora_fm_bandwidths[LORA_FM_BANDWIDTH_COUNT] = {500000, 250000, 125000, 62500};

static int32_t abs_level(int32_t value)
{
    return value < 0 ? -value : value;
}

/// Wrap a level or a shift to -span/2..span/2-1.
static int32_t fold(int32_t value, int32_t span)
{
    return (int32_t)((uint32_t)(value + span / 2) & (uint32_t)(span - 1)) - span / 2;
}

static int configure_phy(lora_fm_phy_t *phy, uint32_t sample_rate, unsigned sf, uint32_t bandwidth)
{
    if (sf < LORA_FM_MIN_SF || sf >= LORA_FM_MIN_SF + LORA_FM_SF_COUNT || !bandwidth || sample_rate % bandwidth) {
        return 0;
    }
    unsigned const oversampling = sample_rate / bandwidth;
    if (oversampling < LORA_FM_MIN_OVERSAMPLING || oversampling > LORA_FM_MAX_OVERSAMPLING
            || (oversampling & (oversampling - 1))) {
        return 0;
    }
    phy->spreading_factor = sf;
    phy->bandwidth        = bandwidth;
    phy->oversampling     = oversampling;
    phy->period           = oversampling << sf;
    phy->span             = (int32_t)(65536 / oversampling);
    return 1;
}

/// Half of the distance over which a frequency reset is measured.
static unsigned reset_guard(lora_fm_phy_t const *phy)
{
    return phy->oversampling * 2 > 4 ? phy->oversampling * 2 : 4;
}

/// Samples from a reset probe to the end of the four template chirps.
static size_t preamble_length(lora_fm_phy_t const *phy)
{
    return LORA_FM_TEMPLATE_CHIRPS * (size_t)phy->period + 2 * reset_guard(phy) + LORA_FM_SETTLE;
}

/// Check that there are four chirps with the right slope after a frequency reset and that they are the same.
static int is_preamble(int16_t const *samples, lora_fm_phy_t const *phy)
{
    int const step       = (int)phy->period / 16;
    int32_t const span   = phy->span;
    int32_t line_error   = 0;
    int32_t repeat_error = 0;
    for (unsigned chirp = 0; chirp < LORA_FM_TEMPLATE_CHIRPS; ++chirp) {
        int16_t const *levels = samples + chirp * (size_t)phy->period;
        int32_t sum = 0;
        for (int i = 1; i < 15; ++i) {
            sum += levels[i * step];
        }
        for (int i = 1; i < 15; ++i) {
            line_error += abs_level(levels[i * step] - (sum / 14 + (2 * i - 15) * (span / 32)));
            repeat_error += abs_level(levels[i * step] - samples[i * step]);
        }
        int32_t const count = 14 * ((int32_t)chirp + 1);
        if (line_error > count * span / 8 || repeat_error > count * span / 6) {
            return 0;
        }
    }
    return 1;
}

/// Find the start of the first chirp, the steepest drop in the sum of the four chirps. Returns 0 if a chirp has no reset there.
static size_t align_preamble(int16_t const *samples, size_t probe, lora_fm_phy_t const *phy)
{
    unsigned const guard = reset_guard(phy);
    unsigned const lag   = LORA_FM_SETTLE / 2;
    size_t best          = probe;
    int32_t best_drop    = 0;
    for (size_t i = probe - guard; i <= probe + guard; ++i) {
        int32_t drop = 0;
        for (unsigned chirp = 0; chirp < LORA_FM_TEMPLATE_CHIRPS; ++chirp) {
            int16_t const *levels = samples + i + chirp * (size_t)phy->period;
            drop += levels[lag] - levels[-1];
        }
        if (drop < best_drop) {
            best_drop = drop;
            best      = i;
        }
    }
    for (unsigned chirp = 0; chirp < LORA_FM_TEMPLATE_CHIRPS; ++chirp) {
        int16_t const *levels = samples + best + chirp * (size_t)phy->period;
        if (levels[lag] - levels[-1] > -phy->span / 2) {
            return 0;
        }
    }
    return best;
}

/// Average the four chirps at the current position to the template.
static int learn_chirp(lora_fm_demod_t *demod)
{
    unsigned const period = demod->phy.period;
    if (period > demod->chirp_capacity) {
        int16_t *chirp = realloc(demod->chirp, period * sizeof(*chirp));
        if (!chirp) {
            return -1;
        }
        demod->chirp          = chirp;
        demod->chirp_capacity = period;
    }
    int16_t const *samples = demod->samples + demod->position;
    for (unsigned i = 0; i < period; ++i) {
        int32_t sum = 0;
        for (unsigned chirp = 0; chirp < LORA_FM_TEMPLATE_CHIRPS; ++chirp) {
            sum += samples[i + chirp * (size_t)period];
        }
        demod->chirp[i] = (int16_t)(sum / (int32_t)LORA_FM_TEMPLATE_CHIRPS);
    }
    demod->chirp_rise = demod->chirp[period - demod->phy.oversampling - 1] - demod->chirp[LORA_FM_SETTLE];
    /* A chirp with another bandwidth and the same length can still pass the coarse check. */
    return abs_level(demod->chirp_rise - demod->phy.span) < demod->phy.span / 4;
}

/// Search one candidate, returns 1 if a frame starts, -1 on allocation failure.
static int find_preamble(lora_fm_demod_t *demod, size_t *scan, lora_fm_phy_t const *phy)
{
    unsigned const guard   = reset_guard(phy);
    size_t const length    = preamble_length(phy);
    int16_t const *samples = demod->samples;
    if (*scan < guard + 1) {
        *scan = guard + 1;
    }
    /* A reset is seen by all probes within +-guard. */
    while (*scan + length <= demod->sample_count) {
        size_t const probe = *scan;
        *scan += guard;
        if (samples[probe + guard] - samples[probe - guard] >= -phy->span / 2
                || !is_preamble(samples + probe, phy)) {
            continue;
        }
        demod->phy        = *phy;
        demod->position   = align_preamble(samples, probe, phy);
        int const learned = demod->position ? learn_chirp(demod) : 0;
        if (learned) {
            return learned;
        }
    }
    return 0;
}

typedef struct {
    int32_t sum; ///< of the used differences
    int32_t used;
    int32_t error; ///< sum of the magnitudes of all differences
    int32_t count;
} level_difference_t;

/// Add up the level differences between a part of a symbol and the template.
static void compare_levels(int16_t const *levels, int16_t const *chirp, int count, unsigned step,
        int32_t span, int32_t limit, level_difference_t *difference)
{
    for (int i = 0; i < count; i += step) {
        int32_t const delta     = fold(levels[i] - chirp[i], span);
        int32_t const magnitude = abs_level(delta);
        difference->error += magnitude;
        difference->count += 1;
        /* Noise can turn the phase by a full cycle. Leave these clicks out of the sum. */
        if (magnitude <= limit) {
            difference->sum += delta;
            difference->used += 1;
        }
    }
}

/** Measure the cyclic shift of the symbol at the current position against the template.

    Gives the shift in 1/256 chip, returns 0 if the samples are not a chirp.
*/
static int match_symbol(lora_fm_demod_t const *demod, size_t position, int32_t *value_q8)
{
    int const period      = (int)demod->phy.period;
    int const settle      = LORA_FM_SETTLE;
    int const margin      = (int)demod->phy.oversampling;
    int32_t const span    = demod->phy.span;
    int16_t const *levels = demod->samples + position;
    int16_t const *chirp  = demod->chirp;

    /* The difference to the template without a shift is about the same for all samples. */
    unsigned histogram[16] = {0};
    for (int i = period / 256; i < period; i += period / 64) {
        histogram[((uint32_t)(levels[i] - chirp[i]) & (uint32_t)(span - 1)) / (unsigned)(span / 16)] += 1;
    }
    int best = 0;
    unsigned best_count = 0;
    for (int bin = 0; bin < 16; ++bin) {
        unsigned const count = histogram[(bin + 15) & 15] + histogram[bin] + histogram[(bin + 1) & 15];
        if (count > best_count) {
            best_count = count;
            best       = bin;
        }
    }
    int shift = (2 * best + 1) * period / 32;

    /* Refine with a few samples first, then with all. */
    unsigned step = period > 256 ? (unsigned)period / 256 : 1;
    int32_t rest_q8 = 0;
    int32_t limit   = span;
    level_difference_t difference = {0};
    for (int pass = 0; pass < 8; ++pass) {
        level_difference_t next = {0};
        int const reset = period - shift;
        compare_levels(levels + settle, chirp + settle + shift,
                reset - margin - settle, step, span, limit, &next);
        compare_levels(levels + reset + settle, chirp + settle,
                shift - margin - settle, step, span, limit, &next);
        if (!next.used) {
            return 0;
        }
        difference = next;
        limit = 5 * (next.error / next.count + 1);
        rest_q8 = (int32_t)((int64_t)next.sum * 256 * (period - margin - 1 - settle)
                / ((int64_t)next.used * demod->chirp_rise));
        int const move = (rest_q8 + (rest_q8 < 0 ? -128 : 128)) / 256;
        if (step == 1 && abs_level(move) <= 1) {
            break;
        }
        step  = 1;
        shift = (shift + move) & (period - 1);
        rest_q8 -= move * 256;
    }
    *value_q8 = (shift * 256 + rest_q8) / (int)demod->phy.oversampling;
    return difference.error / difference.count <= span / 6;
}

/// Correct the clock with the timing error of a symbol, a growing memory filter for up to 14 symbols.
static void update_clock(lora_fm_clock_t *clock, int32_t error_q16)
{
    if (clock->count < 14) {
        clock->count += 1;
    }
    int32_t const n    = clock->count;
    int32_t const gain = n * (n + 1);
    clock->phase_q16 += (int32_t)((int64_t)error_q16 * (4 * n - 2) / gain);
    clock->drift_q16 += n > 1 ? (int32_t)((int64_t)error_q16 * 6 / gain) : 0;
}

/** Round a symbol to the grid of the possible values and correct the clock.

    With low data rate the values are 1 more than a multiple of 4 chips.
*/
static uint16_t decide_symbol(lora_fm_clock_t *clock, int32_t value_q8, int low_data_rate, unsigned spreading_factor)
{
    int32_t const grid   = low_data_rate ? 4 << 16 : 1 << 16;
    int32_t const offset = low_data_rate ? 1 << 16 : 0;
    int32_t const value  = fold(value_q8 * 256 - clock->phase_q16, 1 << (16 + spreading_factor));
    int32_t const error  = fold(value - offset, grid);
    update_clock(clock, error);
    clock->phase_q16 += clock->drift_q16;
    return (uint16_t)(((value - error) >> 16) & ((1 << spreading_factor) - 1));
}

/// Low data rate optimization is standard for symbols longer than 16 ms.
static int uses_low_data_rate(lora_fm_phy_t const *phy)
{
    return phy->bandwidth <= ((1000U << phy->spreading_factor) - 1) / 16;
}

/// Decode the data symbols, returns 1 for a packet, 0 if more symbols are needed, and -1 if the frame is bad.
static int decode_data(lora_fm_demod_t *demod, lora_packet_t *packet)
{
    unsigned const sf = demod->phy.spreading_factor;
    unsigned more     = 0;
    uint16_t other[LORA_FM_MAX_SYMBOLS];
    uint16_t const *symbols = demod->symbols;
    for (int mode = 0; mode < 2; ++mode) {
        if (mode) {
            /* Try the nonstandard low data rate setting. */
            lora_fm_clock_t clock = demod->data_clock;
            for (unsigned i = 0; i < demod->symbol_count; ++i) {
                other[i] = decide_symbol(&clock, demod->matched_q8[i],
                        i < LORA_FM_HEADER_SYMBOLS || !uses_low_data_rate(&demod->phy), sf);
            }
            symbols = other;
        }
        unsigned expected = 0;
        lora_symbols_result_t const result = lora_decode_symbols_ex(symbols, demod->symbol_count, sf,
                demod->phy.bandwidth, packet, &expected);
        if (result == LORA_SYMBOLS_VALID) {
            return 1;
        }
        if (result == LORA_SYMBOLS_INCOMPLETE && expected > demod->symbol_count) {
            more = expected;
        }
        if (demod->symbol_count == LORA_FM_HEADER_SYMBOLS) {
            break;
        }
    }
    if (demod->symbol_count > LORA_FM_HEADER_SYMBOLS
            && lora_decode_symbols_repaired(demod->symbols, demod->symbol_count, sf, demod->phy.bandwidth,
                packet, LORA_FM_REPAIR_TRIALS)) {
        return 1;
    }
    demod->expected_symbols = more;
    return more && more <= LORA_FM_MAX_SYMBOLS ? 0 : -1;
}

/// Start of the next symbol with the clock drift, the position itself stays on the nominal clock.
static size_t symbol_start(lora_fm_demod_t const *demod)
{
    int64_t const drift = ((int64_t)demod->clock.phase_q16 * demod->phy.oversampling) >> 16;
    return drift < (int64_t)demod->position ? (size_t)((int64_t)demod->position - drift) : 0;
}

/// Read the next symbol of a frame, returns 1 for a packet and -1 if the frame is lost.
static int read_symbol(lora_fm_demod_t *demod, lora_packet_t *packet)
{
    unsigned const sf      = demod->phy.spreading_factor;
    unsigned const period  = demod->phy.period;
    lora_fm_clock_t *clock = &demod->clock;
    size_t const start     = symbol_start(demod);
    int32_t value_q8       = 0;
    int const matched      = match_symbol(demod, start, &value_q8);
    value_q8 += (int32_t)((int64_t)demod->position - (int64_t)start) * 256 / (int)demod->phy.oversampling;

    if (demod->state == LORA_FM_DATA) {
        /* A bad symbol is left to the error correction. */
        unsigned const i = demod->symbol_count++;
        demod->matched_q8[i] = value_q8;
        demod->symbols[i] = decide_symbol(clock, value_q8,
                i < LORA_FM_HEADER_SYMBOLS || uses_low_data_rate(&demod->phy), sf);
        demod->position += period;
        return demod->symbol_count < demod->expected_symbols ? 0 : decode_data(demod, packet);
    }

    if (!matched) {
        return -1;
    }
    int32_t const value = fold(value_q8 * 256 - clock->phase_q16, 1 << (16 + sf));
    if (demod->state == LORA_FM_PREAMBLE && abs_level(value) <= 4 << 16) {
        update_clock(clock, value);
    } else {
        /* Both sync word symbols are a multiple of 8 chips. */
        int32_t const error = fold(value, 8 << 16);
        if (abs_level(error) > 2 << 16) {
            return -1;
        }
        unsigned const nibble = (unsigned)((value - error) >> 19) & 0x0f;
        demod->sync_word      = demod->sync_word << 4 | nibble;
        update_clock(clock, error);
        if (demod->state == LORA_FM_PREAMBLE) {
            demod->state       = LORA_FM_SYNC;
            uint64_t const at  = demod->sample_offset + demod->position;
            demod->frame_start = at > 8 * (uint64_t)period ? at - 8 * (uint64_t)period : 0;
        } else {
            /* The start of frame delimiter has 2.25 downchirps. */
            demod->state = LORA_FM_DATA;
            demod->position += 2 * period + period / 4;
            clock->phase_q16 += clock->drift_q16 * 9 / 4;
            demod->symbol_count     = 0;
            demod->expected_symbols = LORA_FM_HEADER_SYMBOLS;
        }
    }
    demod->position += period;
    clock->phase_q16 += clock->drift_q16;
    if (demod->state == LORA_FM_DATA) {
        demod->data_clock = *clock;
    }
    return 0;
}

/// Restart the search of all candidates at a buffer position.
static void restart_search(lora_fm_demod_t *demod, size_t position)
{
    demod->state = LORA_FM_SEARCH;
    for (unsigned i = 0; i < LORA_FM_SF_COUNT; ++i) {
        for (unsigned k = 0; k < LORA_FM_BANDWIDTH_COUNT; ++k) {
            demod->scan[i][k] = position;
        }
    }
}

/** Search all candidates that match the wanted parameters.

    Returns 1 if a frame starts, -1 on allocation failure. Gives the first
    sample that the search still needs.
*/
static int search_frame(lora_fm_demod_t *demod, unsigned spreading_factor, uint32_t bandwidth, size_t *needed)
{
    *needed = demod->sample_count;
    for (unsigned i = 0; i < LORA_FM_SF_COUNT; ++i) {
        unsigned const sf = LORA_FM_MIN_SF + i;
        for (unsigned k = 0; k < LORA_FM_BANDWIDTH_COUNT; ++k) {
            lora_fm_phy_t phy;
            if ((spreading_factor && spreading_factor != sf)
                    || (bandwidth && bandwidth != lora_fm_bandwidths[k])
                    || !configure_phy(&phy, demod->sample_rate, sf, lora_fm_bandwidths[k])) {
                continue;
            }
            int const found = find_preamble(demod, &demod->scan[i][k], &phy);
            if (found) {
                return found;
            }
            size_t const first = demod->scan[i][k] - reset_guard(&phy) - 1;
            if (first < *needed) {
                *needed = first;
            }
        }
    }
    return 0;
}

/// Drop the samples before a buffer position.
static void drop_samples(lora_fm_demod_t *demod, size_t count)
{
    if (!count) {
        return;
    }
    demod->sample_count -= count;
    memmove(demod->samples, demod->samples + count, demod->sample_count * sizeof(*demod->samples));
    demod->sample_offset += count;
    if (demod->state != LORA_FM_SEARCH) {
        demod->position -= count;
    }
    for (unsigned i = 0; i < LORA_FM_SF_COUNT; ++i) {
        for (unsigned k = 0; k < LORA_FM_BANDWIDTH_COUNT; ++k) {
            demod->scan[i][k] = demod->scan[i][k] > count ? demod->scan[i][k] - count : 0;
        }
    }
}

static int append_samples(lora_fm_demod_t *demod, int16_t const *samples, size_t count,
        uint64_t sample_offset, uint32_t sample_rate)
{
    if (sample_offset != demod->sample_offset + demod->sample_count || demod->sample_rate != sample_rate) {
        lora_fm_demod_reset(demod);
        demod->sample_offset = sample_offset;
        demod->sample_rate   = sample_rate;
    }
    if (count > demod->capacity - demod->sample_count) {
        size_t capacity = demod->capacity ? demod->capacity : 16384;
        while (count > capacity - demod->sample_count) {
            if (capacity > SIZE_MAX / 2 / sizeof(*demod->samples)) {
                return 0;
            }
            capacity *= 2;
        }
        int16_t *resized = realloc(demod->samples, capacity * sizeof(*resized));
        if (!resized) {
            return 0;
        }
        demod->samples  = resized;
        demod->capacity = capacity;
    }
    memcpy(demod->samples + demod->sample_count, samples, count * sizeof(*samples));
    demod->sample_count += count;
    return 1;
}

lora_fm_demod_t *lora_fm_demod_create(void)
{
    lora_fm_demod_t *demod = calloc(1, sizeof(*demod));
    if (!demod) {
        return NULL;
    }
    return demod;
}

void lora_fm_demod_free(lora_fm_demod_t *demod)
{
    if (demod) {
        free(demod->chirp);
        free(demod->samples);
        free(demod);
    }
}

void lora_fm_demod_reset(lora_fm_demod_t *demod)
{
    if (demod) {
        demod->sample_count  = 0;
        demod->sample_offset = 0;
        demod->sample_rate   = 0;
        restart_search(demod, 0);
    }
}

int lora_fm_demod_process(lora_fm_demod_t *demod, int16_t const *fm,
        size_t sample_count, uint64_t sample_offset, uint32_t sample_rate,
        unsigned spreading_factor, uint32_t bandwidth, unsigned sync_word,
        lora_packet_t *packets, unsigned max_packets)
{
    if (!demod || !fm || (!packets && max_packets)
            || !append_samples(demod, fm, sample_count, sample_offset, sample_rate)) {
        return -2;
    }

    unsigned packet_count = 0;
    size_t needed         = 0;
    while (packet_count < max_packets) {
        if (demod->state == LORA_FM_SEARCH) {
            int const found = search_frame(demod, spreading_factor, bandwidth, &needed);
            if (found < 0) {
                return -2;
            }
            if (!found) {
                break;
            }
            demod->state     = LORA_FM_PREAMBLE;
            demod->sync_word = 0;
            memset(&demod->clock, 0, sizeof(demod->clock));
        }

        /* The last chip of a symbol is not used. */
        size_t const start = symbol_start(demod);
        needed             = start < demod->position ? start : demod->position;
        if (start + demod->phy.period - demod->phy.oversampling > demod->sample_count) {
            break;
        }
        lora_packet_t *packet = &packets[packet_count];
        int result = read_symbol(demod, packet);
        if (demod->state == LORA_FM_DATA && sync_word && demod->sync_word != sync_word) {
            result = -1;
        }
        if (result > 0) {
            packet->bandwidth    = demod->phy.bandwidth;
            packet->sync_word    = demod->sync_word;
            packet->start_offset = demod->frame_start;
            packet->end_offset   = demod->sample_offset + demod->position;
            packet_count += 1;
        }
        if (result) {
            /* Go on after the symbol that ended the frame. */
            size_t const next = demod->position + (result < 0 ? 2 * reset_guard(&demod->phy) : 0);
            restart_search(demod, next < demod->sample_count ? next : demod->sample_count);
        }
    }
    drop_samples(demod, needed < demod->sample_count ? needed : demod->sample_count);
    return (int)packet_count;
}
