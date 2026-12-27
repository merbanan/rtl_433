/** @file
    Pulse detection functions, FSK pulse detector.

    Copyright (C) 2015 Tommy Vestermark
    Copyright (C) 2019 Benjamin Larsson.
    Copyright (C) 2022 Christian W. Zuckschwerdt <zany@triq.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "pulse_detect_fsk.h"
#include "c_util.h" // for MIN(), MAX()
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

// FSK adaptive frequency estimator constants
#define FSK_DEFAULT_FM_DELTA 3800       // Default estimate for frequency delta
#define FSK_EST_SLOW        64          // Constant for slowness of FSK estimators
#define FSK_EST_FAST        16          // Constant for slowness of FSK estimators
#define FSK_MINMAX_DECAY    6           // Min/max tracker decay per sample
#define FSK_MINMAX_HYSTERESIS_DIVISOR 3 // Hysteresis band as a fraction of the min/max span
#define FSK_MINMAX_STEP_DIVISOR 32      // Largest step of a settled tracker as a fraction of the min/max span
#define FSK_MINMAX_SETTLED_SAMPLES 24   // Run length that shows the real level, short runs end in the filter slope

// Limits for an FSK burst on a later pulse of the envelope package, e.g. after a
// key-up transient or an interferer. Not used for a retry.
// Min length, trying to decode every short pulse takes too much CPU time.
#define FSK_MIN_LATER_BURST_US 3000
// Min gap before the burst, a shorter dip is part of the previous carrier.
#define FSK_MIN_LATER_GAP_US 200

/// Clear pulse data like pulse_data_clear(), but keep the pulse and gap arrays
/// beyond the first entry. Runs on every envelope pulse, the arrays are large and
/// the detectors write a pulse or gap before reading it.
static void pulse_data_reset_fields(pulse_data_t *data)
{
    memset(data, 0, offsetof(pulse_data_t, pulse));
    data->pulse[0] = 0;
    data->gap[0]   = 0;
    memset(&data->ook_low_estimate, 0, sizeof(*data) - offsetof(pulse_data_t, ook_low_estimate));
}

void pulse_detect_fsk_init(pulse_detect_fsk_t *s)
{
    *s              = (pulse_detect_fsk_t){0};
    s->var_test_max = INT16_MIN;
    s->var_test_min = INT16_MAX;
    s->skip_samples = 40;
}

int pulse_detect_fsk_package(pulse_detect_fsk_t *s, int16_t const *fm_data,
        pulse_detect_span_t const *span, int event, pulse_data_t const *pulses,
        pulse_data_t *fsk_pulses, unsigned detector)
{
    if (event == PULSE_DETECT_START || event == PULSE_DETECT_RESTART || event == PULSE_DETECT_RETRY) {
        // A restart or retry begins at the new pulse, right after the previous pulses and gaps.
        unsigned const skip = span->pulse_start;
        pulse_detect_fsk_init(s);
        s->restarted   = event == PULSE_DETECT_RESTART;
        s->first_pulse = event == PULSE_DETECT_START ? 0 : pulses->num_pulses;
        if (event == PULSE_DETECT_START) {
            pulse_data_clear(fsk_pulses);
        }
        else {
            pulse_data_reset_fields(fsk_pulses);
        }
        fsk_pulses->sample_rate = pulses->sample_rate;
        fsk_pulses->offset      = pulses->offset + skip;
        fsk_pulses->start_ago   = pulses->start_ago - skip;
        return 0;
    }

    // Buffer boundaries do not terminate the carrier or restart estimation.
    if (span->len) {
        int16_t const *fm = fm_data + span->start;
        switch (detector) {
        case FSK_PULSE_DETECTOR_CLASSIC:
            pulse_detect_fsk_classic(s, fm, span->len, fsk_pulses);
            break;
        case FSK_PULSE_DETECTOR_MINMAX:
            pulse_detect_fsk_minmax(s, fm, span->len, fsk_pulses);
            break;
        case FSK_PULSE_DETECTOR_HYSTERESIS:
            pulse_detect_fsk_minmax_hysteresis(s, fm, span->len, fsk_pulses);
            break;
        case FSK_PULSE_DETECTOR_MEDIAN:
            pulse_detect_fsk_minmax_median(s, fm, span->len, fsk_pulses);
            break;
        default:
            fprintf(stderr, "pulse_detect_fsk_package(): Unknown FSK pulse detector %u!\n", detector);
            return 0;
        }
    }

    if (event != PULSE_DETECT_PULSE || fsk_pulses->num_pulses <= PD_MIN_PULSES)
        return 0;

    int const samples_per_ms = pulses->sample_rate / 1000;
    if (s->restarted
            && (pulses->pulse[s->first_pulse] < FSK_MIN_LATER_BURST_US * samples_per_ms / 1000
                    || pulses->gap[s->first_pulse - 1] < FSK_MIN_LATER_GAP_US * samples_per_ms / 1000)) {
        return 0;
    }

    return 1;
}

void pulse_detect_fsk_finalize(pulse_detect_fsk_t *s, pulse_data_t const *pulses,
        pulse_data_t *fsk_pulses, unsigned detector)
{
    // Store last pulse/gap
    if (detector == FSK_PULSE_DETECTOR_CLASSIC)
        pulse_detect_fsk_wrap_up(s, fsk_pulses);
    else
        pulse_detect_fsk_minmax_wrap_up(s, fsk_pulses);
    fsk_pulses->fsk_f1_est        = s->fm_f1_est;
    fsk_pulses->fsk_f2_est        = s->fm_f2_est;
    fsk_pulses->ook_low_estimate  = pulses->ook_low_estimate;
    fsk_pulses->ook_high_estimate = pulses->ook_high_estimate;
    fsk_pulses->end_ago           = pulses->end_ago;
}

void pulse_detect_fsk_classic(pulse_detect_fsk_t *s, int16_t const *fm_data, unsigned len, pulse_data_t *fsk_pulses)
{
    for (unsigned i = 0; i < len; ++i) {
        int16_t const fm_n = fm_data[i];
        int const fm_f1_delta = abs(fm_n - s->fm_f1_est); // Get delta from F1 frequency estimate
        int const fm_f2_delta = abs(fm_n - s->fm_f2_est); // Get delta from F2 frequency estimate
        s->fsk_pulse_length += 1;

        switch(s->fsk_state) {
            case PD_FSK_STATE_INIT:        // Initial frequency - High or low?
                // Initial samples?
                if (s->fsk_pulse_length < PD_MIN_PULSE_SAMPLES) {
                    s->fm_f1_est = s->fm_f1_est/2 + fm_n/2;        // Quick initial estimator
                }
                // Above default frequency delta?
                else if (fm_f1_delta > (FSK_DEFAULT_FM_DELTA/2)) {
                    // Positive frequency delta - Initial frequency was low (gap)
                    if (fm_n > s->fm_f1_est) {
                        s->fsk_state = PD_FSK_STATE_FH;
                        s->fm_f2_est = s->fm_f1_est;    // Switch estimates
                        s->fm_f1_est = fm_n;            // Prime F1 estimate
                        fsk_pulses->pulse[0] = 0;        // Initial frequency was a gap...
                        fsk_pulses->gap[0] = s->fsk_pulse_length;        // Store gap width
                        fsk_pulses->num_pulses += 1;
                        s->fsk_pulse_length = 0;
                    }
                    // Negative Frequency delta - Initial frequency was high (pulse)
                    else {
                        s->fsk_state = PD_FSK_STATE_FL;
                        s->fm_f2_est = fm_n;    // Prime F2 estimate
                        fsk_pulses->pulse[0] = s->fsk_pulse_length;    // Store pulse width
                        s->fsk_pulse_length = 0;
                    }
                }
                // Still below threshold
                else {
                    s->fm_f1_est += fm_n/FSK_EST_FAST - s->fm_f1_est/FSK_EST_FAST;    // Fast estimator
                }
                break;
            case PD_FSK_STATE_FH:        // Pulse high at F1 frequency
                // Closer to F2 than F1?
                if (fm_f1_delta > fm_f2_delta) {
                    s->fsk_state = PD_FSK_STATE_FL;
                    // Store if pulse is not too short (suppress spurious)
                    if (s->fsk_pulse_length >= PD_MIN_PULSE_SAMPLES) {
                        fsk_pulses->pulse[fsk_pulses->num_pulses] = s->fsk_pulse_length;    // Store pulse width
                        s->fsk_pulse_length = 0;
                    }
                    // Else rewind to last gap
                    else {
                        s->fsk_pulse_length += fsk_pulses->gap[fsk_pulses->num_pulses-1];    // Restore counter
                        fsk_pulses->num_pulses -= 1;        // Rewind one pulse
                        // Are we back to initial frequency? (Was initial frequency a gap?)
                        if ((fsk_pulses->num_pulses == 0) && (fsk_pulses->pulse[0] == 0)) {
                            s->fm_f1_est = s->fm_f2_est;    // Switch back estimates
                            s->fsk_state = PD_FSK_STATE_INIT;
                        }
                    }
                }
                // Still below threshold
                else {
                    if (fm_n > s->fm_f1_est) {
                        s->fm_f1_est += fm_n/FSK_EST_FAST - s->fm_f1_est/FSK_EST_FAST;    // Fast estimator
                    } else {
                        s->fm_f1_est += fm_n/FSK_EST_SLOW - s->fm_f1_est/FSK_EST_SLOW;    // Slow estimator
                    }
                }
                break;
            case PD_FSK_STATE_FL:        // Pulse gap at F2 frequency
                // Freq closer to F1 than F2 ?
                if (fm_f2_delta > fm_f1_delta) {
                    s->fsk_state = PD_FSK_STATE_FH;
                    // Store if pulse is not too short (suppress spurious)
                    if (s->fsk_pulse_length >= PD_MIN_PULSE_SAMPLES) {
                        fsk_pulses->gap[fsk_pulses->num_pulses] = s->fsk_pulse_length;    // Store gap width
                        fsk_pulses->num_pulses += 1;    // Go to next pulse
                        s->fsk_pulse_length = 0;
                        // When pulse buffer is full go to error state
                        if (fsk_pulses->num_pulses >= PD_MAX_PULSES) {
                            //fprintf(stderr, "pulse_detect_fsk_classic(): Maximum number of pulses reached!\n");
                            //s->fsk_state = PD_FSK_STATE_ERROR;
                            // TODO: workaround, specifically for the Inkbird-ITH20R: free some of the buffer
                            pulse_data_shift(fsk_pulses);
                        }
                    }
                    // Else rewind to last pulse
                    else {
                        s->fsk_pulse_length += fsk_pulses->pulse[fsk_pulses->num_pulses];    // Restore counter
                        // Are we back to initial frequency?
                        if (fsk_pulses->num_pulses == 0) {
                            s->fsk_state = PD_FSK_STATE_INIT;
                        }
                    }
                }
                // Still below threshold
                else {
                    if (fm_n < s->fm_f2_est) {
                        s->fm_f2_est += fm_n/FSK_EST_FAST - s->fm_f2_est/FSK_EST_FAST;    // Fast estimator
                    } else {
                        s->fm_f2_est += fm_n/FSK_EST_SLOW - s->fm_f2_est/FSK_EST_SLOW;    // Slow estimator
                    }
                }
                break;
            case PD_FSK_STATE_ERROR:        // Stay here until cleared
                break;
            default:
                fprintf(stderr, "pulse_detect_fsk_classic(): Unknown FSK state!!\n");
                s->fsk_state = PD_FSK_STATE_ERROR;
        } // switch(s->fsk_state)
    }
}

void pulse_detect_fsk_wrap_up(pulse_detect_fsk_t *s, pulse_data_t *fsk_pulses)
{
    if (fsk_pulses->num_pulses < PD_MAX_PULSES) { // Avoid overflow
        s->fsk_pulse_length += 1;
        if (s->fsk_state == PD_FSK_STATE_FH) {
            fsk_pulses->pulse[fsk_pulses->num_pulses] = s->fsk_pulse_length; // Store last pulse
            fsk_pulses->gap[fsk_pulses->num_pulses]   = 0;                   // Zero gap at end
        }
        else {
            fsk_pulses->gap[fsk_pulses->num_pulses] = s->fsk_pulse_length; // Store last gap
        }
        fsk_pulses->num_pulses += 1;
    }
}

void pulse_detect_fsk_minmax_wrap_up(pulse_detect_fsk_t *s, pulse_data_t *fsk_pulses)
{
    // The min/max tracker keeps running on noise for a few samples after the
    // carrier drops, so a final F1 run shorter than a proper pulse is junk.
    // The preceding pulse/gap pair is already stored, just drop the run.
    if (s->fsk_state == PD_FSK_STATE_FH && s->fsk_pulse_length + 1 < PD_MIN_PULSE_SAMPLES) {
        return;
    }
    pulse_detect_fsk_wrap_up(s, fsk_pulses);
}

static int16_t median3(pulse_detect_fsk_t *s, int16_t sample)
{
    if (s->median_count < 3) {
        s->median_samples[s->median_count++] = sample;
        return sample;
    }

    s->median_samples[0] = s->median_samples[1];
    s->median_samples[1] = s->median_samples[2];
    s->median_samples[2] = sample;

    int const a = s->median_samples[0];
    int const b = s->median_samples[1];
    int const c = s->median_samples[2];
    return a + b + c - MIN(a, MIN(b, c)) - MAX(a, MAX(b, c));
}

/// Step of a min/max tracker to a sample that is outside of the span by `over`.
///
/// An FM click is a short peak far outside of both levels. A tracker that follows it moves
/// the midpoint beyond both levels, then there are no more edges and it never decays.
static int minmax_tracker_step(int over, int span, int settled)
{
    if (!settled) {
        return over;
    }
    return MIN(over, MAX(span / FSK_MINMAX_STEP_DIVISOR, 2 * FSK_MINMAX_DECAY));
}

static void pulse_detect_fsk_minmax_impl(pulse_detect_fsk_t *s, int16_t const *fm_data, unsigned len,
        pulse_data_t *fsk_pulses, int use_hysteresis, int decay, int use_median)
{
    for (unsigned i = 0; i < len; ++i) {
        int16_t fm_n = fm_data[i];
        int16_t mid = 0;

        if (use_median) {
            fm_n = median3(s, fm_n);
        }

        /* Skip a few samples in the beginning, need for framing
         * otherwise the min/max trackers won't converge properly
         */
        if (!s->skip_samples) {
            int const last_span = s->var_test_max - s->var_test_min;
            if (fm_n > s->var_test_max) {
                s->var_test_max += minmax_tracker_step(fm_n - s->var_test_max, last_span, s->max_settled);
            }
            if (fm_n < s->var_test_min) {
                s->var_test_min -= minmax_tracker_step(s->var_test_min - fm_n, last_span, s->min_settled);
            }
            mid = (s->var_test_max + s->var_test_min) / 2;
            if (fm_n > mid) {
                s->var_test_max -= decay;
            }
            if (fm_n < mid) {
                s->var_test_min += decay;
            }
            int const span = s->var_test_max - s->var_test_min;
            int const hyst = use_hysteresis && span > 0 ? span / FSK_MINMAX_HYSTERESIS_DIVISOR : 0;

            s->fsk_pulse_length += 1;
            switch(s->fsk_state) {
                case PD_FSK_STATE_INIT:
                    if (fm_n > mid) {
                        s->fsk_state = PD_FSK_STATE_FH;
                    }
                    if (fm_n <= mid) {
                        s->fsk_state = PD_FSK_STATE_FL;
                    }
                    break;
                case PD_FSK_STATE_FH:
                    if (fm_n < mid - hyst) {
                        s->fsk_state = PD_FSK_STATE_FL;
                        // The first pulse and gap can be an unmodulated carrier.
                        if (fsk_pulses->num_pulses > 0 && s->fsk_pulse_length >= FSK_MINMAX_SETTLED_SAMPLES) {
                            s->max_settled = 1;
                        }
                        fsk_pulses->pulse[fsk_pulses->num_pulses] = s->fsk_pulse_length;
                        s->fsk_pulse_length = 0;
                    }
                    s->fm_f2_est += fm_n / FSK_EST_SLOW - s->fm_f2_est / FSK_EST_SLOW; // Slow estimator
                    break;
                case PD_FSK_STATE_FL:
                    if (fm_n > mid + hyst) {
                        s->fsk_state = PD_FSK_STATE_FH;
                        if (fsk_pulses->num_pulses > 0 && s->fsk_pulse_length >= FSK_MINMAX_SETTLED_SAMPLES) {
                            s->min_settled = 1;
                        }
                        fsk_pulses->gap[fsk_pulses->num_pulses] = s->fsk_pulse_length;
                        fsk_pulses->num_pulses += 1;
                        s->fsk_pulse_length = 0;
                        // When pulse buffer is full go to error state
                        if (fsk_pulses->num_pulses >= PD_MAX_PULSES) {
                            //fprintf(stderr, "pulse_detect_fsk_minmax(): Maximum number of pulses reached!\n");
                            //s->fsk_state = PD_FSK_STATE_ERROR;
                            // TODO: workaround, specifically for the Inkbird-ITH20R: free some of the buffer
                            pulse_data_shift(fsk_pulses);
                        }
                    }
                    s->fm_f1_est += fm_n / FSK_EST_SLOW - s->fm_f1_est / FSK_EST_SLOW; // Slow estimator
                    break;
                case PD_FSK_STATE_ERROR:        // Stay here until cleared
                    break;
                default:
                    fprintf(stderr, "pulse_detect_fsk_minmax(): Unknown FSK state!!\n");
                    s->fsk_state = PD_FSK_STATE_ERROR;
                    break;
            }
        }
        if (s->skip_samples > 0) {
            s->skip_samples -= 1;
        }
    }
}

void pulse_detect_fsk_minmax(pulse_detect_fsk_t *s, int16_t const *fm_data, unsigned len, pulse_data_t *fsk_pulses)
{
    pulse_detect_fsk_minmax_impl(s, fm_data, len, fsk_pulses, 0, FSK_MINMAX_DECAY, 0);
}

void pulse_detect_fsk_minmax_hysteresis(pulse_detect_fsk_t *s, int16_t const *fm_data, unsigned len, pulse_data_t *fsk_pulses)
{
    pulse_detect_fsk_minmax_impl(s, fm_data, len, fsk_pulses, 1, FSK_MINMAX_DECAY, 0);
}

void pulse_detect_fsk_minmax_median(pulse_detect_fsk_t *s, int16_t const *fm_data, unsigned len, pulse_data_t *fsk_pulses)
{
    pulse_detect_fsk_minmax_impl(s, fm_data, len, fsk_pulses, 0, 0, 1);
}
