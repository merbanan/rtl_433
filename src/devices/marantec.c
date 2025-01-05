/** @file
    Marantec garage door remotes.

    Copyright (C) 2026 Cristi Libotean <eblis102@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Marantec garage door remote.

Fixed code remote, seen on 868.35 MHz and 433.92 MHz.
Tested at 868.35 MHz with -s 1024k, nothing was received with -s 250k.

Manchester coded with a half-bit time of 1000 us (500 bit/s), a 1 bit is low then high.
Each message is 49 bits, sent MSB first, and repeated after a 10 ms gap.
The low half of the first bit merges with the gap, so a message starts on the mid-bit
rising edge of the first bit, which is always 1. A trailing low half also merges with
the gap, a message ending in 00 is then sliced as 48 bits.

Data layout:

    1 KKKKKKKK SSSSSSSSSSSSSSSSSSSS BBBB XXXXXXXX CCCCCCCC

- 1: 1 bit, always 1
- K: 8 bit constant, 0x30 on all known remotes
- S: 20 bit serial
- B: 4 bit button
- X: 8 bit serial (low part), 0x86 on all known remotes
- C: 8 bit CRC-8, poly 0x1d, init 0x00, over the 5 bytes after the leading bit

Format string:

    START:b CONST:8h SERIAL:20h BUTTON:4h SERIAL:8h CRC:8h

Flex decoder:

    rtl_433 -X 'n=marantec,m=OOK_MC_ZEROBIT,s=1000,l=0,r=4000,t=300,invert'

The id is the 20 bit serial followed by the 8 bit low serial, 7 hex digits.

Protocol from the Flipper Zero firmware, `lib/subghz/protocols/marantec.c`.

The Marantec24 clone remotes (PWM, 24 bit, no integrity check) are decoded by conf/Marantec24.conf.
*/

static int marantec_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // Each message is its own package, a second row has only the bit from the last pulse.
    if (bitbuffer->num_rows > 2) {
        return DECODE_ABORT_EARLY;
    }
    // The last bit is lost if the message ends in 00, it is 0 then.
    if (bitbuffer->bits_per_row[0] < 48 || bitbuffer->bits_per_row[0] > 49) {
        return DECODE_ABORT_LENGTH;
    }

    // Rising edge is 0 with the zerobit slicer, a 1 bit here is low then high
    bitbuffer_invert(bitbuffer);

    uint8_t b[6];
    bitbuffer_extract_bytes(bitbuffer, 0, 1, b, 48);

    if (!bitrow_get_bit(bitbuffer->bb[0], 0) || b[0] != 0x30) {
        return DECODE_ABORT_EARLY; // leading 1 bit and constant
    }

    if (crc8(b, 6, 0x1d, 0x00)) {
        decoder_log_bitrow(decoder, 1, __func__, b, 48, "CRC error");
        return DECODE_FAIL_MIC;
    }

    int serial = (b[1] << 20) | (b[2] << 12) | ((b[3] & 0xf0) << 4) | b[4];
    int button = b[3] & 0x0f;

    char id_str[8];
    snprintf(id_str, sizeof(id_str), "%07X", serial);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",    "",             NULL,         "Marantec-Remote");
    data_str(data, "id",       "",             NULL,         id_str);
    data_int(data, "button",   "Button",       NULL,         button);
    data_str(data, "mic",      "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "button",
        "mic",
        NULL,
};

r_device const marantec = {
        .name        = "Marantec garage door remote",
        .modulation  = OOK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = 1000,
        .long_width  = 0,    // not used
        .reset_limit = 4000, // below the 10 ms message gap
        .tolerance   = 300,
        .decode_fn   = &marantec_decode,
        .fields      = output_fields,
};
