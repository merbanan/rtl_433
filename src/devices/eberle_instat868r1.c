/** @file
    Eberle Instat 868r1 floor heating thermostat remote (FSK, differential Manchester).

    Copyright (C) 2026 Benjamin Larsson
    Modifications (C) 2026 dottoreD

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Eberle Instat 868r1 floor heating thermostat remote (FSK, differential Manchester).

Transmitter for a receiver that controls floor heating, see issue #1951.
Tested with analog VN0402 and digital Rev2.6 and Rev2.8 devices.

FSK_PCM with a 360 us bit width. Each message is sent 3 times and has 82 bits:
a 30 bit preamble 0x000fe030, then 52 bits of differential Manchester coded data.
The start of the preamble is often damaged, so only the last 18 bits are used.

The data is a start bit and 6 nibbles, inverted and LSB first:

    III A N C

- I: 12 bit ID, least significant nibble first, new for each learning,
     shown on the display of the digital thermostats
- A:  4 bit action: 8, a = Learn, 9 = Reset, 1, 5, 7 = On, 0, 4 = Off
- N:  4 bit counter, increased for each message, always 1 for Learn
- C:  4 bit checksum, the sum of all 6 nibbles is 0xf

A reset sends the actions 9, 0, 7, 0, 7, 0, 7, 0, 0.
*/
static int eberle_instat868r1_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble_pattern[] = {0xfe, 0x03, 0x00}; // 18 bits

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble_pattern, 18) + 18;
    if (pos + 50 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t decoded[4] = {0};
    unsigned decoded_len = 0;
    bitbuffer_differential_manchester_decode(bitbuffer, 0, pos, decoded, &decoded_len, 25);
    if (decoded_len != 25) {
        return DECODE_FAIL_SANITY;
    }

    uint8_t b[3];
    bitrow_invert(decoded, decoded_len);
    bitrow_extract_bytes(decoded, decoded_len, 1, b, 24);
    reflect_nibbles(b, 3);

    if ((add_nibbles(b, 3) & 0xf) != 0xf) {
        return DECODE_FAIL_MIC;
    }

    int id      = ((b[1] & 0xf0) << 4) | ((b[0] & 0x0f) << 4) | (b[0] >> 4);
    int action  = b[1] & 0x0f;
    int counter = b[2] >> 4;

    char const *command = "Unknown";
    if (action == 0x8 || action == 0xa) {
        command = "Learn";
    }
    else if (action == 0x9) {
        command = "Reset";
    }
    else if (action == 0x1 || action == 0x5 || action == 0x7) {
        command = "On";
    }
    else if (action == 0x0 || action == 0x4) {
        command = "Off";
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Eberle-Instat868r1");
    data_int(data, "id",           "",             "%03x",       id);
    data_str(data, "command",      "Command",      NULL,         command);
    data_int(data, "action_code",  "Action Code",  "%01x",       action);
    data_int(data, "counter",      "Counter",      NULL,         counter);
    data_str(data, "mic",          "Integrity",    NULL,         "CHECKSUM");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "command",
        "action_code",
        "counter",
        "mic",
        NULL,
};

r_device const eberle_instat868r1 = {
        .name        = "Eberle Instat 868r1 floor heating thermostat remote",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 360,
        .long_width  = 360,
        .reset_limit = 8000,
        .decode_fn   = &eberle_instat868r1_decode,
        .fields      = output_fields,
};
