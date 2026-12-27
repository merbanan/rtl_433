/** @file
    Hormann BiSecur garage door remotes.

    Copyright (C) 2026 Cristi Libotean <eblis102@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Hormann BiSecur garage door remotes.

Seen on 868.3 MHz. FSK, Manchester coded with a half-bit time of 208 us, a 1 bit is high
then low. A message is a preamble of about 21 x (208 us low, 208 us high), a 1664 us high,
2 x (416 us low, 416 us high), then 176 data bits. A button press sends the message 3 times.

Data layout:

    TT SSSSSSSS EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE CC

- T: 8 bit type, 0x50 or 0x70
- S: 32 bit serial
- E: 128 bit encrypted (AES)
- C: 8 bit CRC

Type 0x50: CRC-8 poly 0x07 init 0x00 final xor 0xaa over the serial and the encrypted bytes.
Type 0x70: reflected CRC-8 poly 0x07 init 0xff over the type, serial and encrypted
bytes.

The HSM fixed code remotes (433.92 MHz, 44 bit) are decoded by conf/Hormann-HSM.conf, the 868 MHz
remotes with 32 bit codes (blue button) by conf/Hormann-blue.conf.

Protocol from the Flipper Zero firmware, `lib/subghz/protocols/hormann_bisecur.c`.

Flex decoder:

    rtl_433 -X 'n=hormann_bisecur,m=FSK_PCM,s=208,l=208,r=3000,preamble={16}ff33'
*/

static int hormann_bisecur_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // 8 high slots of the 1664 us pulse, then 2 x (low, high) of 416 us
    uint8_t const preamble[] = {0xff, 0x33};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (pos + 175 * 2 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t msg[22] = {0};
    unsigned msg_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, msg, &msg_len, 176);
    if (msg_len < 175) {
        return DECODE_ABORT_LENGTH;
    }
    bitrow_invert(msg, msg_len);

    uint8_t *b = msg;

    int type = b[0];
    int crc;
    if (type == 0x50) {
        crc = crc8(&b[1], 20, 0x07, 0x00) ^ 0xaa;
    }
    else if (type == 0x70) {
        crc = crc8le(b, 21, 0x07, 0xff);
    }
    else {
        return DECODE_FAIL_SANITY;
    }

    // The last half-bit can merge with the end of the message, the last CRC bit is then unknown
    int mask = msg_len == 175 ? 0xfe : 0xff;
    if ((crc ^ b[21]) & mask) {
        decoder_log_bitrow(decoder, 1, __func__, b, 176, "CRC error");
        return DECODE_FAIL_MIC;
    }

    char serial[9];
    bitrow_snprint(&b[1], 32, serial, sizeof(serial));
    char encrypted[33];
    bitrow_snprint(&b[5], 128, encrypted, sizeof(encrypted));

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Hormann-BiSecur");
    data_str(data, "id",           "",             NULL,         serial);
    data_int(data, "msg_type",     "Type",         "%02x",       type);
    data_str(data, "encrypted",    "Encrypted",    NULL,         encrypted);
    data_str(data, "mic",          "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const hormann_bisecur_output_fields[] = {
        "model",
        "id",
        "msg_type",
        "encrypted",
        "mic",
        NULL,
};

r_device const hormann_bisecur = {
        .name        = "Hormann BiSecur garage door remotes",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 208,
        .long_width  = 208,
        .reset_limit = 3000,
        .decode_fn   = &hormann_bisecur_decode,
        .fields      = hormann_bisecur_output_fields,
};
