/** @file
    Ecowitt LDS01 laser distance sensor.

    Copyright (C) 2026 the rtl_433 authors

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Ecowitt LDS01 laser distance sensor, also known as WH54.

Used for tank levels and snow depth. Transmits on 868.35 MHz, versions for other
bands exist. FSK PCM with a bit width of 58 us, like other Fine Offset sensors.

Data layout after the preamble and the sync word 2dd4:

    Byte Position   0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16 17 18
    Sample 1730 mm  54 80 2a 28 9d 64 06 c2 00 00 00 19 06 21 1b 05 67 74 2a
    Sample 512 mm   54 80 2a 28 90 64 02 00 c0 00 00 0e 0b c6 2d 94 67 4a 2d
                    YY II II II FF FF DD DD ?? ?? ?? ?? ?? ?? ?? ?? ?? CC SS

- Y: {8} type, 0x54
- I: {24} ID
- F: {16} unknown, the first byte changes, the second is always 0x64 so far
- D: {16} distance in mm
- ?: unknown, might contain the battery voltage and the heater state
- C: {8} CRC-8, poly 0x31, init 0x00, over bytes 0 to 16
- S: {8} sum of bytes 0 to 17

Flex decoder:

    rtl_433 -f 868.35M -X 'n=LDS01,m=FSK_PCM,s=58,l=58,r=2000,preamble={24}aa2dd4'

*/
static int ecowitt_lds01_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble[] = {0xaa, 0x2d, 0xd4};
    uint8_t b[19];

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (pos + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, sizeof(b) * 8);

    if (b[0] != 0x54) {
        return DECODE_ABORT_EARLY;
    }

    if (crc8(b, 17, 0x31, 0x00) != b[17] || (add_bytes(b, 18) & 0xff) != b[18]) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "CRC or checksum error");
        return DECODE_FAIL_MIC;
    }

    decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "MSG");

    int id          = (b[1] << 16) | (b[2] << 8) | b[3];
    int flags       = (b[4] << 8) | b[5];
    int distance_mm = (b[6] << 8) | b[7];

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%06x", id);
    char flags_str[5];
    snprintf(flags_str, sizeof(flags_str), "%04x", flags);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Ecowitt-LDS01");
    data_str(data, "id",           "ID",           NULL,         id_str);
    data_int(data, "distance_mm",  "Distance",     "%d mm",      distance_mm);
    data_str(data, "flags",        "Flags",        NULL,         flags_str);
    data_str(data, "mic",          "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "distance_mm",
        "flags",
        "mic",
        NULL,
};

r_device const ecowitt_lds01 = {
        .name        = "Ecowitt LDS01 laser distance sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 58,
        .long_width  = 58,
        .reset_limit = 2000,
        .decode_fn   = &ecowitt_lds01_decode,
        .fields      = output_fields,
};
