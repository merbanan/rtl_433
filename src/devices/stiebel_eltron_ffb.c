/** @file
    Stiebel Eltron FFB remote control for instantaneous water heaters.

    Copyright (C) 2026 Dirk Eibach <dirk@zeromips.org>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/** @fn int stiebel_eltron_ffb_decode(r_device *decoder, bitbuffer_t *bitbuffer)
Stiebel Eltron FFB remote control for instantaneous water heaters (433.92 MHz).

OOK, Manchester coded, half-bit about 980 us (off-on is 1, on-off is 0).
A transmission is a 10.8 ms pulse, an 8.8 ms gap, then 3 identical frames
separated by gaps of 8.8 ms (plus the last half-bit if that is low).

A frame is one start bit (0) and 6 bytes, each sent LSB first:

    VV VV II II II CC

- V: 16 bit temperature setpoint in C, big-endian, scaled by 10
- I: 24 bit ID of the remote, which the heater has to learn once
- C: CRC-8 of the 5 bytes before, poly 0x49, init 0x00

The remote offers 30 C to 60 C in steps of 0.5 C, but only 30 C to 40 C was
recorded. The upper bits of V could be flags.
*/
static int stiebel_eltron_ffb_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int result = DECODE_ABORT_LENGTH;

    for (int row = 0; row < bitbuffer->num_rows; ++row) {
        // 98 half-bits, then up to 12 filler zeros from the gap
        unsigned len = bitbuffer->bits_per_row[row];
        if (len < 98 || len > 112)
            continue;

        bitbuffer_t frame = {0};
        bitbuffer_manchester_decode(bitbuffer, row, 0, &frame, 49);
        if (frame.bits_per_row[0] != 49 || (frame.bb[0][0] & 0x80)) {
            result = DECODE_ABORT_EARLY;
            continue;
        }

        uint8_t b[6];
        bitbuffer_extract_bytes(&frame, 0, 1, b, 48);
        reflect_bytes(b, 6);

        // an all-zero frame would pass the CRC
        if (!b[0] && !b[1] && !b[2] && !b[3] && !b[4]) {
            result = DECODE_FAIL_SANITY;
            continue;
        }
        if (crc8(b, 6, 0x49, 0x00)) {
            result = DECODE_FAIL_MIC;
            continue;
        }

        int value_raw = (b[0] << 8) | b[1];
        char id_str[7];
        snprintf(id_str, sizeof(id_str), "%02x%02x%02x", b[2], b[3], b[4]);

        /* clang-format off */
        data_t *data = data_new();
        data_str(data, "model",      "",          NULL,     "StiebelEltron-FFB");
        data_str(data, "id",         "",          NULL,     id_str);
        data_dbl(data, "setpoint_C", "Setpoint",  "%.1f C", value_raw * 0.1);
        data_str(data, "mic",        "Integrity", NULL,     "CRC");
        /* clang-format on */

        decoder_output_data(decoder, data);
        return 1; // the other rows are repeats
    }

    return result;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "setpoint_C",
        "mic",
        NULL,
};

r_device const stiebel_eltron_ffb = {
        .name        = "Stiebel Eltron FFB water heater remote control",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 980,
        .long_width  = 980,
        .gap_limit   = 5000,
        .reset_limit = 12000,
        .decode_fn   = &stiebel_eltron_ffb_decode,
        .fields      = output_fields,
};
