/** @file
    Fine Offset Electronics WN35 Leaf Wetness sensor.

    Copyright (C) 2026 Christian W. Zuckschwerdt <zany@triq.net>
    Analyzed by Hans Niekus \@hansniekus

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Fine Offset Electronics WN35 Leaf Wetness sensor.

S.a. PR #3679, seen at a frequency of 868.35M.

Preamble is aaa aaaa aaaa, sync word is 2dd4.

Packet layout:

     0  1  2  3  4  5  6  7  8  9 10
    YY II II II ?? RR RR WW VV XX AA
    35 00 30 5e 01 06 55 07 55 70 eb

- Y:{8}  fixed sensor type 0x35
- I:{24} device ID
- ?:{8}  always 0x01 so far
- R:{16} raw A/D value, rises with the wetness. The dry value differs between
         sensors and is stored when the battery is inserted
- W:{8}  wetness in percent
- V:{8}  battery level (unit of 20 mV)
- X:{8}  CRC-8, poly 0x31, init 0x00
- A:{8}  sum of the bytes before

*/

static int fineoffset_wn35_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble[] = {0xaa, 0x2d, 0xd4};
    uint8_t b[11];

    unsigned bit_offset = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (bit_offset + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {  // Did not find a long enough package
        decoder_logf_bitbuffer(decoder, 2, __func__, bitbuffer, "short package. Row length: %u. Header index: %u", bitbuffer->bits_per_row[0], bit_offset);
        return DECODE_ABORT_LENGTH;
    }

    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, b, sizeof(b) * 8);

    // Verify family code
    if (b[0] != 0x35) {
        decoder_logf(decoder, 2, __func__, "Msg family unknown: %02x", b[0]);
        decoder_log_bitbuffer(decoder, 2, __func__, bitbuffer, "");
        return DECODE_ABORT_EARLY;
    }

    decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "");

    // Verify CRC and checksum, same as other FO Stations
    uint8_t crc = crc8(b, 10, 0x31, 0x00);
    uint8_t chk = add_bytes(b, 10);

    if (crc != 0 || chk != b[10]) {
        decoder_logf(decoder, 2, __func__, "Checksum error: %02x %02x", crc, chk);
        return DECODE_FAIL_MIC;
    }

    // Decode data fields
    int id         = (b[1] << 16) | (b[2] << 8) | (b[3]);
    int ad_raw     = (b[5] << 8) | (b[6]);
    int wetness    = b[7];
    int battery_mv = b[8] * 20;

    // Battery bars as for the WN34, not confirmed for this sensor
    int battery_bars;
    if (battery_mv > 1440) {
        battery_bars = 5;
    } else if (battery_mv > 1380) {
        battery_bars = 4;
    } else if (battery_mv > 1300) {
        battery_bars = 3;
    } else if (battery_mv > 1200) {
        battery_bars = 2;
    } else {
        battery_bars = 1;
    }
    int battery_lvl = (battery_bars - 1) * 25;

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",                 NULL,         "Fineoffset-WN35");
    data_int(data, "id",           "ID",               "%06x",       id);
    data_int(data, "battery_ok",   "Battery",          NULL,         battery_lvl > 20);
    data_int(data, "battery_pct",  "Battery level",    "%d %%",      battery_lvl); // Note: this might change with #3103
    data_int(data, "battery_mV",   "Battery Voltage",  "%d mV",      battery_mv);
    data_int(data, "wetness",      "Wetness",          "%d %%",      wetness);
    data_int(data, "ad_raw",       "AD raw",           NULL,         ad_raw);
    data_str(data, "mic",          "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "battery_mV",
        "wetness",
        "ad_raw",
        "mic",
        NULL,
};

r_device const fineoffset_wn35 = {
        .name        = "Fine Offset Electronics WN35 Leaf Wetness sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 58,
        .long_width  = 58,
        .reset_limit = 2500,
        .decode_fn   = &fineoffset_wn35_decode,
        .fields      = output_fields,
};
