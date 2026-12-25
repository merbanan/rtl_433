/** @file
    BPSK demodulation.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#ifndef INCLUDE_PSK_DEMOD_H_
#define INCLUDE_PSK_DEMOD_H_

#include <stdint.h>

/// The PSK output has little noise, use a lower minimum detection level (dB).
#define PSK_LEVEL_OFFSET -12.0f

typedef struct psk_demod psk_demod_t;

/// Create a demodulator.
///
/// @param bit_width shortest bit period in us, longer ones work also
psk_demod_t *psk_demod_create(float bit_width);

void psk_demod_free(psk_demod_t *psk);

/// Reset the demodulator to initial values.
void psk_demod_reset(psk_demod_t *psk);

/// Demodulate BPSK to an envelope.
///
/// Tracks the carrier, the output is the magnitude for one phase and the noise level for
/// the opposite phase. It is not known which phase is which, this only works with differential coding.
///
/// @param psk demodulator state
/// @param iq_buf input samples, CU8 or CS16
/// @param sample_size size of a sample in bytes, CU8: 2, CS16: 4
/// @param[out] y_buf output, magnitude with 16384 as full scale
/// @param len number of samples
/// @param samp_rate sample rate in samples per second
/// @param min_level minimum output of interest, weaker parts are skipped
/// @return length of the used low-pass filter in input samples
unsigned psk_demod_bpsk(psk_demod_t *psk, void const *iq_buf, int sample_size, int16_t *y_buf, unsigned len, uint32_t samp_rate, float min_level);

#endif /* INCLUDE_PSK_DEMOD_H_ */
