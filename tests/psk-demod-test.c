/** @file
    PSK demodulator and DBPSK slicer tests.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "psk_demod.h"
#include "pulse_detect.h"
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
#define PREAMBLE 60
#define SILENCE  4000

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

/// Demodulate a generated message, returns the number of times it was found.
static int run(float shortest_us, float baud, uint32_t samp_rate, float offset_hz, int sample_size)
{
    float const samples_per_bit = samp_rate / baud;
    unsigned const signal_len   = (unsigned)((PREAMBLE + MESSAGE_BITS + 4) * samples_per_bit);
    unsigned const reset_len    = (unsigned)(20 * samples_per_bit) + samp_rate / 10;
    unsigned const blocks       = (SILENCE + signal_len + reset_len) / BLOCK + 1;

    psk_demod_t *psk       = psk_demod_create(shortest_us);
    pulse_detect_t *detect = pulse_detect_create();
    pulse_data_t *pulses   = calloc(1, sizeof(*pulses));
    if (!psk || !detect || !pulses) {
        fprintf(stderr, "alloc failed\n");
        exit(1);
    }
    pulse_detect_set_levels(detect, 1, 0.0f, -24.0f, 9.0f, 0);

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
    static int16_t out[BLOCK];
    static int16_t fm[BLOCK];

    int sign = 1;
    int last = -1;
    found    = 0;
    for (unsigned b = 0; b < blocks; ++b) {
        for (unsigned n = 0; n < BLOCK; ++n) {
            unsigned const pos = b * BLOCK + n;
            float amp          = 0.0f;
            if (pos >= SILENCE && pos < SILENCE + signal_len) {
                int const bit = (int)((pos - SILENCE) / samples_per_bit);
                if (bit != last) {
                    // the same phase is a 1, the preamble and the end are 0
                    int const k     = bit - PREAMBLE;
                    int const value = k >= 0 && k < (int)MESSAGE_BITS && (message[k / 8] >> (7 - k % 8) & 1);
                    sign            = value ? sign : -sign;
                    last            = bit;
                }
                amp = sign * 0.4f;
            }
            double const phase = fmod(2.0 * M_PI * offset_hz * pos / samp_rate + 0.7, 2.0 * M_PI);
            float const i      = amp * (float)cos(phase) + 0.02f * noise();
            float const q      = amp * (float)sin(phase) + 0.02f * noise();
            cu8[2 * n]         = (uint8_t)(127.5f + 127.0f * i);
            cu8[2 * n + 1]     = (uint8_t)(127.5f + 127.0f * q);
            cs16[2 * n]        = (int16_t)(32767.0f * i);
            cs16[2 * n + 1]    = (int16_t)(32767.0f * q);
        }

        void const *iq       = sample_size == 2 ? (void const *)cu8 : (void const *)cs16;
        unsigned const width = psk_demod_bpsk(psk, iq, sample_size, out, BLOCK, samp_rate, 1000.0f);
        pulse_detect_set_min_pulse(detect, width / 2 + 1);

        int event;
        do {
            pulse_detect_span_t span;
            event = pulse_detect_package(detect, out, fm, BLOCK, samp_rate, (uint64_t)b * BLOCK, pulses, &span);
            if (event == PULSE_DETECT_OOK) {
                pulse_slicer_dbpsk(pulses, &device);
            }
        } while (event != PULSE_DETECT_END);
    }

    free(pulses);
    pulse_detect_free(detect);
    psk_demod_free(psk);
    return found;
}

int main(void)
{
    static struct {
        float shortest_us;
        float baud;
        uint32_t samp_rate;
        float offset_hz;
    } const tests[] = {
            {27.78f, 36000.0f, 1000000, 0.0f},
            {27.78f, 36000.0f, 1000000, 20000.0f},
            {27.78f, 36000.0f, 1000000, -20000.0f},
            {27.78f, 36000.0f, 250000, 5000.0f}, // 6.94 samples per bit
            // slower signals with the filter for 200 kBaud
            {5.0f, 200000.0f, 1000000, 5000.0f},
            {5.0f, 100000.0f, 1000000, 5000.0f},
            {5.0f, 36000.0f, 1000000, 5000.0f},
            {5.0f, 9600.0f, 1000000, 5000.0f},
            {5.0f, 4800.0f, 1000000, 5000.0f},
    };

    int failed = 0;
    for (unsigned t = 0; t < sizeof(tests) / sizeof(*tests); ++t) {
        for (int sample_size = 2; sample_size <= 4; sample_size += 2) {
            int const ret = run(tests[t].shortest_us, tests[t].baud, tests[t].samp_rate, tests[t].offset_hz, sample_size);
            if (ret != 1) {
                fprintf(stderr, "FAIL %.0f baud at %u Hz, offset %.0f Hz, %s: %d messages\n",
                        tests[t].baud, tests[t].samp_rate, tests[t].offset_hz, sample_size == 2 ? "CU8" : "CS16", ret);
                failed += 1;
            }
        }
    }
    printf("%d failed\n", failed);
    return failed ? 1 : 0;
}
