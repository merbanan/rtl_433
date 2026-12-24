/** @file
    Lidl Auriol 4-LD6654 (IAN 452207) temperature/humidity/rain sensor.

    Copyright (C) 2026 Giovanni Harting <539@idlegandalf.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Lidl Auriol 4-LD6654 (IAN 452207) temperature/humidity/rain sensor.

The outdoor sensor of the Auriol "RC weather station with rain gauge",
made by digi-tech gmbh. It sends the message 7 times every 57 seconds.

Data layout:

    b1       81       05       f2       d0       09       e
    10110001 10000001 00000101 11110010 11010000 00001001 1110
    IIIIIIII B?CCTTTT TTTTTTTT FFFFHHHH HHHHRRRR RRRRRRRR RRRR

- I: 8 bit id, changes on battery replacement
- B: 1 bit battery, 1 = OK, assumed from the 4-LD5661, a low battery was not observed
- ?: 1 bit, always 0
- C: 2 bit channel, always 0 on the observed unit
- T: 12 bit temperature, signed, scaled by 10
- F: 4 bit separator, 0xf
- H: 8 bit humidity
- R: 16 bit rain counter, 1.16 mm per tip on the display, not reset by the display

There is no checksum, the message must repeat and the decoder is disabled by default.

Two related sensors use the same modulation and length:

- Auriol 4-LD5661 (auriol_4ld5661.c) has a longer rain counter and no humidity.
  Its messages have a humidity of 0 here and are rejected.
- Bresser 3CH V0 (bresser_3ch.c) has other flags and always 0 instead of the rain counter.
  Channel 1 can't be told apart from this sensor with a rain counter of 0.
*/
static int auriol_4ld6654_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int row = bitbuffer_find_repeated_row(bitbuffer, 3, 52);
    if (row < 0 || bitbuffer->bits_per_row[row] != 52) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t *b = bitbuffer->bb[row];

    // Separator and the bit that is always 0
    if ((b[3] & 0xf0) != 0xf0 || (b[1] & 0x40) != 0) {
        return DECODE_ABORT_EARLY;
    }

    int id      = b[0];
    int batt_ok = b[1] >> 7;
    int channel = (b[1] & 0x30) >> 4;

    int temp_raw = (int16_t)(((b[1] & 0x0f) << 12) | (b[2] << 4)); // uses sign extend
    float temp_c = (temp_raw >> 4) * 0.1f;

    int humidity = ((b[3] & 0x0f) << 4) | (b[4] >> 4);

    int rain_raw = ((b[4] & 0x0f) << 12) | (b[5] << 4) | (b[6] >> 4);

    // A humidity of 0 is a message from a 4-LD5661
    if (humidity < 1 || humidity > 100 || temp_c < -40.0f || temp_c > 70.0f) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",             DATA_STRING, "Auriol-4LD6654",
            "id",               "ID",           DATA_FORMAT, "%02x", DATA_INT, id,
            "channel",          "Channel",      DATA_INT,    channel,
            "battery_ok",       "Battery OK",   DATA_INT,    batt_ok,
            "temperature_C",    "Temperature",  DATA_FORMAT, "%.1f C", DATA_DOUBLE, temp_c,
            "humidity",         "Humidity",     DATA_FORMAT, "%u %%", DATA_INT, humidity,
            "rain_mm",          "Rain",         DATA_FORMAT, "%.1f mm", DATA_DOUBLE, rain_raw * 1.16,
            "rain",             "Rain tips",    DATA_INT,    rain_raw,
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "channel",
        "battery_ok",
        "temperature_C",
        "humidity",
        "rain_mm",
        "rain",
        NULL,
};

r_device const auriol_4ld6654 = {
        .name        = "Auriol 4-LD6654 temperature/humidity/rain sensor",
        .modulation  = OOK_PULSE_PPM,
        .short_width = 1000,
        .long_width  = 2000,
        .sync_width  = 2500,
        .gap_limit   = 2500,
        .reset_limit = 4000,
        .decode_fn   = &auriol_4ld6654_decode,
        .disabled    = 1, // no sync-word, no fix id, no checksum
        .fields      = output_fields,
};
