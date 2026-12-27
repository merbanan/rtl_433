/** @file
    First Alert / BRK OneLink Smoke/CO Detector.

    Copyright (C) 2026 William Reading

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
First Alert / BRK OneLink Smoke/CO Detector, wireless interconnect.

The captures come from the SCO500 and SMCO500V.

The Si4420 transmits near 913.32 MHz. The two FSK tones are about 150 kHz
apart, and each NRZ bit lasts about 113 us (8840 bit/s).
Receive with -f 913.32M -s 1000k, weak signals might need -Y minlevel=-30 -Y minsnr=6.
Use -vv -F log to see the seven data bytes of each CRC-verified frame.

Recovered frame (MSB first):

    alternating preamble | 2d d4 | HH HH HH EE LL SS UU | CC CC | trailing bits

- H: shared household ID. These three bytes match the id read back from
  a Smoke Bridge paired to the detector.
- E: event flags, observed values: 00 inactive, 10 low battery, 20 button-test
  or silence, 40 carbon monoxide, 80 smoke.
  Only one flag at a time was seen, also with smoke, CO and a low battery together.
- L: configured location: 00 No Location, 0e Basement, 0f Child's Bedroom,
  10 Dining Room, 11 Family Room, 12 Guest Bedroom, 13 Hallway, 14 Kitchen,
  15 Living Room, 16 Master Bedroom, 17 Office, 18 Utility Room.
- S: during the CO bump-gas test the detector announced 500 ppm and sent
  02 here. It sent 00 during the smoke and button tests.
- U: seventh data byte, meaning unknown.
- C: CRC-16/UMTS over the seven data bytes, MSB first, polynomial 0x8005,
  initial value and final XOR zero, big-endian. Sync and tail are excluded.
  Example: 31 52 cd 40 17 02 10 gives ef 4f.

The preamble is approximately six bytes, but startup and slicing can alter
the recovered length. Typical sync-aligned rows contain 93 bits: 16 sync,
56 data, 16 CRC and 5 trailing bits. The CRC covers only the data bytes.
*/
static int firstalert_onelink_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The last three preamble bytes and the sync word.
    uint8_t const preamble[] = {0xaa, 0xaa, 0xaa, 0x2d, 0xd4};
    uint8_t b[9];

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (pos + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, sizeof(b) * 8);

    // All zeros would pass the CRC.
    if (!b[0] && !b[1] && !b[2]) {
        return DECODE_FAIL_SANITY;
    }

    if (crc16(b, 9, 0x8005, 0x0000)) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "CRC error");
        return DECODE_FAIL_MIC;
    }

    decoder_log_bitrow(decoder, 1, __func__, b, 7 * 8, "OneLink payload");

    int flags       = b[3];
    int smoke       = (flags & 0x80) >> 7;
    int co          = (flags & 0x40) >> 6;
    int test        = (flags & 0x20) >> 5;
    int battery_low = (flags & 0x10) >> 4;
    int location    = b[4];

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%02x%02x%02x", b[0], b[1], b[2]);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",                 NULL,         "FirstAlert-OneLink");
    data_str(data, "id",           "Household ID",     NULL,         id_str);
    data_int(data, "location",     "Location code",    NULL,         location);
    if (battery_low) {
        data_int(data, "battery_ok",   "Battery",          NULL,         0); // battery state is unknown in other messages
    }
    data_int(data, "alarm",        "Alarm",            NULL,         smoke || co);
    data_int(data, "smoke",        "Smoke",            NULL,         smoke);
    data_int(data, "co",           "Carbon monoxide",  NULL,         co);
    data_int(data, "test",         "Test",             NULL,         test);
    data_int(data, "flags",        "Flags",            "%02x",       flags);
    data_str(data, "mic",          "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "location",
        "battery_ok",
        "alarm",
        "smoke",
        "co",
        "test",
        "flags",
        "mic",
        NULL,
};

r_device const firstalert_onelink = {
        .name        = "First Alert / BRK OneLink Smoke/CO Detector",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 113.122,
        .long_width  = 113.122,
        .reset_limit = 5000,
        .decode_fn   = &firstalert_onelink_decode,
        .fields      = output_fields,
};
