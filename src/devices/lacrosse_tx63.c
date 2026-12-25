/** @file
    La Crosse TX63U-IT wind sensor.

    Copyright (C) 2026 Kim Bloxsom

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
La Crosse TX63U-IT solar wind sensor, FCC ID OMO-M-12.

The signal at 924 MHz is differential BPSK with 36 kBaud, the same phase as the
last bit is a 1 and an inverted phase is a 0. The preamble is about 100 zero bits.

The message is an HDLC frame, 0x7e flags around the data, LSB first bytes and a
stuffed 0 bit after five 1 bits:

    3C C0 DW WW EG GG ?? CC CC

- D: 4 bit wind direction, in steps of 22.5 degrees
- W: 12 bit average wind speed, scale 10, m/s
- E: 4 bit gust direction, in steps of 22.5 degrees
- G: 12 bit gust speed, scale 10, m/s
- ?: unknown, values 0x38 and 0x3c to 0x3e seen
- C: 16 bit CRC-16/X-25, least significant byte first

No sensor ID is known, 3C C0 is the same in all recordings.
*/

static int lacrosse_tx63_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    // The flag without the first 0 bit and the first data byte
    uint8_t const start[] = {0xfc, 0x78};
    uint8_t const flag[]  = {0x7e};
    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, start, 15) + 7;
    if (pos + 72 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }
    unsigned end = bitbuffer_search(bitbuffer, 0, pos, flag, 8);

    // Remove the stuffed bits
    uint8_t b[9]   = {0};
    unsigned bits  = 0;
    unsigned ones  = 0;
    for (; pos < end && bits < 72; ++pos) {
        int bit = bitrow_get_bit(bitbuffer->bb[0], pos);
        if (ones == 5) {
            ones = 0;
            continue;
        }
        ones = bit ? ones + 1 : 0;
        b[bits / 8] |= bit << (bits % 8);
        bits++;
    }
    if (bits != 72 || end - pos > 1) {
        return DECODE_ABORT_LENGTH;
    }
    if (b[0] != 0x3c || b[1] != 0xc0) {
        return DECODE_FAIL_SANITY;
    }
    if ((crc16lsb(b, 7, 0x8408, 0xffff) ^ 0xffff) != (b[8] << 8 | b[7])) {
        return DECODE_FAIL_MIC;
    }

    float wind_dir = (b[2] >> 4) * 22.5f;
    float wind_avg = ((b[2] & 0x0f) << 8 | b[3]) * 0.1f;
    float gust_dir = (b[4] >> 4) * 22.5f;
    float wind_max = ((b[4] & 0x0f) << 8 | b[5]) * 0.1f;

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",                 DATA_STRING, "LaCrosse-TX63UIT",
            "wind_avg_m_s",     "Wind speed",       DATA_FORMAT, "%.1f m/s", DATA_DOUBLE, wind_avg,
            "wind_max_m_s",     "Wind gust",        DATA_FORMAT, "%.1f m/s", DATA_DOUBLE, wind_max,
            "wind_dir_deg",     "Wind direction",   DATA_FORMAT, "%.1f", DATA_DOUBLE, wind_dir,
            "wind_max_dir_deg", "Gust direction",   DATA_FORMAT, "%.1f", DATA_DOUBLE, gust_dir,
            "mic",              "Integrity",        DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "wind_avg_m_s",
        "wind_max_m_s",
        "wind_dir_deg",
        "wind_max_dir_deg",
        "mic",
        NULL,
};

r_device const lacrosse_tx63 = {
        .name        = "LaCrosse TX63U-IT wind sensor (-f 924M)",
        .modulation  = PSK_PULSE_DBPSK,
        .short_width = 27.78,
        .long_width  = 27.78,
        .reset_limit = 1200, // the data has up to 35 zero bits
        .decode_fn   = &lacrosse_tx63_decode,
        .fields      = output_fields,
};
