/** @file
    Vion C6500 wind sensor decoder.

    Copyright (C) 2026 crazymikefra

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"
#include "bit_util.h"

/**
 * Vion C6500 wind sensor.
 *
 * Decoder for Vion C6500 anemometer.
 *
 * Format (one line):
 *   ID:16h AVG:8d GUST:8d WIND:8d AVG_DIR:8d GUST_DIR:8d DIR:8d FLAGS:8b CHK:8h ?:2b
 *
 * Example frame (82 bits): a9383044b095527410a88
 */

static int vion_c6500_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    /* Find a row with exactly 82 bits */
    int row = -1;
    for (int i = 0; i < bitbuffer->num_rows; i++) {
        if (bitbuffer->bits_per_row[i] == 82) {
            row = i;
            break;
        }
    }
    if (row == -1) {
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
    if (b[8] & 0x40) dir_spd += 256;
    if (b[8] & 0x20) dir_gust += 256;
    if (b[8] & 0x10) dir_avg += 256;

    if (dir_avg > 359 || dir_gust > 359 || dir_spd > 359) {
        return DECODE_FAIL_SANITY;
    }

    data_t *data = data_make(
        "model", "", DATA_STRING, "Vion-C6500",
        "id", "", DATA_FORMAT, "%04x", DATA_INT, id,
        "wind_avg_km_h", "", DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_avg_km_h,
        "wind_avg_dir_deg", "", DATA_INT, dir_avg,
        "wind_max_km_h", "", DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_max_km_h,
        "wind_max_dir_deg", "", DATA_INT, dir_gust,
        "wind_spd_km_h", "", DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_spd_km_h,
        "wind_dir_deg", "", DATA_INT, dir_spd,
        "mic", "", DATA_STRING, "CHECKSUM",
        NULL);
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
    NULL
};

r_device const vion_c6500 = {
    .name = "Vion C6500 wind sensor",
    .modulation = OOK_PULSE_PWM,
    .short_width = 142,
    .long_width = 278,
    .sync_width = 414,
    .gap_limit = 600,
    .reset_limit = 1000,
    .tolerance = 60,
    .decode_fn = vion_c6500_decode,
    .fields = output_fields,
};
