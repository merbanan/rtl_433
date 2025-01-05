/** @file
    Microchip HCS200/HCS300 KeeLoq Code Hopping Encoder based remotes.

    Copyright (C) 2019, 667bdrm

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/
/**
Microchip HCS200/HCS300 KeeLoq Code Hopping Encoder based remotes.

66 bits transmitted, LSB first.

|  0-31 | Encrypted Portion
| 32-59 | Serial Number
| 60-63 | Button Status (S3, S0, S1, S2)
|  64   | Battery Low
|  65   | Fixed 1

Note that the button bits are (MSB/first sent to LSB) S3, S0, S1, S2.
Hardware buttons might map to combinations of these bits.

Some remotes send the hopping code unencrypted, B is the button bits (S2, S1, S0, S3):

- HCS101: CCCC B 000, with a 16 bit counter
- AN-Motors: CC CC B 404, with an 8 bit counter sent twice

Some send a fixed hopping code in programming mode (all button bits set):

- Aprimatic: 1A2B3C4D
- DEA Mio: 00000000

These are reported as subtype. An encrypted hopping code looks like HCS101 with a chance of
1 in 65536 and then gives a wrong subtype and counter. Each message is a package of its own,
so this can't be checked on a repeat.

- Datasheet HCS200: http://ww1.microchip.com/downloads/en/devicedoc/40138c.pdf
- Datasheet HCS300: http://ww1.microchip.com/downloads/en/devicedoc/21137g.pdf

The warm-up of 12 short pulses is followed by a long 4400 us gap.
There are two packets with a 17500 us gap.

The timing element (TE) comes from the encoder's internal RC oscillator.
The datasheet gives 400 us nominal and a guaranteed range of 260 to 660 us
over supply voltage and temperature (HCS300 datasheet, table 9-4).
Real remotes are spread around the nominal, e.g. Profalux and Eveno roller
shutter remotes on 868 MHz measure about 445 us. The slicer therefore uses
the nominal widths and a wide tolerance, which decodes a TE from about 320
to 490 us. The tolerance is needed to reject truncated pulses, as there is
no checksum.

rtl_433 -R 0 -X 'n=hcs200,m=OOK_PWM,s=400,l=800,r=9000,g=1500,t=199'
*/

#include "decoder.h"

static int hcs200_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // Reject codes of wrong length
    if (bitbuffer->bits_per_row[0] != 12 || bitbuffer->bits_per_row[1] != 66)
        return DECODE_ABORT_LENGTH;

    uint8_t *b = bitbuffer->bb[0];
    // Reject codes with an incorrect preamble (expected 0xfff)
    if (b[0] != 0xff || (b[1] & 0xf0) != 0xf0) {
        decoder_log(decoder, 2, __func__, "Preamble not found");
        return DECODE_ABORT_EARLY;
    }

    // Second row is data
    b = bitbuffer->bb[1];

    // No need to decode/extract values for simple test
    if (b[1] == 0xff && b[2] == 0xff && b[3] == 0xff && b[4] == 0xff
            && b[5] == 0xff && b[6] == 0xff && b[7] == 0xff) {
        decoder_log(decoder, 2, __func__, "DECODE_FAIL_SANITY data all 0xff");
        return DECODE_FAIL_SANITY;
    }

    // The transmission is LSB first, big endian.
    uint32_t encrypted = ((unsigned)reverse8(b[3]) << 24) | (reverse8(b[2]) << 16) | (reverse8(b[1]) << 8) | (reverse8(b[0]));
    int serial         = (reverse8(b[7] & 0xf0) << 24) | (reverse8(b[6]) << 16) | (reverse8(b[5]) << 8) | (reverse8(b[4]));
    int btn            = (b[7] & 0x0f);
    int btn_num        = (btn & 0x08) | ((btn & 0x01) << 2) | (btn & 0x02) | ((btn & 0x04) >> 2); // S3, S0, S1, S2
    int learn          = (b[7] & 0x0f) == 0x0f;
    int battery_low    = (b[8] & 0x80) == 0x80;
    int repeat         = (b[8] & 0x40) == 0x40;

    // Unencrypted or fixed hopping codes
    int plain           = ((encrypted >> 12) & 0xf) == (uint32_t)reverse8(btn) >> 4;
    int counter         = -1;
    char const *subtype = "";
    if (learn && encrypted == 0x1a2b3c4d) {
        subtype = "Aprimatic";
    } else if (learn && encrypted == 0) {
        subtype = "DEA-Mio";
    } else if (plain && (encrypted & 0xfff) == 0) {
        subtype = "HCS101";
        counter = encrypted >> 16;
    } else if (plain && (encrypted & 0xfff) == 0x404 && b[2] == b[3]) {
        subtype = "AN-Motors";
        counter = encrypted >> 24;
    }

    char encrypted_str[9];
    snprintf(encrypted_str, sizeof(encrypted_str), "%08X", encrypted);
    char serial_str[9];
    snprintf(serial_str, sizeof(serial_str), "%07X", serial);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",             NULL,         "Microchip-HCS200");
    data_str(data, "id",               "",             NULL,         serial_str);
    data_int(data, "battery_ok",       "Battery",      NULL,         !battery_low);
    data_int(data, "button",           "Button",       NULL,         btn_num);
    data_int(data, "learn",            "Learn mode",   NULL,         learn);
    data_int(data, "repeat",           "Repeat",       NULL,         repeat);
    data_str(data, "encrypted",        "",             NULL,         encrypted_str);
    if (*subtype) {
        data_str(data, "subtype",          "Type",         NULL,         subtype);
    }
    if (counter >= 0) {
        data_int(data, "counter",          "Counter",      NULL,         counter);
    }
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Jarolift shutter remotes.

KeeLoq based with the timing of the HCS200, but a different frame: a 1500 us pulse and 8 short
pulses as warm-up, a 3.8 ms gap, then 72 bits, LSB first.

|  0-31 | Encrypted Portion
| 32-59 | Serial Number
| 60-63 | Button (1 learn, 2 down, 4 stop, 8 up)
| 64-71 | Group

There is no integrity check, so the decoder is disabled by default.

Protocol from the Flipper Zero firmware, `lib/subghz/protocols/jarolift.c`.
*/
static int jarolift_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The last two rows are the warm-up and the data
    int row = bitbuffer->num_rows - 1;
    if (row < 1 || bitbuffer->bits_per_row[row] != 72 || bitbuffer->bits_per_row[row - 1] != 8) {
        return DECODE_ABORT_LENGTH;
    }
    if (bitbuffer->bb[row - 1][0] != 0xff) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[9];
    bitbuffer_extract_bytes(bitbuffer, row, 0, b, 72);
    reflect_bytes(b, 9);

    uint32_t encrypted = ((uint32_t)b[3] << 24) | (b[2] << 16) | (b[1] << 8) | b[0];
    int serial         = ((b[7] & 0x0f) << 24) | (b[6] << 16) | (b[5] << 8) | b[4];
    int button         = b[7] >> 4;
    int group          = b[8];

    // Reject all one data (only short pulses)
    if (encrypted == 0xffffffff && serial == 0xfffffff) {
        return DECODE_FAIL_SANITY;
    }

    char encrypted_str[9];
    snprintf(encrypted_str, sizeof(encrypted_str), "%08X", encrypted);
    char serial_str[9];
    snprintf(serial_str, sizeof(serial_str), "%07X", serial);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",             NULL,         "Jarolift-Remote");
    data_str(data, "id",               "",             NULL,         serial_str);
    data_int(data, "button",           "Button",       NULL,         button);
    data_int(data, "group",            "Group",        NULL,         group);
    data_str(data, "encrypted",        "",             NULL,         encrypted_str);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "button",
        "learn",
        "repeat",
        "encrypted",
        "subtype",
        "counter",
        NULL,
};

r_device const hcs200 = {
        .name        = "Microchip HCS200/HCS300 KeeLoq Hopping Encoder based remotes",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 400,
        .long_width  = 800,
        .gap_limit   = 1500,
        .reset_limit = 9000,
        .tolerance   = 199,
        .decode_fn   = &hcs200_callback,
        .fields      = output_fields,
};

r_device const hcs200_fsk = {
        .name        = "Microchip HCS200/HCS300 KeeLoq Hopping Encoder based remotes (FSK)",
        .modulation  = FSK_PULSE_PWM,
        .short_width = 400,
        .long_width  = 800,
        .gap_limit   = 1500,
        .reset_limit = 9000,
        .tolerance   = 199,
        .decode_fn   = &hcs200_callback,
        .fields      = output_fields,
};

static char const *const jarolift_output_fields[] = {
        "model",
        "id",
        "button",
        "group",
        "encrypted",
        NULL,
};

r_device const jarolift = {
        .name        = "Jarolift shutter remotes",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 400,
        .long_width  = 800,
        .gap_limit   = 1500,
        .reset_limit = 9000,
        .tolerance   = 199,
        .decode_fn   = &jarolift_decode,
        .disabled    = 1, // no integrity check
        .fields      = jarolift_output_fields,
};
