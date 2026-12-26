/** @file
    PSK demodulator and DBPSK slicer tests.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "psk_demod.h"
#include "pulse_slicer.h"
#include "bitbuffer.h"
#include "r_device.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BLOCK    4096
#define PREAMBLE 100

static uint8_t const message[] = {0xfc, 0x78, 0x06, 0x04, 0x00, 0x40, 0x03, 0x86, 0x4d, 0x2f, 0xa5, 0x5a};
#define MESSAGE_BITS (sizeof(message) * 8)

static int found; ///< messages found by the decoder

static int decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    (void)decoder;
    unsigned const pos = bitbuffer_search(bitbuffer, 0, 0, message, MESSAGE_BITS);
    if (pos + MESSAGE_BITS > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_EARLY;
    }
    found += 1;
    return 1;
}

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

/// Demodulate generated messages with noise, returns the number of times it was found.
static int run(int const *baud_rates, int baud, uint32_t samp_rate, float offset_hz, float amplitude, int sample_size)
{
    float const samples_per_bit = (float)samp_rate / baud;
    unsigned const signal_len   = (unsigned)((PREAMBLE + MESSAGE_BITS + 4) * samples_per_bit);
    unsigned const silence      = samp_rate / 5;
    unsigned const blocks       = (silence + signal_len + samp_rate / 5) / BLOCK + 1;

    psk_demod_t *psk     = psk_demod_create();
    pulse_data_t *pulses = calloc(1, sizeof(*pulses));
    if (!psk || !pulses) {
        fprintf(stderr, "alloc failed\n");
        exit(1);
    }
    for (int n = 0; baud_rates[n]; ++n) {
        psk_demod_add_rate(psk, 1000000000 / baud_rates[n]);
    }

    r_device device = {
            .name        = "test",
            .modulation  = PSK_PULSE_DBPSK,
            .short_width = 1e6f / baud,
            .long_width  = 1e6f / baud,
            .reset_limit = 30e6f / baud,
            .decode_fn   = decode,
    };

    static uint8_t cu8[2 * BLOCK];
    static int16_t cs16[2 * BLOCK];

    int sign = 1;
    int last = -1;
    found    = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        for (unsigned n = 0; n < BLOCK; ++n) {
            unsigned const pos = b * BLOCK + n;
            float amp          = 0.0f;
            if (pos >= silence && pos < silence + signal_len) {
                int const bit = (int)((pos - silence) / samples_per_bit);
                if (bit != last) {
                    // the same phase is a 1, the preamble and the end are 0
                    int const k     = bit - PREAMBLE;
                    int const value = k >= 0 && k < (int)MESSAGE_BITS && (message[k / 8] >> (7 - k % 8) & 1);
                    sign            = value ? sign : -sign;
                    last            = bit;
                }
                amp = sign * amplitude;
            }
            double const phase = fmod(2.0 * M_PI * offset_hz * pos / samp_rate + 0.7, 2.0 * M_PI);
            float const i      = amp * (float)cos(phase) + 0.02f * noise();
            float const q      = amp * (float)sin(phase) + 0.02f * noise();
            cu8[2 * n]         = (uint8_t)(127.5f + 127.0f * i + 0.5f);
            cu8[2 * n + 1]     = (uint8_t)(127.5f + 127.0f * q + 0.5f);
            cs16[2 * n]        = (int16_t)(32767.0f * i);
            cs16[2 * n + 1]    = (int16_t)(32767.0f * q);
        }

        void const *iq       = sample_size == 2 ? (void const *)cu8 : (void const *)cs16;
        unsigned pos   = 0;
        int ready;
        do {
            pos += psk_demod_push(psk, (uint8_t const *)iq + pos * sample_size, sample_size, BLOCK - pos, samp_rate, 0, &ready);
            while (ready && psk_demod_next(psk, pulses)) {
                int const was_found = found;
                pulse_slicer_dbpsk(pulses, &device);
                float const offset = (float)pulses->fsk_f1_est / INT16_MAX * samp_rate / 2;
                if (found > was_found && fabsf(offset - offset_hz) > 0.05f * baud) {
                    fprintf(stderr, "Wrong offset %.0f Hz\n", offset);
                    found = -1;
                }
            }
        } while (pos < BLOCK);
    }

    free(pulses);
    psk_demod_free(psk);
    return found;
}

/// Demodulate inputs with only some samples, this should not crash.
static void run_short(int const *baud_rates, uint32_t samp_rate)
{
    static uint8_t const iq[4 * 3000];
    psk_demod_t *psk     = psk_demod_create();
    pulse_data_t *pulses = calloc(1, sizeof(*pulses));
    if (!psk || !pulses) {
        fprintf(stderr, "alloc failed\n");
        exit(1);
    }
    for (int n = 0; baud_rates[n]; ++n) {
        psk_demod_add_rate(psk, 1000000000 / baud_rates[n]);
    }
    for (unsigned len = 1; len <= 3000; len += 1 + len / 50) {
        for (int sample_size = 2; sample_size <= 4; sample_size += 2) {
            int ready;
            psk_demod_reset(psk);
            psk_demod_push(psk, iq, sample_size, len, samp_rate, 0, &ready);
            psk_demod_push(psk, iq, sample_size, 0, samp_rate, 0, &ready);
            while (ready && psk_demod_next(psk, pulses)) {
            }
        }
    }
    free(pulses);
    psk_demod_free(psk);
}

int main(void)
{
    static struct {
        int baud;
        uint32_t samp_rate;
        float offset_hz;
        float amplitude;
    } const tests[] = {
            {36000, 1000000, 0.0f, 0.4f},
            {36000, 1000000, 20000.0f, 0.4f},
            {36000, 1000000, -20000.0f, 0.4f},
            {36000, 250000, 5000.0f, 0.4f}, // 6.94 samples per bit
            {200000, 1000000, 5000.0f, 0.4f},
            {100000, 1000000, 5000.0f, 0.4f},
            {9600, 1000000, 5000.0f, 0.4f},
            {4800, 1000000, 5000.0f, 0.4f},
            {4800, 250000, 5000.0f, 0.4f},
            {300, 250000, 1000.0f, 0.4f},
            {36000, 2400000, 5000.0f, 0.7f},
            // below the noise with a deviation of 0.028, 12 dB for each bit
            {36000, 1000000, 5000.0f, 0.021f},
            {4800, 1000000, 5000.0f, 0.0078f},
    };
    // the rate only, and all rates together
    static int const all[] = {200000, 100000, 36000, 9600, 4800, 300, 0};

    run_short(all, 250000);
    run_short(all, 1000000);
    run_short(all, 2400000);

    int failed = 0;
    for (unsigned t = 0; t < sizeof(tests) / sizeof(*tests); ++t) {
        for (int n = 0; n < 4; ++n) {
            int const sample_size = n & 1 ? 4 : 2;
            int const single[]    = {tests[t].baud, 0};
            int const ret         = run(n & 2 ? all : single, tests[t].baud, tests[t].samp_rate, tests[t].offset_hz, tests[t].amplitude, sample_size);
            if (ret != 1) {
                fprintf(stderr, "FAIL %d baud at %u Hz, offset %.0f Hz, amplitude %.3f, %s, %s: %d messages\n",
                        tests[t].baud, tests[t].samp_rate, tests[t].offset_hz, tests[t].amplitude,
                        sample_size == 2 ? "CU8" : "CS16", n & 2 ? "all rates" : "one rate", ret);
                failed += 1;
            }
        }
    }
    printf("%d failed\n", failed);
    return failed ? 1 : 0;
}
