/** @file
    Streaming envelope/FSK detector tests.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "pulse_detect.h"
#include "pulse_detect_fsk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLES 200000
#define PACKAGES 8

static int16_t am[SAMPLES];
static int16_t fm[SAMPLES];

typedef struct {
    unsigned count;
    int type[PACKAGES];
    uint64_t start[PACKAGES];
    uint64_t end[PACKAGES];
    pulse_data_t data[PACKAGES];
} result_t;

typedef struct {
    pulse_detect_t *ook;
    pulse_detect_fsk_t fsk;
    pulse_data_t pulses;
    pulse_data_t fsk_pulses;
    uint64_t fsk_start; ///< FSK package start, recorded on START, RESTART and RETRY
    unsigned mode; ///< One of FSK_PULSE_DETECTOR_*
    unsigned reject; ///< Number of FSK packages to reject per run, like an undecodable package
    unsigned reject_left;
    int rejected; ///< Current FSK package was rejected
} detector_t;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

static void record(result_t *result, int type, pulse_data_t const *data, unsigned offset, unsigned len)
{
    unsigned i = result->count++;
    CHECK(i < PACKAGES);
    CHECK(data->num_pulses > 0 && data->num_pulses <= PD_MAX_PULSES);
    result->type[i] = type;
    result->start[i] = offset + len - data->start_ago;
    result->end[i] = offset + len - data->end_ago;
    result->data[i] = *data;
    // Compare stream positions, independent of the current buffer end.
    result->data[i].start_ago = 0;
    result->data[i].end_ago = 0;
}

static void process(detector_t *d, unsigned offset, unsigned len, result_t *result)
{
    d->fsk_pulses.start_ago += len;
    unsigned calls = 0;
    for (;;) {
        CHECK(++calls < 4 * (len + 1) + 10);
        pulse_detect_span_t span;
        int event = pulse_detect_package(d->ook, am + offset, fm + offset,
                len, 250000, offset, &d->pulses, &span);
        CHECK(span.start <= len);
        CHECK(span.len <= len - span.start);
        int type = 0;
        pulse_data_t *data = &d->pulses;
        int const fsk = pulse_detect_fsk_package(&d->fsk, fm + offset, &span, event,
                &d->pulses, &d->fsk_pulses, d->mode);
        if (event == PULSE_DETECT_START || event == PULSE_DETECT_RESTART || event == PULSE_DETECT_RETRY) {
            d->fsk_start = d->fsk_pulses.offset;
            d->rejected  = 0;
        }
        if (fsk && !d->rejected && d->reject_left) {
            // Keep the OOK package, FSK is tried again on its next pulse.
            d->reject_left -= 1;
            d->rejected = 1;
            pulse_detect_retry_fsk(d->ook);
        }
        else if (fsk && !d->rejected) {
            pulse_detect_fsk_finalize(&d->fsk, &d->pulses, &d->fsk_pulses, d->mode);
            pulse_detect_skip_package(d->ook);
            type = PULSE_DATA_FSK;
            data = &d->fsk_pulses;
        }
        else if (event == PULSE_DETECT_OOK) {
            type = PULSE_DATA_OOK;
        }
        if (type) {
            CHECK(offset + len - data->start_ago == (type == PULSE_DATA_FSK ? d->fsk_start : d->pulses.offset));
            record(result, type, data, offset, len);
        }
        if (type == PULSE_DATA_FSK && d->pulses.num_pulses > 0) {
            // The pulses before the FSK burst are an OOK package ending at the burst.
            d->pulses.end_ago = d->fsk_pulses.start_ago;
            record(result, PULSE_DATA_OOK, &d->pulses, offset, len);
        }
        if (event == PULSE_DETECT_END)
            break;
    }

    // Empty buffers must leave warmup and partially received carriers intact.
    if (d->mode == FSK_PULSE_DETECTOR_CLASSIC)
        pulse_detect_fsk_classic(&d->fsk, NULL, 0, &d->fsk_pulses);
    else if (d->mode == FSK_PULSE_DETECTOR_MINMAX)
        pulse_detect_fsk_minmax(&d->fsk, NULL, 0, &d->fsk_pulses);
    else if (d->mode == FSK_PULSE_DETECTOR_HYSTERESIS)
        pulse_detect_fsk_minmax_hysteresis(&d->fsk, NULL, 0, &d->fsk_pulses);
    else
        pulse_detect_fsk_minmax_median(&d->fsk, NULL, 0, &d->fsk_pulses);
}

static void run(detector_t *d, unsigned len, unsigned chunk, result_t *result)
{
    *result = (result_t){0};
    d->reject_left = d->reject;
    d->rejected    = 0;
    pulse_detect_reset(d->ook);
    pulse_detect_fsk_init(&d->fsk);
    pulse_data_clear(&d->pulses);
    pulse_data_clear(&d->fsk_pulses);
    for (unsigned offset = 0; offset < len;) {
        unsigned n = len - offset < chunk ? len - offset : chunk;
        process(d, offset, n, result);
        offset += n;
    }
    process(d, len, 0, result);
    unsigned count = result->count;
    process(d, len, 0, result);
    CHECK(result->count == count); // Repeated flush cannot duplicate a package.
}

static void carrier(unsigned start, unsigned len, int fsk)
{
    CHECK(start + len <= SAMPLES);
    for (unsigned i = start; i < start + len; ++i) {
        am[i] = 8000;
        fm[i] = fsk ? (((i - start) / 64) % 2 ? -6000 : 6000) : 3500;
    }
}

static void check_chunks(detector_t *d, char const *name, unsigned len,
        unsigned count, int first_type)
{
    // Include single samples and boundaries around the short-gap filter.
    unsigned const chunks[] = {1, 9, 10, 11, 63, 64, 127, 1024, 2048, 4096, 6154};
    static result_t reference;
    static result_t actual;
    run(d, len, SAMPLES, &reference);
    if (reference.count != count) {
        fprintf(stderr, "%s mode %u: %u packages, expected %u\n", name, d->mode, reference.count, count);
        exit(1);
    }
    if (count) {
        CHECK(reference.type[0] == first_type);
        CHECK(reference.start[0] == 2048);
        if (first_type == PULSE_DATA_FSK) {
            CHECK(reference.data[0].num_pulses > PD_MIN_PULSES);
            CHECK(abs(reference.data[0].fsk_f1_est - reference.data[0].fsk_f2_est) > 3000);
        }
        else {
            CHECK(reference.data[0].fsk_f1_est > 0);
        }
    }
    for (unsigned i = 0; i < sizeof(chunks) / sizeof(*chunks); ++i) {
        run(d, len, chunks[i], &actual);
        if (actual.count != reference.count) {
            fprintf(stderr, "%s mode %u chunk %u: %u packages, expected %u\n",
                    name, d->mode, chunks[i], actual.count, reference.count);
            exit(1);
        }
        for (unsigned j = 0; j < count; ++j) {
            pulse_data_t const *a = &actual.data[j];
            pulse_data_t const *b = &reference.data[j];
            if (actual.type[j] != reference.type[j] || actual.start[j] != reference.start[j]
                    || actual.end[j] != reference.end[j]
                    || a->offset != b->offset || a->num_pulses != b->num_pulses
                    || a->fsk_f1_est != b->fsk_f1_est || a->fsk_f2_est != b->fsk_f2_est
                    || a->ook_low_estimate != b->ook_low_estimate
                    || a->ook_high_estimate != b->ook_high_estimate
                    || memcmp(a->pulse, b->pulse, a->num_pulses * sizeof(*a->pulse))
                    || memcmp(a->gap, b->gap, a->num_pulses * sizeof(*a->gap))) {
                fprintf(stderr, "%s mode %u chunk %u: package %u differs\n",
                        name, d->mode, chunks[i], j);
                exit(1);
            }
        }
    }
}

static void fsk_tail(unsigned start, unsigned len, unsigned high)
{
    // FM after the carrier drops: low, then the last `high` samples at the high level
    for (unsigned i = 0; i < len; ++i)
        fm[start + i] = i + high >= len ? 6000 : -6000;
}

static void check_last_pulse(detector_t *d, char const *name, unsigned num_pulses, int pulse, int gap)
{
    static result_t result;
    check_chunks(d, name, SAMPLES, 1, PULSE_DATA_FSK);
    run(d, SAMPLES, SAMPLES, &result);
    pulse_data_t const *p = &result.data[0];
    unsigned const n      = p->num_pulses;
    if (n != num_pulses || p->pulse[n - 1] != pulse || p->gap[n - 1] != gap) {
        fprintf(stderr, "%s mode %u: %u pulses, last %d/%d, expected %u pulses, last %d/%d\n",
                name, d->mode, n, p->pulse[n - 1], p->gap[n - 1], num_pulses, pulse, gap);
        exit(1);
    }
}

int main(void)
{
    detector_t d = {.ook = pulse_detect_create()};
    CHECK(d.ook);
    for (d.mode = 0; d.mode < FSK_PULSE_DETECTOR_COUNT; ++d.mode) {
        memset(am, 0, sizeof(am));
        memset(fm, 0, sizeof(fm));
        check_chunks(&d, "empty", 0, 0, 0);
        check_chunks(&d, "silence", SAMPLES, 0, 0);

        carrier(2048, 800, 0);
        check_chunks(&d, "constant-frequency OOK", SAMPLES, 1, PULSE_DATA_OOK);
        check_chunks(&d, "OOK flush in pulse", 2500, 1, PULSE_DATA_OOK);
        check_chunks(&d, "OOK flush in short gap", 2850, 1, PULSE_DATA_OOK);
        memset(am, 0, sizeof(am));
        carrier(2048, 5, 0);
        check_chunks(&d, "spurious first pulse", SAMPLES, 0, 0);

        memset(am, 0, sizeof(am));
        carrier(2048, 4096, 1);
        check_chunks(&d, "FSK", SAMPLES, 1, PULSE_DATA_FSK);
        check_chunks(&d, "FSK flush in pulse", 6000, 1, PULSE_DATA_FSK);
        check_chunks(&d, "FSK flush in short gap", 6145, 1, PULSE_DATA_FSK);

        // The burst ends in a low run, the last pulse and gap must be stored.
        carrier(2048, 4096, 1);
        fsk_tail(6144, 10, 0);
        // The median filter delays the FM samples by one, the last gap ends early.
        int const delay = d.mode == FSK_PULSE_DETECTOR_MEDIAN;
        check_last_pulse(&d, "FSK last pulse", 32, 64, 74 - delay);
        // A short high run while the gap is confirmed is noise after the carrier
        // dropped. Classic keeps it, minmax drops it.
        fsk_tail(6144, 10, 6);
        if (d.mode == FSK_PULSE_DETECTOR_CLASSIC)
            check_last_pulse(&d, "FSK trailing short run", 33, 6, 0);
        else
            check_last_pulse(&d, "FSK trailing short run", 32, 64, 68);
        // A click in the FM samples is a pulse, the FSK pulses after it are still found.
        for (int sign = -1; sign <= 1; sign += 2) {
            static result_t result;
            carrier(2048, 4096, 1);
            fsk_tail(6144, 10, 0);
            // Middle of a run at the opposite level
            unsigned const click = 2048 + (sign > 0 ? 9 : 10) * 64 + 30;
            for (unsigned i = 0; i < 5; ++i) {
                fm[click + i] = sign * 30000;
            }
            check_chunks(&d, "FSK click", SAMPLES, 1, PULSE_DATA_FSK);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.data[0].num_pulses >= 32);
            CHECK(result.data[0].pulse[result.data[0].num_pulses - 1] == 64);
        }
        for (unsigned gap = 1; gap <= 10; ++gap) {
            carrier(2048, 4096, 1);
            memset(am + 4096, 0, gap * sizeof(*am));
            check_chunks(&d, "FSK short gap", SAMPLES, 1, PULSE_DATA_FSK);
        }

        // FSK detection runs on every pulse. A burst after a key-up blip is FSK,
        // the blip before it is an OOK package of its own, ending at the burst.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            carrier(2048 - 49 - 50, 49, 0);
            carrier(2048, 4096, 1);
            fsk_tail(6144, 10, 0);
            check_chunks(&d, "FSK after key-up blip", SAMPLES, 2, PULSE_DATA_FSK);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.type[1] == PULSE_DATA_OOK && result.data[1].num_pulses == 1);
            CHECK(result.start[1] == 2048 - 49 - 50 && result.end[1] == 2048);
        }
        // Any pulses before the burst, e.g. an interfering transmission.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            for (unsigned i = 0; i < 4; ++i)
                carrier(1100 + i * 120, 60, 0);
            carrier(1560, 300, 0);
            carrier(2048 - 49 - 50, 49, 0);
            carrier(2048, 4096, 1);
            fsk_tail(6144, 10, 0);
            check_chunks(&d, "FSK after interferer", SAMPLES, 2, PULSE_DATA_FSK);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.type[1] == PULSE_DATA_OOK && result.data[1].num_pulses == 6);
            CHECK(result.start[1] == 1100 && result.end[1] == 2048);
        }
        // An FSK package after an OOK package starts at its own first pulse.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            for (unsigned i = 0; i < 4; ++i)
                carrier(2048 + i * 128, 64, 0);
            carrier(20000, 4096, 1);
            fsk_tail(24096, 10, 0);
            check_chunks(&d, "FSK after OOK package", SAMPLES, 2, PULSE_DATA_OOK);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.type[1] == PULSE_DATA_FSK && result.start[1] == 20000);
        }
        // A burst after a dip shorter than 200 us continues the previous carrier, it is OOK data.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            carrier(2048, 800, 0);
            carrier(2048 + 800 + 49, 4096, 1);
            fsk_tail(2048 + 800 + 49 + 4096, 10, 0);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.count == 1 && result.type[0] == PULSE_DATA_OOK && result.start[0] == 2048);
            CHECK(result.data[0].num_pulses == 2);
        }
        // A short burst after other pulses is OOK data, even with enough FSK runs.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            carrier(2048 - 49 - 50, 49, 0);
            carrier(2048, 700, 1);
            for (unsigned i = 0; i < 700; ++i)
                fm[2048 + i] = (i / 16) % 2 ? -6000 : 6000; // faster symbols: more than PD_MIN_PULSES
            fsk_tail(2048 + 700, 10, 0);
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.count == 1 && result.type[0] == PULSE_DATA_OOK && result.start[0] == 2048 - 49 - 50);
        }

        // A rejected FSK package stays OOK and FSK is tried again on its next pulse.
        {
            unsigned const chunks[] = {1, 10, 64, 1024, 4096, SAMPLES};
            static result_t result;
            memset(am, 0, sizeof(am));
            carrier(2048, 1500, 1);
            for (unsigned i = 0; i < 1500; ++i)
                fm[2048 + i] = (i / 32) % 2 ? -6000 : 6000; // faster symbols: more than PD_MIN_PULSES
            fsk_tail(2048 + 1500, 10, 0);
            carrier(3748, 4096, 1);
            fsk_tail(3748 + 4096, 10, 0);
            d.reject = 1;
            for (unsigned i = 0; i < sizeof(chunks) / sizeof(*chunks); ++i) {
                run(&d, SAMPLES, chunks[i], &result);
                CHECK(result.count == 2 && result.type[0] == PULSE_DATA_FSK && result.start[0] == 3748);
                CHECK(result.type[1] == PULSE_DATA_OOK && result.start[1] == 2048 && result.data[1].num_pulses == 1);
            }
            d.reject = 0;
        }

        // The retry after a rejected package also accepts a short burst after a short gap.
        {
            static result_t result;
            memset(am, 0, sizeof(am));
            carrier(2048, 700, 1);
            carrier(2048 + 700 + 20, 700, 1);
            for (unsigned i = 0; i < 1420; ++i)
                fm[2048 + i] = (i / 16) % 2 ? -6000 : 6000; // faster symbols: more than PD_MIN_PULSES
            fsk_tail(2048 + 1420, 10, 0);
            d.reject = 1;
            run(&d, SAMPLES, SAMPLES, &result);
            CHECK(result.count == 2 && result.type[0] == PULSE_DATA_FSK && result.start[0] == 2048 + 720);
            CHECK(result.type[1] == PULSE_DATA_OOK && result.start[1] == 2048 && result.data[1].num_pulses == 1);
            d.reject = 0;
        }

        memset(am, 0, sizeof(am));
        carrier(2048, 4096, 1);
        carrier(6156, 4096, 1);
        check_chunks(&d, "adjacent FSK packages", SAMPLES, 2, PULSE_DATA_FSK);
        carrier(14000, 100, 0);
        check_chunks(&d, "FSK followed by OOK", SAMPLES, 3, PULSE_DATA_FSK);

        memset(am, 0, sizeof(am));
        carrier(2048, 175000, 1);
        check_chunks(&d, "FSK pulse buffer rollover", SAMPLES, 1, PULSE_DATA_FSK);

        memset(am, 0, sizeof(am));
        for (unsigned i = 0; i <= PD_MAX_PULSES; ++i)
            carrier(2048 + i * 128, 64, 0);
        check_chunks(&d, "OOK pulse buffer full", SAMPLES, 2, PULSE_DATA_OOK);

        memset(am, 0, sizeof(am));
        for (unsigned i = 0; i < 4; ++i)
            carrier(2048 + i * 128, 64, 0);
        carrier(2048 + 4 * 128, 5, 0);
        carrier(2048 + 5 * 128, 64, 0);
        check_chunks(&d, "OOK spurious short pulse EOP", SAMPLES, 2, PULSE_DATA_OOK);

        memset(am, 0, sizeof(am));
        carrier(2048, 4096, 1);
        static result_t partial;
        partial = (result_t){0};
        pulse_detect_reset(d.ook);
        pulse_detect_fsk_init(&d.fsk);
        process(&d, 0, 5000, &partial);
        CHECK(partial.count == 0);
        pulse_detect_reset(d.ook);
        pulse_detect_fsk_init(&d.fsk);
        process(&d, 0, 0, &partial);
        CHECK(partial.count == 0); // Retuning discards a partially received carrier.
    }
    pulse_detect_free(d.ook);
    puts("Pulse detector streaming tests passed");
    return 0;
}
