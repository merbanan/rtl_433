/** @file
    Various functions for baseband sample processing.

    Copyright (C) 2012 by Benjamin Larsson <benjamin@southpole.se>
    Copyright (C) 2015 Tommy Vestermark

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "baseband.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "logger.h"
#include "r_util.h"

static uint16_t scaled_squares[256];

/// precalculate lookup table for envelope detection.
static void calc_squares(void)
{
    if (scaled_squares[0])
        return; // already initialized
    int i;
    for (i = 0; i < 256; i++)
        scaled_squares[i] = (127 - i) * (127 - i);
}

/// Phase of each CU8 sample, the index is the I and the Q byte. A full turn is 65536.
static int16_t phase_cu8[256 * 256];

/// Phase of a CS16 sample in the first quadrant, the index is the ratio (|I| - |Q|) / (|I| + |Q|).
static int16_t phase_ratio[2 * 1024 + 1];

/// precalculate the phase tables for FM demodulation.
static void calc_phases(void)
{
    if (phase_cu8[0]) {
        return; // already initialized
    }
    for (int i = 0; i < 256 * 256; i++) {
        phase_cu8[i] = (int16_t)lrint(atan2((i & 0xff) - 128, (i >> 8) - 128) * (32768 / M_PI));
    }
    for (int i = 0; i <= 2 * 1024; i++) {
        phase_ratio[i] = (int16_t)lrint(atan2(2 * 1024 - i, i) * (32768 / M_PI));
    }
}

// This will give a noisy envelope of OOK/ASK signals.
// Subtract the bias (-128) and get an envelope estimation.
float envelope_detect(uint8_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) {
        y_buf[i] = scaled_squares[iq_buf[2 * i ]] + scaled_squares[iq_buf[2 * i + 1]];
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? AMP_TO_DB((float)sum / len) : AMP_TO_DB(1);
}

/// This will give a noisy envelope of OOK/ASK signals.
/// Subtracts the bias (-128) and calculates the norm (scaled by 16384).
/// Using a LUT is slower for O1 and above.
float envelope_detect_nolut(uint8_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        int16_t x = 127 - iq_buf[2 * i];
        int16_t y = 127 - iq_buf[2 * i + 1];
        y_buf[i]  = x * x + y * y; // max 32768, fs 16384
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? AMP_TO_DB((float)sum / len) : AMP_TO_DB(1);
}

/// 122/128, 51/128 Magnitude Estimator for CU8 (SIMD has min/max).
/// Note that magnitude emphasizes quiet signals / deemphasizes loud signals.
float magnitude_est_cu8(uint8_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) {
        uint16_t x = abs(iq_buf[2 * i] - 128);
        uint16_t y = abs(iq_buf[2 * i + 1] - 128);
        uint16_t mi = x < y ? x : y;
        uint16_t mx = x > y ? x : y;
        uint16_t mag_est = 122 * mx + 51 * mi;
        y_buf[i] = mag_est; // max 22144, fs 16384
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? MAG_TO_DB((float)sum / len) : MAG_TO_DB(1);
}

/// True Magnitude for CU8 (sqrt can SIMD but float is slow).
float magnitude_true_cu8(uint8_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) {
        int16_t x = iq_buf[2 * i] - 128;
        int16_t y = iq_buf[2 * i + 1] - 128;
        y_buf[i]  = (uint16_t)(sqrtf((float)(x * x + y * y)) * 128.0f); // max 181, scaled 23170, fs 16384
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? MAG_TO_DB((float)sum / len) : MAG_TO_DB(1);
}

/// 122/128, 51/128 Magnitude Estimator for CS16 (SIMD has min/max).
float magnitude_est_cs16(int16_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t x = abs(iq_buf[2 * i]);
        uint32_t y = abs(iq_buf[2 * i + 1]);
        uint32_t mi = x < y ? x : y;
        uint32_t mx = x > y ? x : y;
        uint32_t mag_est = 122 * mx + 51 * mi;
        y_buf[i] = mag_est >> 8; // max 5668864, scaled 22144, fs 16384
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? MAG_TO_DB((float)sum / len) : MAG_TO_DB(1);
}

/// True Magnitude for CS16 (sqrt can SIMD but float is slow).
float magnitude_true_cs16(int16_t const *iq_buf, uint16_t *y_buf, uint32_t len)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++) {
        int32_t x = iq_buf[2 * i];
        int32_t y = iq_buf[2 * i + 1];
        y_buf[i]  = (int)sqrtf((float)(x * x + y * y)) >> 1; // max 46341, scaled 23170, fs 16384
        sum += y_buf[i];
    }
    return len > 0 && sum >= len ? MAG_TO_DB((float)sum / len) : MAG_TO_DB(1);
}

void baseband_low_pass_filter_reset(filter_state_t *lowpass_filter)
{
    *lowpass_filter = (filter_state_t){0};
}

// Fixed-point arithmetic on Q0.15
#define F_SCALE 15
#define S_CONST (1 << F_SCALE)
#define FIX(x) ((int)(x * S_CONST))

/** Something that might look like a IIR lowpass filter.

    [b,a] = butter(1, Wc) # low pass filter with cutoff pi*Wc radians
    - Q1.15*Q15.0 = Q16.15
    - Q16.15>>1 = Q15.14
    - Q15.14 + Q15.14 + Q15.14 could possibly overflow to 17.14
    - but the b coeffs are small so it won't happen
    - Q15.14>>14 = Q15.0
*/
void baseband_low_pass_filter(filter_state_t *state, uint16_t const *x_buf, int16_t *y_buf, uint32_t len)
{
    ///  [b,a] = butter(1, 0.01) -> 3x tau (95%) ~100 samples
    //static int const a[FILTER_ORDER + 1] = {FIX(1.00000) >> 1, FIX(0.96907) >> 1};
    //static int const b[FILTER_ORDER + 1] = {FIX(0.015466) >> 1, FIX(0.015466) >> 1};
    ///  [b,a] = butter(1, 0.05) -> 3x tau (95%) ~20 samples
    static int const a[FILTER_ORDER + 1] = {FIX(1.00000) >> 1, FIX(0.85408) >> 1};
    static int const b[FILTER_ORDER + 1] = {FIX(0.07296) >> 1, FIX(0.07296) >> 1};
    // note that coeffs are prescaled by div 2

    // Prevent out of bounds access
    if (len < FILTER_ORDER) {
        return;
    }

    // Calculate first sample
    y_buf[0] = (a[1] * state->y[0] + b[0] * (x_buf[0] + state->x[0])) >> (F_SCALE - 1); // note: prescaled, b[0]==b[1]
    for (uint32_t i = 1; i < len; i++) {
        y_buf[i] = (a[1] * y_buf[i - 1] + b[0] * (x_buf[i] + x_buf[i - 1])) >> (F_SCALE - 1); // note: prescaled, b[0]==b[1]
    }

    // Save last samples
    memcpy(state->x, &x_buf[len - FILTER_ORDER], FILTER_ORDER * sizeof (int16_t));
    memcpy(state->y, &y_buf[len - FILTER_ORDER], FILTER_ORDER * sizeof (int16_t));
}


void baseband_demod_FM_reset(demodfm_state_t *demod_fm)
{
    *demod_fm = (demodfm_state_t){0};
}

/// Fast Instantaneous frequency and Low Pass filter, CU8 samples
void baseband_demod_FM(demodfm_state_t *state, uint8_t const *x_buf, int16_t *y_buf, uint32_t num_samples, uint32_t samp_rate, float low_pass)
{
    // Select filter coeffs, [b,a] = butter(1, cutoff)
    // e.g [b,a] = butter(1, 0.1) -> 3x tau (95%) ~10 samples, 250k -> 40us, 1024k -> 10us
    // a = 1.00000, 0.72654; b = 0.13673, 0.13673;
    // e.g. [b,a] = butter(1, 0.2) -> 3x tau (95%) ~5 samples, 250k -> 20us, 1024k -> 5us
    // a = 1.00000, 0.50953; b = 0.24524, 0.24524;
    if (state->rate != samp_rate) {
        if (low_pass > 1e4f) {
            low_pass = low_pass / samp_rate;
        } else if (low_pass >= 1.0f) {
            low_pass = 1e6f / low_pass / samp_rate;
        }
        print_logf(LOG_NOTICE, "Baseband", "FM low pass filter for %u Hz at cutoff %.0f Hz, %.1f us",
                samp_rate, samp_rate * (double)low_pass, 1e6 / (samp_rate * (double)low_pass));
        double ita  = 1.0 / tan(M_PI_2 * low_pass);
        double gain = 1.0 / (1.0 + ita) / 2; // prescaled by div 2
        state->alp_16[0] = FIX(1.0);
        state->alp_16[1] = FIX((ita - 1.0) * gain); // scaled by -1
        state->blp_16[0] = FIX(gain);
        state->blp_16[1] = FIX(gain);
        state->rate      = samp_rate;
        calc_phases();
    }
    int32_t const *alp = state->alp_16;
    int32_t const *blp = state->blp_16;

    // Pre-feed old sample
    int16_t x0p = state->xp; // Phase
    int16_t x0f = state->xf; // Instantaneous frequency
    int16_t y0f = state->yf; // Instantaneous frequency, low pass filtered

    for (unsigned n = 0; n < num_samples; n++) {
        // delay old sample
        int16_t const x1p = x0p;
        int16_t const x1f = x0f;
        int16_t const y1f = y0f;
        // the frequency is the phase difference, the subtraction wraps to -half..half turn
        x0p = phase_cu8[x_buf[0] << 8 | x_buf[1]];
        x0f = (int16_t)(x0p - x1p);
        x_buf += 2;
        // Low pass filter
        // y0f      = ((alp[1] * y1f >> 1) + (blp[0] * x0f >> 1) + (blp[1] * x1f >> 1)) >> (F_SCALE - 1);
        y0f      = (alp[1] * y1f + blp[0] * (x0f + x1f)) >> (F_SCALE - 1); // note: prescaled, blp[0]==blp[1]
        *y_buf++ = y0f;
    }

    // Store newest sample for next run
    state->xp = x0p;
    state->xf = x0f;
    state->yf = y0f;
}


// Fixed-point arithmetic on Q0.31 (actually Q0.30 to counter 64 signed trouble)
#define F_SCALE32 30
#define S_CONST32 (1 << F_SCALE32)
#define FIX32(x) ((int)(x * S_CONST32))

/// Phase of a CS16 sample, a full turn is 65536. Without branches, the signs of noise can't be predicted.
static int phase_cs16(int x, int y)
{
    int const sign_x = -(x < 0);
    int const sign_y = -(y < 0);
    int const abs_x  = (x ^ sign_x) - sign_x;
    int const abs_y  = (y ^ sign_y) - sign_y;
    int const sum    = abs_x + abs_y;
    int phase = phase_ratio[1024 + (abs_x - abs_y) * 1024 / (sum + !sum)];
    phase = (phase ^ sign_x) - sign_x + (sign_x & 32768); // half a turn minus the phase if x is negative
    return (phase ^ sign_y) - sign_y;
}

/// Fast Instantaneous frequency and Low Pass filter, CS16 samples.
void baseband_demod_FM_cs16(demodfm_state_t *state, int16_t const *x_buf, int16_t *y_buf, uint32_t num_samples, uint32_t samp_rate, float low_pass)
{
    // Select filter coeffs, [b,a] = butter(1, cutoff)
    // e.g [b,a] = butter(1, 0.1) -> 3x tau (95%) ~10 samples, 250k -> 40us, 1024k -> 10us
    // a = 1.00000, 0.72654; b = 0.13673, 0.13673;
    // e.g. [b,a] = butter(1, 0.2) -> 3x tau (95%) ~5 samples, 250k -> 20us, 1024k -> 5us
    // a = 1.00000, 0.50953; b = 0.24524, 0.24524;
    if (state->rate != samp_rate) {
        if (low_pass > 1e4f) {
            low_pass = low_pass / samp_rate;
        } else if (low_pass >= 1.0f) {
            low_pass = 1e6f / low_pass / samp_rate;
        }
        print_logf(LOG_NOTICE, "Baseband", "low pass filter for %u Hz at cutoff %.0f Hz, %.1f us",
                samp_rate, samp_rate * (double)low_pass, 1e6 / (samp_rate * (double)low_pass));
        double ita  = 1.0 / tan(M_PI_2 * low_pass);
        double gain = 1.0 / (1.0 + ita);
        state->alp_32[0] = FIX32(1.0);
        state->alp_32[1] = FIX32((ita - 1.0) * gain); // scaled by -1
        state->blp_32[0] = FIX32(gain);
        state->blp_32[1] = FIX32(gain);
        state->rate      = samp_rate;
        calc_phases();
    }
    int64_t const *alp = state->alp_32;
    int64_t const *blp = state->blp_32;

    // Pre-feed old sample
    int16_t x0p = state->xp; // Phase
    int32_t x0f = state->xf; // Instantaneous frequency
    int32_t y0f = state->yf; // Instantaneous frequency, low pass filtered

    for (unsigned n = 0; n < num_samples; n++) {
        // delay old sample
        int16_t const x1p = x0p;
        int32_t const x1f = x0f;
        int32_t const y1f = y0f;
        // the frequency is the phase difference, the subtraction wraps to -half..half turn
        x0p = (int16_t)phase_cs16(x_buf[0], x_buf[1]);
        x0f = (int16_t)(x0p - x1p) * 65536;
        x_buf += 2;
        // Low pass filter
        // y0f      = (alp[1] * y1f + blp[0] * x0f + blp[1] * x1f) >> F_SCALE32;
        y0f      = (alp[1] * y1f + blp[0] * ((int64_t)x0f + x1f)) >> F_SCALE32; // note: blp[0]==blp[1]
        *y_buf++ = y0f >> 16; // not really losing info here, maybe optimize earlier
    }

    // Store newest sample for next run
    state->xp = x0p;
    state->xf = x0f;
    state->yf = y0f;
}

void baseband_init(void)
{
    calc_squares();
    calc_phases();
}
