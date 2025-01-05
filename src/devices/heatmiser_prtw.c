/** @file
    Heatmiser PRT-W wireless thermostat.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Heatmiser PRT-W wireless thermostat, for underfloor heating or radiators.

The thermostat sends on 869.01 MHz to a UH1-W or RC1-W receiver.

FSK PCM with 208 us per bit. The message has a preamble of 0xaa bytes, the
sync word 0x2dd4 and then:

    C9 RR SZ 02 64 CCCC 38

- C9: 8 bit, always the same
- R: 8 bit receiver address
- S: 4 bit state, 3 = on, 2 = off
- Z: 4 bit zone number
- 02 64: 16 bit, always the same in the samples
- C: 16 bit CRC-16/MODBUS of the 5 bytes before, low byte first
- 38: trailer, not in the CRC

The analysis and the samples are by mcginnly.
*/

static int heatmiser_prtw_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble[] = {0xaa, 0xaa, 0x2d, 0xd4, 0xc9};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8);
    pos += 32; // keep the 0xc9, it is in the CRC
    if (pos + 7 * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t b[7];
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, sizeof(b) * 8);

    // The CRC includes the received CRC bytes, so the result is 0
    if (crc16lsb(b, 7, 0xa001, 0xffff)) {
        return DECODE_FAIL_MIC;
    }

    int state = b[2] >> 4;
    if (state != 2 && state != 3) {
        decoder_logf(decoder, 1, __func__, "Unknown state %d", state);
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Heatmiser-PRTW");
    data_int(data, "id",           "Receiver",     "%02x",       b[1]);
    data_int(data, "zone",         "Zone",         NULL,         b[2] & 0x0f);
    data_str(data, "heating",      "Heating",      NULL,         state == 3 ? "ON" : "OFF");
    data_str(data, "mic",          "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "zone",
        "heating",
        "mic",
        NULL,
};

r_device const heatmiser_prtw = {
        .name        = "Heatmiser PRT-W thermostat (-f 869M)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 208,
        .long_width  = 208,
        .reset_limit = 5000,
        .decode_fn   = &heatmiser_prtw_decode,
        .fields      = output_fields,
};
