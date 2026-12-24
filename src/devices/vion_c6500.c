/** @file
    Vion C6500 wind sensor decoder.

    Copyright (C) 2026 crazymikefra

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Vion C6500 wind sensor.

Cup anemometer and wind vane of the Vion C6500 weather station, see issue #3736.
Transmits on 434.2 MHz every 14.4 seconds. The console shows the instant, gust,
and average wind, all three are sent in every message.

A message is a short preamble row, then a row of 82 bits, and a repeat with 81 bits.

Data layout, bytes are sent LSB first:

    Byte Position   0  1  2  3  4  5  6  7  8  9
    Sample          95 1c 0c 22 0d a9 4a 2e 08 15
                    II II AA GG WW aa gg ww FF CC

- I: {16} ID
- A: {8} average wind speed, 0.5 km/h
- G: {8} gust wind speed, 0.5 km/h
- W: {8} instant wind speed, 0.5 km/h
- a: {8} average wind direction in degrees, low 8 bits
- g: {8} gust wind direction in degrees, low 8 bits
- w: {8} instant wind direction in degrees, low 8 bits
- F: {8} flags, 0x40, 0x20, 0x10: high bit of the instant, gust, average direction,
     the other bits are always 0x08
- C: {5} checksum, sum of bytes 0 to 8, in the low 5 bits

The sample is {82}a9383044b095527410a88 as received.
*/
static int vion_c6500_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    /* Both copies need to match, up to the end of the checksum */
    int row = bitbuffer_find_repeated_prefix(bitbuffer, 2, 77);
    if (row < 0) {
        return DECODE_ABORT_EARLY;
    }
    if (bitbuffer->bits_per_row[row] < 81 || bitbuffer->bits_per_row[row] > 82) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t b[10];
    bitbuffer_extract_bytes(bitbuffer, row, 0, b, 10 * 8);
    /* Reflect bits in each byte */
    reflect_bytes(b, 10);

    /* Sanity check: FLAGS byte */
    if ((b[8] & 0x8f) != 0x08) {
        return DECODE_FAIL_SANITY;
    }

    /* Checksum: lower 5 bits of sum of first 9 bytes */
    uint8_t sum = 0;
    for (int i = 0; i < 9; i++) {
        sum += b[i];
    }
    if ((sum & 0x1f) != (b[9] & 0x1f)) {
        return DECODE_FAIL_MIC;
    }

    /* Extract fields */
    uint16_t id = (b[0] << 8) | b[1];
    double wind_avg_km_h = b[2] / 2.0;
    double wind_max_km_h = b[3] / 2.0;
    double wind_spd_km_h = b[4] / 2.0;

    uint16_t dir_avg = b[5];
    uint16_t dir_gust = b[6];
    uint16_t dir_spd = b[7];
    if (b[8] & 0x40) {
        dir_spd += 256;
    }
    if (b[8] & 0x20) {
        dir_gust += 256;
    }
    if (b[8] & 0x10) {
        dir_avg += 256;
    }

    if (dir_avg > 359 || dir_gust > 359 || dir_spd > 359) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",                  DATA_STRING, "Vion-C6500",
            "id",               "",                  DATA_FORMAT, "%04x", DATA_INT, id,
            "wind_avg_km_h",    "Wind Average",      DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_avg_km_h,
            "wind_avg_dir_deg", "Average Direction", DATA_INT, dir_avg,
            "wind_max_km_h",    "Wind Gust",         DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_max_km_h,
            "wind_max_dir_deg", "Gust Direction",    DATA_INT, dir_gust,
            "wind_spd_km_h",    "Wind Speed",        DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_spd_km_h,
            "wind_dir_deg",     "Wind Direction",    DATA_INT, dir_spd,
            "mic",              "Integrity",         DATA_STRING, "CHECKSUM",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "wind_avg_km_h",
        "wind_avg_dir_deg",
        "wind_max_km_h",
        "wind_max_dir_deg",
        "wind_spd_km_h",
        "wind_dir_deg",
        "mic",
        NULL,
};

r_device const vion_c6500 = {
        .name        = "Vion C6500 wind sensor",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 142,
        .long_width  = 278,
        .sync_width  = 414,
        .gap_limit   = 600,
        .reset_limit = 1000,
        .tolerance   = 60,
        .decode_fn   = &vion_c6500_decode,
        .fields      = output_fields,
};
