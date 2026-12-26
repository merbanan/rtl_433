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

#include "pulse_data.h"

#include <stdint.h>

/// Largest number of different bit rates.
#define PSK_MAX_RATES 8

typedef struct psk_demod psk_demod_t;

/// Create a demodulator.
psk_demod_t *psk_demod_create(void);

void psk_demod_free(psk_demod_t *psk);

/// Add a bit rate, returns 0 if there are too many.
int psk_demod_add_rate(psk_demod_t *psk, unsigned bit_width_ns);

/// Reset the demodulator to initial values.
void psk_demod_reset(psk_demod_t *psk);

/// Collect samples until there is something to demodulate.
///
/// @param psk demodulator state
/// @param iq_buf input samples, CU8 or CS16
/// @param sample_size size of a sample in bytes, CU8: 2, CS16: 4
/// @param len number of samples, 0 at the end of the input
/// @param samp_rate sample rate in samples per second
/// @param min_level minimum magnitude of interest, 16384 is full scale
/// @param[out] ready set if psk_demod_next() needs to be called until it returns 0
/// @return number of used samples, call again with the others
unsigned psk_demod_push(psk_demod_t *psk, void const *iq_buf, int sample_size, unsigned len, uint32_t samp_rate, unsigned min_level, int *ready);

/// Demodulate the next BPSK signal.
///
/// Pulses and gaps are the two phases, use pulse_slicer_dbpsk() to get the bits.
///
/// @param psk demodulator state
/// @param[out] pulses the signal, the times are relative to the last used sample
/// @return 1 if there is a signal, 0 if there are no more
int psk_demod_next(psk_demod_t *psk, pulse_data_t *pulses);

#endif /* INCLUDE_PSK_DEMOD_H_ */
