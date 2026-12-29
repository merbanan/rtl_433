/** @file
    Signal filter tests.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "signal_filter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BLOCK    5000
#define NUM_BITS 100

static int failed;

#define CHECK(cond, ...) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL line %d: ", __LINE__); \
            fprintf(stderr, __VA_ARGS__); \
            fprintf(stderr, "\n"); \
            failed += 1; \
        } \
    } while (0)

/// Repeatable noise, about normal distributed with a deviation of 1.
static float noise(void)
{
    static uint32_t state = 1;
    float sum = 0.0f;
    for (int i = 0; i < 12; ++i) {
        state = state * 1664525U + 1013904223U;
        sum += (state >> 8) / 16777216.0f;
    }
    return sum - 6.0f;
}

static int get_bit(int n)
{
    return (0x5b1d3a96 >> (n % 31)) & 1;
}

/// Filter a generated signal and compare the bits, the amplitudes are relative to full scale.
static void run(uint32_t samp_rate, int sample_size, float bit_us, float offset_hz, float deviation_hz, float amplitude, float noise_level)
{
    int const failed_before = failed;
    unsigned const bit_len = (unsigned)(bit_us * samp_rate / 1000000);
    unsigned const before  = samp_rate / 10;
    unsigned const sig_len = bit_len * NUM_BITS;
    unsigned const len     = before + sig_len + samp_rate / 10;

    uint8_t *cu8  = malloc((size_t)len * 2);
    int16_t *cs16 = malloc((size_t)len * 2 * sizeof(*cs16));
    int16_t *am   = malloc((size_t)len * sizeof(*am));
    int16_t *fm   = malloc((size_t)len * sizeof(*fm));

    signal_filter_t *sf = signal_filter_create();
    if (!cu8 || !cs16 || !am || !fm || !sf) {
        fprintf(stderr, "alloc failed\n");
        exit(1);
    }

    double phase = 0.0;
    for (unsigned n = 0; n < len; ++n) {
        float level = 0.0f;
        if (n >= before && n < before + sig_len) {
            int const bit = get_bit((n - before) / bit_len);
            level         = deviation_hz > 0.0f || bit ? amplitude : 0.0f;
            phase += 2 * M_PI * (offset_hz + (bit ? deviation_hz : -deviation_hz)) / samp_rate;
        }
        float const i = level * (float)cos(phase) + noise_level * noise();
        float const q = level * (float)sin(phase) + noise_level * noise();
        cu8[2 * n]      = (uint8_t)fminf(fmaxf(i * 127.5f + 128.0f, 0.0f), 255.0f);
        cu8[2 * n + 1]  = (uint8_t)fminf(fmaxf(q * 127.5f + 128.0f, 0.0f), 255.0f);
        cs16[2 * n]     = (int16_t)fminf(fmaxf(i * 32767.0f, -32768.0f), 32767.0f);
        cs16[2 * n + 1] = (int16_t)fminf(fmaxf(q * 32767.0f, -32768.0f), 32767.0f);
    }
    uint8_t const *iq_buf = sample_size == 2 ? cu8 : (uint8_t const *)cs16;

    int found    = 0;
    int is_ended = 0;
    unsigned pos = 0;
    while (!is_ended) {
        unsigned const num = len - pos < BLOCK ? len - pos : BLOCK;
        is_ended           = num == 0;
        int ready;
        pos += signal_filter_push(sf, &iq_buf[(size_t)pos * sample_size], sample_size, num, samp_rate, 0, &ready);
        if (!ready) {
            continue;
        }
        int32_t offset;
        unsigned level;
        unsigned const num_filters = signal_filter_analyze(sf, &offset, &level);
        if (!num_filters || pos <= before) {
            continue; // noise
        }
        found += 1;
        CHECK(fabsf(offset - offset_hz) < 8000.0f, "offset %d Hz instead of %.0f", offset, offset_hz);
        CHECK(fabsf(level / 16384.0f - amplitude) < amplitude * 0.5f, "level %u for an amplitude of %.3f", level, amplitude);
        CHECK(num_filters == 2 || deviation_hz == 0.0f || (deviation_hz > 4000.0f && deviation_hz < 15000.0f), "%u filters", num_filters);

        unsigned const start = pos - signal_filter_len(sf); // position of the stored samples
        for (unsigned filter = 0; filter < num_filters; ++filter) {
            signal_filter_start(sf, filter);
            unsigned total = 0;
            unsigned got;
            while ((got = signal_filter_read(sf, am + total, fm + total, 1000))) {
                total += got;
            }
            CHECK(total == signal_filter_len(sf), "%u of %u samples", total, signal_filter_len(sf));

            // the center of a narrow FSK signal is not exact with much noise
            int64_t sum = 0;
            for (unsigned n = 0; n < sig_len; ++n) {
                sum += fm[before - start + n];
            }
            int const average = (int)(sum / (int)sig_len);

            int errors = 0;
            for (int n = 0; n < NUM_BITS; ++n) {
                unsigned const at = before + n * bit_len + bit_len * 3 / 4 - start;
                int const bit     = deviation_hz > 0.0f ? fm[at] > average : am[at] > (int)level / 2;
                errors += bit != get_bit(n);
            }
            CHECK(errors == 0, "%d bit errors with filter %u", errors, filter);
        }
    }
    CHECK(found == 1, "%d signals instead of 1", found);
    if (failed > failed_before) {
        fprintf(stderr, "  with %u samples per second, sample size %d, offset %.0f Hz, deviation %.0f Hz, amplitude %.3f\n",
                samp_rate, sample_size, offset_hz, deviation_hz, amplitude);
    }
    signal_filter_free(sf);
    free(cu8);
    free(cs16);
    free(am);
    free(fm);
}

/// All lengths and rates have to be safe.
static void run_edge_cases(void)
{
    static int16_t iq[2 * BLOCK]; // CU8 or CS16 with the largest values
    for (unsigned n = 0; n < 2 * BLOCK; ++n) {
        iq[n] = n / 512 % 2 ? INT16_MIN : INT16_MAX;
    }
    static uint32_t const rates[] = {48000, 250000, 3200000, 20000000};
    int16_t am[100], fm[100];
    for (unsigned r = 0; r < sizeof(rates) / sizeof(*rates); ++r) {
        for (unsigned len = 0; len < BLOCK; len += len < 70 ? 1 : 1111) {
            signal_filter_t *sf = signal_filter_create();
            for (int k = 0; k < 4; ++k) {
                int ready;
                signal_filter_push(sf, iq, k % 2 ? 2 : 4, k < 3 ? len : 0, rates[r], 0, &ready);
                int32_t offset;
                unsigned level;
                unsigned const num = ready ? signal_filter_analyze(sf, &offset, &level) : 0;
                for (unsigned filter = 0; filter < num; ++filter) {
                    signal_filter_start(sf, filter);
                    while (signal_filter_read(sf, am, fm, 100)) {
                    }
                }
            }
            signal_filter_free(sf);
        }
    }
}

int main(void)
{
    for (int sample_size = 2; sample_size <= 4; sample_size += 2) {
        // OOK, strong and below the noise of the whole bandwidth
        run(250000, sample_size, 500, 0, 0, 0.5f, 0.01f);
        run(250000, sample_size, 500, 60000, 0, 0.1f, 0.05f);
        run(1000000, sample_size, 500, -300000, 0, 0.1f, 0.07f);
        // FSK, also with tones that are half of the sample rate apart
        run(250000, sample_size, 250, -20000, 35000, 0.5f, 0.01f);
        run(250000, sample_size, 250, 30000, 55000, 0.2f, 0.04f);
        run(1000000, sample_size, 250, 200000, 50000, 0.1f, 0.05f);
        run(2400000, sample_size, 250, -700000, 5000, 0.2f, 0.05f);
        // FSK with a small deviation, the first filter has a lot of noise
        run(250000, sample_size, 416, 20000, 2400, 0.2f, 0.03f);
        run(1000000, sample_size, 416, -200000, 2400, 0.2f, 0.03f);
    }
    run_edge_cases();

    fprintf(stderr, "signal-filter-test: %d failed\n", failed);
    return failed != 0;
}
