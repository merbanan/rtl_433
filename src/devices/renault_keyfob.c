/** @file
    Renault remote key fob.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Renault remote key fob, tested with a 2-button key of a Sandero Stepway.

433.92 MHz, FSK, Manchester zero bit coded, 52 us for each half bit.
Samples from https://github.com/merbanan/rtl_433_tests/pull/506

A button press sends a wake-up signal of 41 ms, the message three times and
two shorter messages with the types 28 and 2c, these are not decoded.

Data layout, after a preamble of 0 bits and a 1 bit:

    TT IIIIIIII BB RC CC EEEEEEEE XX

- T:  8 bit message type, 24
- I: 32 bit ID
- B:  8 bit button, 04 is lock, 08 is unlock
- R:  6 bit number of the message, 1 to 3
- C: 10 bit counter, one more for each button press
- E: 32 bit encrypted rolling code
- X:  8 bit XOR of all bytes before
*/
static int renault_keyfob_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // end of the preamble and the message type
    uint8_t const preamble[] = {0x00, 0x92, 0x00};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    unsigned bits = bitbuffer->bits_per_row[0];
    if (bits < 112 || bits > 136) {
        return DECODE_ABORT_LENGTH;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, 17) + 9;
    if (pos + 13 * 8 > bits) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[13];
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, 13 * 8);

    if (xor_bytes(b, 13)) {
        return DECODE_FAIL_MIC;
    }

    int button  = b[5];
    int repeat  = b[6] >> 2;
    int counter = (b[6] & 0x03) << 8 | b[7];
    if ((!b[1] && !b[2] && !b[3] && !b[4]) || !button || repeat < 1 || repeat > 3) {
        return DECODE_FAIL_SANITY;
    }

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%02x%02x%02x%02x", b[1], b[2], b[3], b[4]);
    char code_str[9];
    snprintf(code_str, sizeof(code_str), "%02x%02x%02x%02x", b[8], b[9], b[10], b[11]);

    /* clang-format off */
    data_t *data = data_make(
            "model",        "",             DATA_STRING, "Renault-Keyfob",
            "id",           "ID",           DATA_STRING, id_str,
            "button_code",  "Button code",  DATA_INT,    button,
            "button",       "Button",       DATA_COND,   button == 0x04, DATA_STRING, "Lock",
            "button",       "Button",       DATA_COND,   button == 0x08, DATA_STRING, "Unlock",
            "repeat",       "Repeat",       DATA_INT,    repeat,
            "counter",      "Counter",      DATA_INT,    counter,
            "encrypted",    "Encrypted",    DATA_STRING, code_str,
            "mic",          "Integrity",    DATA_STRING, "CHECKSUM",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "button_code",
        "button",
        "repeat",
        "counter",
        "encrypted",
        "mic",
        NULL,
};

r_device const renault_keyfob = {
        .name        = "Renault remote key fob",
        .modulation  = FSK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = 52,
        .long_width  = 0,
        .reset_limit = 150,
        .decode_fn   = &renault_keyfob_decode,
        .fields      = output_fields,
};
