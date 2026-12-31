/** @file
    Pulse data functions.

    Copyright (C) 2015 Tommy Vestermark
    Copyright (C) 2022 Christian W. Zuckschwerdt <zany@triq.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "pulse_data.h"
#include "rfraw.h"
#include "r_util.h"
#include "logger.h"
#include "fatal.h"
#include "c_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void pulse_data_clear(pulse_data_t *data)
{
    *data = (pulse_data_t const){0};
}

void pulse_data_shift(pulse_data_t *data)
{
    int offs = PD_MAX_PULSES / 2; // shift out half the data
    memmove(data->pulse, &data->pulse[offs], (PD_MAX_PULSES - offs) * sizeof(*data->pulse));
    memmove(data->gap, &data->gap[offs], (PD_MAX_PULSES - offs) * sizeof(*data->gap));
    data->num_pulses -= offs;
    data->offset += offs;
}

void pulse_data_print(pulse_data_t const *data)
{
    fprintf(stderr, "Pulse data: %u pulses\n", data->num_pulses);
    for (unsigned n = 0; n < data->num_pulses; ++n) {
        fprintf(stderr, "[%3u] Pulse: %4d, Gap: %4d, Period: %4d\n", n, data->pulse[n], data->gap[n], data->pulse[n] + data->gap[n]);
    }
}

/// Set and clear bits for a range, only the part inside of the buffer is changed.
static void bounded_change_bits(uint8_t *buf, uint8_t set, uint8_t clear, int64_t size, int64_t offset, int64_t len)
{
    int64_t const end = MIN(offset + len, size);
    for (int64_t i = MAX(offset, 0); i < end; ++i) {
        buf[i] = (buf[i] & ~clear) | set;
    }
}

void pulse_data_dump_raw(uint8_t *buf, unsigned len, uint64_t buf_offset, pulse_data_t const *data, uint8_t frame_bits, uint8_t bits)
{
    int64_t pos = data->offset - buf_offset;
    for (unsigned n = 0; n < data->num_pulses; ++n) {
        bounded_change_bits(buf, frame_bits | bits, 0, len, pos, data->pulse[n]);
        pos += data->pulse[n];
        bounded_change_bits(buf, frame_bits, bits, len, pos, data->gap[n]);
        pos += data->gap[n];
    }
}

static inline void chk_ret(int ret)
{
    if (ret < 0) {
        perror("File output error");
        exit(1);
    }
}

void pulse_data_print_vcd_header(FILE *file, uint32_t sample_rate)
{
    if (!file) {
        FATAL("Invalid stream in pulse_data_print_vcd_header()");
    }

    char time_str[LOCAL_TIME_BUFLEN];
    char *timescale;
    if (sample_rate <= 500000)
        timescale = "1 us";
    else
        timescale = "100 ns";
    chk_ret(fprintf(file, "$date %s $end\n", usecs_time_str(time_str, NULL, 0, 0)));
    chk_ret(fprintf(file, "$version rtl_433 0.1.0 $end\n"));
    chk_ret(fprintf(file, "$comment Acquisition at %s Hz $end\n", nice_freq(sample_rate)));
    chk_ret(fprintf(file, "$timescale %s $end\n", timescale));
    chk_ret(fprintf(file, "$scope module rtl_433 $end\n"));
    chk_ret(fprintf(file, "$var wire 1 / FRAME $end\n"));
    chk_ret(fprintf(file, "$var wire 1 ' AM $end\n"));
    chk_ret(fprintf(file, "$var wire 1 \" FM $end\n"));
    chk_ret(fprintf(file, "$var wire 1 c FM_classic $end\n"));
    chk_ret(fprintf(file, "$var wire 1 m FM_minmax $end\n"));
    chk_ret(fprintf(file, "$var wire 1 h FM_hysteresis $end\n"));
    chk_ret(fprintf(file, "$var wire 1 d FM_median $end\n"));
    chk_ret(fprintf(file, "$upscope $end\n"));
    chk_ret(fprintf(file, "$enddefinitions $end\n"));
    chk_ret(fprintf(file, "#0 0/ 0' 0\" 0c 0m 0h 0d\n"));
}

void pulse_data_print_vcd(FILE *file, pulse_data_t const *const data[], char const ch_ids[], unsigned num)
{
    unsigned edge[8] = {0}; // number of edges written for each channel
    uint64_t pos[8]  = {0}; // position of the next edge for each channel
    if (num > 8) {
        num = 8;
    }
    for (unsigned i = 0; i < num; ++i) {
        pos[i] = data[i]->offset;
    }

    int frame     = 0;
    uint64_t last = 0;
    float scale   = 0;
    for (;;) {
        // the times need to be in ascending order, find the channel with the next edge
        unsigned next = num;
        for (unsigned i = 0; i < num; ++i) {
            if (edge[i] < data[i]->num_pulses * 2 && (next == num || pos[i] < pos[next])) {
                next = i;
            }
        }
        if (next == num) {
            break;
        }
        pulse_data_t const *const d = data[next];
        if (d->sample_rate <= 500000)
            scale = 1000000 / d->sample_rate; // unit: 1 us
        else
            scale = 10000000 / d->sample_rate; // unit: 100 ns

        unsigned const n = edge[next] / 2;
        int const gap    = edge[next] % 2;
        chk_ret(fprintf(file, "#%.f %s%d%c\n", pos[next] * scale, frame ? "" : "1/ ", !gap, ch_ids[next]));
        pos[next] += gap ? d->gap[n] : d->pulse[n];
        edge[next] += 1;
        frame = 1;
        last  = pos[next] > last ? pos[next] : last;
    }
    if (frame)
        chk_ret(fprintf(file, "#%.f 0/\n", last * scale));
}

void pulse_data_load(FILE *file, struct timeval *now, pulse_data_t *data, uint32_t sample_rate)
{
    char s[1024];
    int i    = 0;
    int size = sizeof(data->pulse) / sizeof(*data->pulse);

    pulse_data_clear(data);
    data->sample_rate = sample_rate;
    double to_sample  = sample_rate / 1e6;
    // read line-by-line
    while (i < size && fgets(s, sizeof(s), file)) {
        // TODO: we should parse sample rate and timescale
        if (!strncmp(s, ";freq1", 6)) {
            data->freq1_hz = strtol(s + 6, NULL, 10);
        }
        if (!strncmp(s, ";freq2", 6)) {
            data->freq2_hz = strtol(s + 6, NULL, 10);
        }
        if (!strncmp(s, ";received ", 10)) {
            const char* tail = parse_time_str(s + 10, now);
            if (!tail) {
                print_logf(LOG_WARNING, __func__, "failed to parse received time `%s`", s + 10);
            }
        }
        if (*s == ';') {
            if (i) {
                break; // end or next header found
            }
            else {
                continue; // still reading a header
            }
        }
        if (rfraw_check(s)) {
            rfraw_parse(data, s);
            i = data->num_pulses;
            continue;
        }
        // parse two ints.
        char const *p = s;
        char *endptr;
        long mark = strtol(p, &endptr, 10);
        if (endptr == p) {
            continue;
        }
        long space = *endptr ? strtol(endptr + 1, NULL, 10) : 0;
        // fprintf(stderr, "read: mark %ld space %ld\n", mark, space);
        if (mark < 0 || space < 0) {
            print_logf(LOG_WARNING, __func__, "skipping invalid mark %ld space %ld line", mark, space);
            continue;
        }
        // Random upper bound for lengths, e.g. 100 us at 1 M.
        if (mark > 100000 || space > 100000) {
            print_logf(LOG_WARNING, __func__, "skipping too wide mark %ld space %ld line", mark, space);
            continue;
        }
        data->pulse[i] = (int)(to_sample * mark);
        data->gap[i++] = (int)(to_sample * space);
    }
    // fprintf(stderr, "read %d pulses\n", i);
    data->num_pulses = i;
}

void pulse_data_print_pulse_header(FILE *file)
{
    if (!file) {
        FATAL("Invalid stream in pulse_data_print_pulse_header()");
    }

    char time_str[LOCAL_TIME_BUFLEN];

    chk_ret(fprintf(file, ";pulse data\n"));
    chk_ret(fprintf(file, ";version 1\n"));
    chk_ret(fprintf(file, ";timescale 1us\n"));
    // chk_ret(fprintf(file, ";samplerate %u\n", data->sample_rate));
    chk_ret(fprintf(file, ";created %s\n", usecs_time_str(time_str, NULL, 1, 0)));
}

void pulse_data_dump(FILE *file, pulse_data_t const *data)
{
    if (!file) {
        FATAL("Invalid stream in pulse_data_dump()");
    }

    char time_str[LOCAL_TIME_BUFLEN];

    chk_ret(fprintf(file, ";received %s\n", usecs_time_str(time_str, NULL, 1, 0)));
    if (data->fsk_f2_est) {
        chk_ret(fprintf(file, ";fsk %u pulses\n", data->num_pulses));
        chk_ret(fprintf(file, ";freq1 %.0f\n", data->freq1_hz));
        chk_ret(fprintf(file, ";freq2 %.0f\n", data->freq2_hz));
    }
    else {
        chk_ret(fprintf(file, ";ook %u pulses\n", data->num_pulses));
        chk_ret(fprintf(file, ";freq1 %.0f\n", data->freq1_hz));
    }
    chk_ret(fprintf(file, ";centerfreq %.0f Hz\n", data->centerfreq_hz));
    chk_ret(fprintf(file, ";samplerate %u Hz\n", data->sample_rate));
    chk_ret(fprintf(file, ";sampledepth %u bits\n", data->depth_bits));
    chk_ret(fprintf(file, ";range %.1f dB\n", data->range_db));
    chk_ret(fprintf(file, ";rssi %.1f dB\n", data->rssi_db));
    chk_ret(fprintf(file, ";snr %.1f dB\n", data->snr_db));
    chk_ret(fprintf(file, ";noise %.1f dB\n", data->noise_db));

    double to_us = 1e6 / data->sample_rate;
    for (unsigned i = 0; i < data->num_pulses; ++i) {
        chk_ret(fprintf(file, "%.0f %.0f\n", data->pulse[i] * to_us, data->gap[i] * to_us));
    }
    chk_ret(fprintf(file, ";end\n"));
}

data_t *pulse_data_print_data(pulse_data_t const *pulse_data)
{
    int pulses[2 * PD_MAX_PULSES];
    double to_us = 1e6 / pulse_data->sample_rate;
    for (unsigned i = 0; i < pulse_data->num_pulses; ++i) {
        pulses[i * 2 + 0] = pulse_data->pulse[i] * to_us;
        pulses[i * 2 + 1] = pulse_data->gap[i] * to_us;
    }

    /* clang-format off */
    data_t * data = NULL;
    data = data_str(data, "mod",              "", NULL,         (pulse_data->fsk_f2_est) ? "FSK" : "OOK");
    data = data_int(data, "count",            "", NULL,         pulse_data->num_pulses);
    data = data_ary(data, "pulses",           "", NULL,         data_array(2 * pulse_data->num_pulses, DATA_INT, pulses));
    data = data_int(data, "freq1_Hz",         "", "%u Hz",      (unsigned)pulse_data->freq1_hz);
    if (pulse_data->fsk_f2_est) {
        data = data_int(data, "freq2_Hz",     "", "%u Hz",      (unsigned)pulse_data->freq2_hz);
    }
    data = data_int(data, "freq_Hz",          "", NULL,         (unsigned)pulse_data->centerfreq_hz);
    data = data_int(data, "rate_Hz",          "", NULL,         pulse_data->sample_rate);
    data = data_int(data, "depth_bits",       "", NULL,         pulse_data->depth_bits);
    data = data_dbl(data, "range_dB",         "", "%.1f dB",    pulse_data->range_db);
    data = data_dbl(data, "rssi_dB",          "", "%.1f dB",    pulse_data->rssi_db);
    data = data_dbl(data, "snr_dB",           "", "%.1f dB",    pulse_data->snr_db);
    data = data_dbl(data, "noise_dB",         "", "%.1f dB",    pulse_data->noise_db);
    /* clang-format on */

    return data;
}
