/** @file
    CAME TWEE and CAME Atomo gate remotes.

    Copyright (C) 2026 Cristi Libotean <eblis102@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
CAME TWEE gate remotes.

Seen on 433.92 MHz. Manchester coded with a half-bit time of 500 us, a 1 bit is high then low.
A button press sends 15 messages of 54 bits with a counter from 14 down to 0, each followed
by a 51 ms gap.

Data layout:

    FFFFFFFFFFFFFFFFFFFFFF XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX

- F: 22 bit constant 0x3fff72
- X: 32 bit code XOR a value for the counter c, the low nibble of X is c

The XOR value for counter c is three bytes of 0x0e + 0x0f * c followed by the byte 0x11 * c.
In the de-XORed code D, the button is bits 6-9 and the 10 DIP switches are bits 18-27,
DIP switch 1 first. The meaning of the other bits is unknown, D is output as the code.

The constant is the only check, there is no integrity check.

Flex decoder (half-bits, Manchester decode the 108 bits and invert):

    rtl_433 -X 'n=came_twee,m=OOK_PCM,s=500,l=500,r=6000,t=150'
*/

static int came_twee_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The constant 0x3fff72 as 44 half-bits
    uint8_t const preamble[] = {0xaa, 0xaa, 0xaa, 0xa6, 0xa5, 0x90};

    // Each message is its own package
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, 44) + 44;
    // The last low half-bit can merge into the gap
    if (pos + 63 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t mc[8] = {0};
    unsigned mc_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, mc, &mc_len, 32);
    if (mc_len != 32) {
        return DECODE_FAIL_SANITY;
    }
    bitrow_invert(mc, mc_len);

    uint8_t *b  = mc;
    int counter = b[3] & 0x0f;
    if (counter > 14) {
        return DECODE_FAIL_SANITY;
    }
    uint8_t k = 0x0e + 0x0f * counter;
    b[0] ^= k;
    b[1] ^= k;
    b[2] ^= k;
    b[3] ^= 0x11 * counter;

    uint32_t code = ((uint32_t)b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
    int button    = (code >> 6) & 0x0f;

    // DIP switch 1 is bit 18, make it the MSB
    int dip_id = 0;
    char dip_str[11] = {0};
    for (int i = 0; i < 10; ++i) {
        int on     = (code >> (18 + i)) & 1;
        dip_str[i] = on ? '1' : '0';
        dip_id     = (dip_id << 1) | on;
    }

    char code_str[9];
    snprintf(code_str, sizeof(code_str), "%08X", code);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "CAME-TWEE");
    data_int(data, "id",           "",             NULL,         dip_id);
    data_int(data, "button",       "Button",       NULL,         button);
    data_str(data, "dipswitch",    "DIP switches", NULL,         dip_str);
    data_int(data, "counter",      "Counter",      NULL,         counter);
    data_str(data, "code",         "Code",         NULL,         code_str);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const came_twee_output_fields[] = {
        "model",
        "id",
        "button",
        "dipswitch",
        "counter",
        "code",
        NULL,
};

r_device const came_twee = {
        .name        = "CAME TWEE gate remotes",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 500,
        .long_width  = 500,
        .reset_limit = 6000, // below the 51 ms message gap
        .tolerance   = 150,
        .decode_fn   = &came_twee_decode,
        .disabled    = 1, // no integrity check
        .fields      = came_twee_output_fields,
};

/**
CAME Atomo gate remotes.

Seen on 433.92 MHz. Each parcel is a 1200 us pulse and a 600 us gap, then 60 bits
Manchester coded with a half-bit time of 600 us (a 1 bit is low then high), then a 68 ms gap.
A button press sends up to 8 parcels.

The 64 bit message M is sent without its low 4 bits (always 0).
Bits 8 to 58 of M are scrambled with a 7 bit shift register (feedback bit 3 XOR bit 4,
a set bit 7 flips the message bit) seeded with the negated hold counter.

Data layout after descrambling:

    HHHHHHHH CCCCCCCCCCCCCCCC SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS BBBB 0000

- H: 8 bit, the first bit is 0, XOR 5 is the hold counter (counts while a button is held)
- C: 16 bit press counter
- S: 32 bit serial
- B: 4 bit button code, 0/2/4/6 for buttons 1 to 4

There is no integrity check. The sync, length, first bit and button code are validated.

Flex decoder (half-bits, skip the 3 bit sync, Manchester decode 120 bits):

    rtl_433 -X 'n=came_atomo,m=OOK_PCM,s=600,l=600,r=10000,t=200'
*/

static int came_atomo_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // Each parcel is its own package
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    // 3 bit sync and 120 half-bits, then only the gap
    int bits = bitbuffer->bits_per_row[0];
    if (bits < 123 || bits > 140) {
        return DECODE_ABORT_LENGTH;
    }
    uint8_t gap[3] = {0};
    bitbuffer_extract_bytes(bitbuffer, 0, 123, gap, bits - 123);
    if (gap[0] || gap[1] || gap[2]) {
        return DECODE_ABORT_LENGTH;
    }
    // Sync is a long pulse and a short gap
    if ((bitbuffer->bb[0][0] & 0xe0) != 0xc0) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t mc[8] = {0};
    unsigned mc_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, 3, mc, &mc_len, 60);
    uint8_t *m = mc;
    if (mc_len != 60 || (m[0] & 0x80)) {
        return DECODE_FAIL_SANITY; // the first bit is always 0
    }

    m[0] ^= 5;
    uint8_t lfsr = -m[0] & 0x7f;
    for (int i = 8; i < 59; ++i) {
        int fb = ((lfsr >> 3) ^ (lfsr >> 4)) & 1;
        lfsr   = (uint8_t)(lfsr << 1) | fb;
        if (lfsr & 0x80) {
            m[i / 8] ^= 0x80 >> (i % 8);
        }
    }

    int button_code = m[7] >> 4;
    if (button_code & 0x09) {
        return DECODE_FAIL_SANITY; // only 0, 2, 4, 6 are known
    }

    int hold        = m[0];
    int counter     = (m[1] << 8) | m[2];
    uint32_t serial = ((uint32_t)m[3] << 24) | (m[4] << 16) | (m[5] << 8) | m[6];
    int button      = button_code / 2 + 1;

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%08X", serial);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "CAME-Atomo");
    data_str(data, "id",           "",             NULL,         id_str);
    data_int(data, "button",       "Button",       NULL,         button);
    data_int(data, "counter",      "Counter",      NULL,         counter);
    data_int(data, "hold_counter", "Hold counter", NULL,         hold);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const came_atomo_output_fields[] = {
        "model",
        "id",
        "button",
        "counter",
        "hold_counter",
        NULL,
};

r_device const came_atomo = {
        .name        = "CAME Atomo gate remotes",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 600,
        .long_width  = 600,
        .reset_limit = 10000, // below the 68 ms parcel gap
        .tolerance   = 200,
        .decode_fn   = &came_atomo_decode,
        .disabled    = 1, // no integrity check
        .fields      = came_atomo_output_fields,
};
