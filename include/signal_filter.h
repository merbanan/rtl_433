/** @file
    Find signals in IQ samples and filter them to their channel.

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#ifndef INCLUDE_SIGNAL_FILTER_H_
#define INCLUDE_SIGNAL_FILTER_H_

#include <stdint.h>

typedef struct signal_filter signal_filter_t;

/// Create the signal filter, returns NULL on alloc failure.
signal_filter_t *signal_filter_create(void);

void signal_filter_free(signal_filter_t *sf);

/// Drop all samples, e.g. on a new input.
void signal_filter_reset(signal_filter_t *sf);

/// Store samples until the end of a signal.
///
/// Call again with the remaining samples after a signal is processed.
/// The samples of the last signal are dropped with the next call.
///
/// @param sf the signal filter
/// @param iq_buf CU8 or CS16 samples
/// @param sample_size size of a sample, 2 for CU8 or 4 for CS16
/// @param len number of samples, 0 ends the last signal
/// @param samp_rate sample rate in Hz
/// @param busy number of samples at the end where a signal can't end yet
/// @param[out] ready set to 1 if there is a signal
/// @return number of used samples
unsigned signal_filter_push(signal_filter_t *sf, void const *iq_buf, int sample_size, unsigned len, uint32_t samp_rate, unsigned busy, int *ready);

/// Number of stored samples of the current signal.
unsigned signal_filter_len(signal_filter_t const *sf);

/// Find the channel of the current signal.
///
/// @param sf the signal filter
/// @param[out] offset_hz center of the channel
/// @param[out] level average magnitude of the signal, 16384 is full scale
/// @return number of filters to try, 0 if there is only noise
unsigned signal_filter_analyze(signal_filter_t *sf, int32_t *offset_hz, unsigned *level);

/// Start to filter the current signal.
///
/// @param sf the signal filter
/// @param filter number of the filter: 0 for the whole channel, 1 for two tones or a narrow channel
void signal_filter_start(signal_filter_t *sf, unsigned filter);

/// Filter and demodulate the next samples of the current signal.
///
/// @param sf the signal filter
/// @param[out] am magnitude, 16384 is full scale
/// @param[out] fm frequency from the center of the channel, INT16_MAX is half of the sample rate
/// @param len size of the output in samples
/// @return number of samples, 0 at the end
unsigned signal_filter_read(signal_filter_t *sf, int16_t *am, int16_t *fm, unsigned len);

#endif /* INCLUDE_SIGNAL_FILTER_H_ */
