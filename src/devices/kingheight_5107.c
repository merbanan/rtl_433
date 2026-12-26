/** @file
    King Height 5107WIFI weather station.

    Copyright (C) 2026 Benjamin Larsson

    Based on protocol analysis by \@ProfBoc75 and \@ptopollaj

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
King Height 5107WIFI weather station.

- Xiamen King Height Electronic Co., Ltd., FCC ID 2BK8Q-5107WIFI
- Outdoor sensor with temperature, humidity, wind, and rain
- Issue #3789

The sensor sends every 67 s at 868.34 MHz, FSK with inverted PWM, 240 us and
600 us pulses. A transmission has 8 repeats, each after 3 sync pulses, which
differ only in the repeat counter and the checksum.

Data layout, 17 bytes, mostly followed by 2 more bits:

    F0 5N II II II ?T TT HH WW WG GG DR RR 00 00 XX YY

- N: {4} repeat counter, 0 to 7
- I: {24} sensor ID, seen on one sensor only (033f0a)
- ?: {4} always 7, unknown
- T: {12} temperature, scale 10, two's complement is assumed
- H: {8} humidity in %
- W: {12} average wind speed, 0.1 m/s
- G: {12} wind gust speed, 0.1 m/s
- D: {4} wind direction, 22.5 degree steps, 0 is north
- R: {12} rain counter, 0.35 mm per count
- X: {8} checksum, x ^ (x << 1) ^ (x << 7) ^ 0x2d with x the XOR of the 15 bytes before
- Y: {8} inverted checksum

A repeat can have an extra leading bit.

The UV index on the console comes from the internet, not from the sensor.
*/
static int kingheight_5107_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const sync[] = {0xf0, 0x50}; // 12 bits and the 0 above the counter

    bitbuffer_invert(bitbuffer);

    uint8_t b[17];
    uint8_t prev[17] = {0};
    int ret   = DECODE_ABORT_EARLY;
    int found = 0;

    // The counter makes all repeats different, so bitbuffer_find_repeated_row() can't be used.
    // The checksum misses equal bit errors in two bytes, so two repeats need to have the same data.
    for (int row = 0; row < bitbuffer->num_rows && !found; ++row) {
        if (bitbuffer->bits_per_row[row] < 136) {
            continue; // sync pulses
        }
        unsigned pos = bitbuffer_search(bitbuffer, row, 0, sync, 13);
        if (pos + 136 > bitbuffer->bits_per_row[row]) {
            continue;
        }
        bitbuffer_extract_bytes(bitbuffer, row, pos, b, 136);

        int x   = xor_bytes(b, 15);
        int chk = ((x ^ (x << 1) ^ (x << 7)) & 0xff) ^ 0x2d;
        if (b[15] != chk || b[16] != (chk ^ 0xff)) {
            decoder_log(decoder, 1, __func__, "Checksum error");
            ret = DECODE_FAIL_MIC;
            continue;
        }

        b[1] &= 0xf8; // remove the counter
        found = !memcmp(b, prev, 15);
        memcpy(prev, b, sizeof(prev));
    }
    if (!found) {
        return ret;
    }

    int id         = (b[2] << 16) | (b[3] << 8) | b[4];
    int temp_raw   = (int16_t)(((b[5] & 0x0f) << 12) | (b[6] << 4)); // uses sign-extend
    float temp_c   = (temp_raw >> 4) * 0.1f;
    int humidity   = b[7];
    float wind_avg = ((b[8] << 4) | (b[9] >> 4)) * 0.1f;
    float wind_max = (((b[9] & 0x0f) << 8) | b[10]) * 0.1f;
    float wind_dir = (b[11] >> 4) * 22.5f;
    float rain_mm  = (((b[11] & 0x0f) << 8) | b[12]) * 0.35f;

    if (humidity > 100) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",                 DATA_STRING, "KingHeight-5107",
            "id",               "",                 DATA_FORMAT, "%06x",     DATA_INT,    id,
            "temperature_C",    "Temperature",      DATA_FORMAT, "%.1f C",   DATA_DOUBLE, temp_c,
            "humidity",         "Humidity",         DATA_FORMAT, "%d %%",    DATA_INT,    humidity,
            "wind_avg_m_s",     "Wind avg speed",   DATA_FORMAT, "%.1f m/s", DATA_DOUBLE, wind_avg,
            "wind_max_m_s",     "Wind max speed",   DATA_FORMAT, "%.1f m/s", DATA_DOUBLE, wind_max,
            "wind_dir_deg",     "Wind direction",   DATA_FORMAT, "%.1f",     DATA_DOUBLE, wind_dir,
            "rain_mm",          "Total rain",       DATA_FORMAT, "%.2f mm",  DATA_DOUBLE, rain_mm,
            "mic",              "Integrity",        DATA_STRING, "CHECKSUM",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "temperature_C",
        "humidity",
        "wind_avg_m_s",
        "wind_max_m_s",
        "wind_dir_deg",
        "rain_mm",
        "mic",
        NULL,
};

r_device const kingheight_5107 = {
        .name        = "King Height 5107WIFI weather station",
        .modulation  = FSK_PULSE_PWM,
        .short_width = 240,
        .long_width  = 600,
        .gap_limit   = 800,
        .reset_limit = 2400,
        .decode_fn   = &kingheight_5107_decode,
        .fields      = output_fields,
};
