/** @file
    Generic temperature sensor 1.

    Copyright (C) 2015 Alexandre Coffignal

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/
/**
Generic temperature sensor 1.

10 24 bits frames:

    IIIIIIII BBTTTTTT TTTTTTTT

- I: 8 bit ID
- B: 2 bit? Battery ?
- T: 12 bit Temp

There is no integrity check, so 3 identical frames are required.
*/

#include "decoder.h"

static int generic_temperature_sensor_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    int i, device, battery, temp_raw;
    float temp_f;

    for (i = 1; i < 10; i++) {
        if (bitbuffer->bits_per_row[i] != 24) {
            /*10 24 bits frame*/
            return DECODE_ABORT_LENGTH;
        }
    }

    int row = bitbuffer_find_repeated_row(bitbuffer, 3, 24);
    if (row < 0 || bitbuffer->bits_per_row[row] != 24) {
        return DECODE_ABORT_EARLY;
    }
    uint8_t *b = bitbuffer->bb[row];

    // reduce false positives
    if ((b[0] == 0 && b[1] == 0 && b[2] == 0)
            || (b[0] == 0xff && b[1] == 0xff && b[2] == 0xff)) {
        return DECODE_ABORT_EARLY;
    }

    device  = (b[0]);
    battery = (b[1] & 0xC0) >> 6;
    temp_raw = (int16_t)(((b[1] & 0x3f) << 10) | (b[2] << 2));
    temp_f  = (temp_raw >> 4) * 0.1f;

    // there is no checksum, reject implausible temperatures
    if (temp_f < -50.0f || temp_f > 80.0f) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Generic-Temperature");
    data_int(data, "id",               "Id",           NULL,         device);
    data_int(data, "battery_ok",       "Battery?",     NULL,         battery);
    data_dbl(data, "temperature_C",    "Temperature",  "%.2f C",     temp_f);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "temperature_C",
        NULL,
};

r_device const generic_temperature_sensor = {
        .name        = "Generic temperature sensor 1",
        .modulation  = OOK_PULSE_PPM,
        .short_width = 2000,
        .long_width  = 4000,
        .gap_limit   = 4800,
        .reset_limit = 10000,
        .decode_fn   = &generic_temperature_sensor_callback,
        .fields      = output_fields,
};
