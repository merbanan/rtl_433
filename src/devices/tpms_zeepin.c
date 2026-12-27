/** @file
    Zeepin C240 TPMS.
    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Zeepin C240 TPMS.

OOK PCM with 54 us per bit, Manchester coded, on 433.92 MHz. The sensor sends a
long wake up signal and then the same message 2 times. The second one starts
with a long pulse and is the one decoded here. After 16 zero bits it has:

    KK KK TT II II II PP KK

- K: 8 bit key, the same in all 3 places
- T: 8 bit temperature in C, offset 50, minus the key
- I: 24 bit ID, the bytes are plus, minus and plus the key
- P: 8 bit pressure, minus the key

The same readings always give the same key, so it is probably a checksum of the
data, but the algorithm is not known. The 3 copies of the key are compared.

The pressure scale is not known, 0 is 0 bar and 6 to 7 is 0.1 bar.

See issue #856, the samples are by enavarro222.
*/

static int tpms_zeepin_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The end of the long pulse and the 16 zero bits
    uint8_t const preamble[] = {0xff, 0xff, 0xaa, 0xaa, 0xaa, 0xaa};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8);
    if (pos >= bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_EARLY;
    }
    pos += sizeof(preamble) * 8;

    uint8_t packet[8] = {0};
    unsigned packet_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, packet, &packet_len, 8 * 8);
    if (packet_len < 8 * 8) {
        return DECODE_ABORT_LENGTH;
    }
    uint8_t *b = packet;

    uint8_t key = b[0];
    if (b[1] != key || b[7] != key) {
        return DECODE_FAIL_MIC;
    }

    int temp_c   = ((b[2] + key) & 0xff) - 50;
    unsigned id  = (((b[3] - key) & 0xff) << 16) | (((b[4] + key) & 0xff) << 8) | ((b[5] - key) & 0xff);
    int pressure = (b[6] + key) & 0xff;

    // The wake up signal has only zero bits
    if (id == 0) {
        return DECODE_FAIL_SANITY;
    }

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%06x", id);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",             NULL,         "Zeepin-C240");
    data_str(data, "type",             "",             NULL,         "TPMS");
    data_str(data, "id",               "",             NULL,         id_str);
    data_int(data, "pressure_raw",     "Pressure raw", NULL,         pressure);
    data_dbl(data, "temperature_C",    "Temperature",  "%.0f C",     (float)temp_c);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "pressure_raw",
        "temperature_C",
        NULL,
};

r_device const tpms_zeepin = {
        .name        = "Zeepin C240 TPMS",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 54,
        .long_width  = 54,
        .reset_limit = 1000,
        .decode_fn   = &tpms_zeepin_decode,
        .fields      = output_fields,
};
