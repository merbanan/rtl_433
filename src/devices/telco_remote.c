/** @file
    Telco TELEVR-LIGHTGS awning remote.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Telco TELEVR-LIGHTGS awning remote, also TELEVR-LED.

OOK PCM with 397 us per half bit, Manchester coded, on 433.92 MHz. A button
press sends a long preamble and then 3 times a start bit (1) and 64 bits:

    ZZZZ BB II II II NN KK

- Z: 16 bit unknown, 0x0001 in all samples
- B: 8 bit button: 0x80 open, 0x40 stop, 0x20 close, 0x60 light
- I: 24 bit ID
- N: 8 bit counter, 1 higher for each button press
- K: CRC-8, poly 0x07, init 0, of all bytes before it

All bytes before the counter are XORed with the CRC. The light button has the
button and counter XORed with 0xa0 for every second button press.

See issue #3652.
*/

static int telco_remote_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The start bit and 64 bits, the row ends with the last pulse
    int row = bitbuffer_find_repeated_row(bitbuffer, 2, 65 * 2 - 1);
    if (row < 0) {
        return DECODE_ABORT_EARLY;
    }
    if (bitbuffer->bits_per_row[row] > 65 * 2 + 10) {
        return DECODE_ABORT_LENGTH;
    }

    // Start bit
    if ((bitbuffer->bb[row][0] & 0xc0) != 0x80) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t msg[8] = {0};
    unsigned msg_len = 0;
    bitbuffer_manchester_decode(bitbuffer, row, 2, msg, &msg_len, 64);
    if (msg_len != 64) {
        return DECODE_FAIL_SANITY;
    }
    bitrow_invert(msg, msg_len);
    uint8_t *b = msg;

    uint8_t crc = b[7];
    for (int i = 0; i < 6; ++i) {
        b[i] ^= crc;
    }
    if (crc8(b, 7, 0x07, 0x00) != crc) {
        return DECODE_FAIL_MIC;
    }

    // Every second message of the light button
    if (b[2] == 0xc0) {
        b[2] ^= 0xa0;
        b[6] ^= 0xa0;
    }

    int button  = b[2];
    unsigned id = (b[3] << 16) | (b[4] << 8) | b[5];

    // Reject all zero data
    if (id == 0) {
        return DECODE_FAIL_SANITY;
    }

    char const *button_str = button == 0x80 ? "Open"
            : button == 0x40                ? "Stop"
            : button == 0x20                ? "Close"
            : button == 0x60                ? "Light"
                                            : "Unknown";

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%06x", id);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Telco-Remote");
    data_str(data, "id",           "",             NULL,         id_str);
    data_str(data, "button",       "Button",       NULL,         button_str);
    if (button_str[0] == 'U') {
        data_int(data, "button_code",  "Button code",  NULL,         button);
    }
    data_int(data, "counter",      "Counter",      NULL,         b[6]);
    data_str(data, "mic",          "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "button",
        "button_code",
        "counter",
        "mic",
        NULL,
};

r_device const telco_remote = {
        .name        = "Telco TELEVR-LIGHTGS awning remote",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 397,
        .long_width  = 397,
        .reset_limit = 9000,
        .gap_limit   = 3000,
        .decode_fn   = &telco_remote_decode,
        .fields      = output_fields,
};
