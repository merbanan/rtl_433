/** @file
    iSmartAlarm sensors.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
iSmartAlarm sensors, tested with the contact sensor DWS3 (U.S.).

908 MHz, FSK PCM with 9600 baud and a deviation of only 5 kHz.
Samples from https://github.com/merbanan/rtl_433_tests/pull/366
Use a sample rate of 1 MS/s, e.g. `rtl_433 -f 907.9M -s 1000k`

The sensors use the TI SimpliciTI protocol with encryption, see
https://blog.seekintoo.com/diy-smart-home-security-meh/
The state of the contact is in the encrypted part and not decoded. An event
sends three messages, each with another transaction ID.

Data layout, after a preamble of 32 bits and the sync word d391 d391:

    LL DDDDDDDD SSSSSSSS PP VV TT EEEEEEEEEEEEEEEE CCCC

- L:  8 bit length of the message without this byte and the CRC
- D: 32 bit destination address, 88888888 for the alarm base
- S: 32 bit source address, the serial number of the sensor
- P:  8 bit port, 40 is the flag for an encrypted message
- V:  8 bit device info
- T:  8 bit transaction ID
- E: encrypted data, 8 bytes for the DWS3, the first byte is a counter hint
- C: 16 bit CRC, poly 8005, init ffff, from the length to the end of the data
*/
static int ismartalarm_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const sync[] = {0xd3, 0x91, 0xd3, 0x91};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    unsigned bits = bitbuffer->bits_per_row[0];
    unsigned pos  = bitbuffer_search(bitbuffer, 0, 0, sync, 32) + 32;
    if (pos + 22 * 8 > bits) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[22];
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, 22 * 8);

    // only a length of 19 bytes is known, the destination is the same for all
    if (b[0] != 19 || b[1] != 0x88 || b[2] != 0x88 || b[3] != 0x88 || b[4] != 0x88) {
        return DECODE_FAIL_SANITY;
    }
    if (crc16(b, 22, 0x8005, 0xffff)) {
        return DECODE_FAIL_MIC;
    }

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%02X%02X%02X%02X", b[5], b[6], b[7], b[8]);
    char bytes_str[17];
    snprintf(bytes_str, sizeof(bytes_str), "%02x%02x%02x%02x%02x%02x%02x%02x", b[12], b[13], b[14], b[15], b[16], b[17], b[18], b[19]);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",                 NULL,         "iSmartAlarm-Sensor");
    data_str(data, "id",           "ID",               NULL,         id_str);
    data_int(data, "port",         "Port",             NULL,         b[9] & 0x3f);
    data_int(data, "device_info",  "Device info",      "%02x",       b[10]);
    data_int(data, "transaction",  "Transaction",      NULL,         b[11]);
    if (b[9] & 0x40) {
        data_str(data, "encrypted",    "Encrypted",        NULL,         bytes_str);
    }
    if (!(b[9] & 0x40)) {
        data_str(data, "data",         "Data",             NULL,         bytes_str);
    }
    data_str(data, "mic",          "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "port",
        "device_info",
        "transaction",
        "encrypted",
        "data",
        "mic",
        NULL,
};

r_device const ismartalarm = {
        .name        = "iSmartAlarm sensors (-f 907.9M -s 1000k)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 104,
        .long_width  = 104,
        .reset_limit = 2500,
        .decode_fn   = &ismartalarm_decode,
        .fields      = output_fields,
};
