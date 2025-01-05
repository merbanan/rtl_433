/** @file
    Ditec GOL4 gate remotes.

    Copyright (C) 2026 Cristi Libotean <eblis102@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Ditec (Entrematic) GOL4 rolling code gate remotes.

Seen on 433.92 MHz. A message is a 24 ms gap, an 800 us start pulse, then 54 bits. Each bit
is a gap followed by a pulse, a 1 bit is a 400 us gap and a 1100 us pulse, a 0 bit is a
1100 us gap and a 400 us pulse. The message is repeated about 4 times.

Data layout, all bytes are sent LSB first:

    S0:8 S2:8 !B:5 S3:8 S1:8 CL:8 CH:8 P:1

- S: 32 bit serial, reported as S0 S1 S2 S3
- B: inverted, one bit is set: programming mode or button 1, 2, 4, 8
- C: 16 bit counter, scrambled without a key
- P: check bit, set if the parity of CL and CH differs

To get the counter: flip bit 0 of CL if bit 7 of CH is set, then step x = 21 * x + 1 on CL
2 times and on CH (256 - CL) times, then xor CL with 0xa7 and CH with 0x69.

Protocol from the Flipper Zero firmware, `lib/subghz/protocols/ditec_gol4.c`.

Flex decoder:

    rtl_433 -X 'n=ditec_gol4,m=OOK_PWM,s=400,l=1100,g=2000,r=12000,t=200,invert,bits=54'
*/

static uint8_t ditec_gol4_lcg(uint8_t x, int steps)
{
    for (int i = 0; i < steps; ++i) {
        x = (uint8_t)(21 * x + 1);
    }
    return x;
}

static int ditec_gol4_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    bitbuffer_invert(bitbuffer);

    // Each message is its own package
    if (bitbuffer->num_rows != 1 || !bitbuffer->syncs_before_row[0]) {
        return DECODE_ABORT_EARLY;
    }
    if (bitbuffer->bits_per_row[0] != 54) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t b[6];
    bitbuffer_extract_bytes(bitbuffer, 0, 0, b, 16);
    bitbuffer_extract_bytes(bitbuffer, 0, 21, &b[2], 32);
    reflect_bytes(b, 6);
    int check = bitrow_get_bit(bitbuffer->bb[0], 53);

    if (check != (parity8(b[4]) ^ parity8(b[5]))) {
        return DECODE_FAIL_MIC;
    }

    // One of the 5 button bits is 0
    uint8_t buttons = ~bitrow_get_byte(bitbuffer->bb[0], 13) & 0x1f;
    if (!buttons || (buttons & (buttons - 1))) {
        return DECODE_FAIL_SANITY;
    }
    int learn  = buttons >> 4;
    int button = reverse8(buttons & 0x0f) >> 4;

    if (b[5] & 0x80) {
        b[4] ^= 1;
    }
    uint8_t counter_lo = ditec_gol4_lcg(b[4], 2);
    uint8_t counter_hi = ditec_gol4_lcg(b[5], (256 - counter_lo) & 0xff);
    int counter        = ((counter_hi ^ 0x69) << 8) | (counter_lo ^ 0xa7);

    char serial_str[9];
    snprintf(serial_str, sizeof(serial_str), "%02X%02X%02X%02X", b[0], b[3], b[1], b[2]);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Ditec-GOL4");
    data_str(data, "id",           "",             NULL,         serial_str);
    data_int(data, "button",       "Button",       NULL,         button);
    data_int(data, "learn",        "Learn mode",   NULL,         learn);
    data_int(data, "counter",      "Counter",      NULL,         counter);
    data_str(data, "mic",          "Integrity",    NULL,         "PARITY");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "button",
        "learn",
        "counter",
        "mic",
        NULL,
};

r_device const ditec_gol4 = {
        .name        = "Ditec GOL4 gate remotes",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 400,
        .long_width  = 1100,
        .sync_width  = 800,   // start pulse
        .gap_limit   = 2000,  // above the 1100 us bit gap
        .reset_limit = 12000, // below the 24 ms message gap
        .tolerance   = 200,
        .decode_fn   = &ditec_gol4_decode,
        .disabled    = 1, // weak integrity check
        .fields      = output_fields,
};
