/** @file
    Careud U901-T and M3-B-WI TPMS.
    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Careud U901-T truck TPMS and M3-B-WI motorcycle TPMS.

Probably also other Careud models, a U903 sends the M3-B-WI message.

FSK PCM with 52 us per bit, Manchester coded, on 433.92 MHz. The message has a
long preamble, the sync word 0x19cf and then one of these layouts:

    M3-B-WI:  II II TT PP KK CCCC
    U901-T:   II II II II TT PP KK CCCC

- K: 8 bit key, all bytes before it are XORed with the key
- I: 16 or 32 bit ID, the first 2 bytes of the 32 bit ID are not XORed
- T: 8 bit temperature in C, offset 55
- P: 8 bit pressure
- C: 16 bit CRC, poly 0x8005, init 0, of all bytes before it as received

Each transmission has 2 messages with different keys.

The M3-B-WI pressure scale is fitted to 38 recordings from 6 to 42 PSI, the
largest error is 1 PSI. The scale of the U901-T is not known.

The samples are from rtl_433_tests #330 by KLVN and #333 by kimballw.
*/

static int tpms_careud_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The sync word 0x19cf before the Manchester decoding
    uint8_t const sync[] = {0x56, 0x96, 0xa5, 0xaa};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, sync, sizeof(sync) * 8);
    if (pos >= bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_EARLY;
    }
    pos += sizeof(sync) * 8;

    uint8_t packet[9] = {0};
    unsigned packet_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, packet, &packet_len, 9 * 8);
    bitrow_invert(packet, packet_len);
    uint8_t *b = packet;

    int data_len;
    if (packet_len >= 7 * 8 && crc16(b, 7, 0x8005, 0) == 0) {
        data_len = 5;
    }
    else if (packet_len >= 9 * 8 && crc16(b, 9, 0x8005, 0) == 0) {
        data_len = 7;
    }
    else if (packet_len < 7 * 8) {
        return DECODE_ABORT_LENGTH;
    }
    else {
        return DECODE_FAIL_MIC;
    }

    int is_truck   = data_len == 7;
    uint8_t key    = b[data_len - 1];
    int pressure   = b[data_len - 2] ^ key;
    int temp_c     = (b[data_len - 3] ^ key) - 55;
    unsigned id    = ((b[data_len - 5] ^ key) << 8) | (b[data_len - 4] ^ key);

    char id_str[9];
    if (is_truck) {
        snprintf(id_str, sizeof(id_str), "%02x%02x%04x", b[0], b[1], id);
    }
    else {
        snprintf(id_str, sizeof(id_str), "%04x", id);
    }

    float pressure_kpa = pressure * 1.576f - 3.0f;
    if (pressure_kpa < 0) {
        pressure_kpa = 0;
    }

    /* clang-format off */
    data_t *data = data_new();
    if (!is_truck) {
        data_str(data, "model",            "",             NULL,         "Careud-M3BWI");
    }
    if (is_truck) {
        data_str(data, "model",            "",             NULL,         "Careud-U901T");
    }
    data_str(data, "type",             "",             NULL,         "TPMS");
    data_str(data, "id",               "",             NULL,         id_str);
    if (!is_truck) {
        data_dbl(data, "pressure_kPa",     "Pressure",     "%.0f kPa",   pressure_kpa);
    }
    if (is_truck) {
        data_int(data, "pressure_raw",     "Pressure raw", NULL,         pressure);
    }
    data_dbl(data, "temperature_C",    "Temperature",  "%.0f C",     (float)temp_c);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "pressure_kPa",
        "pressure_raw",
        "temperature_C",
        "mic",
        NULL,
};

r_device const tpms_careud = {
        .name        = "Careud U901-T, M3-B-WI TPMS",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 52,
        .long_width  = 52,
        .reset_limit = 5000,
        .decode_fn   = &tpms_careud_decode,
        .fields      = output_fields,
};
