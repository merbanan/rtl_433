/** @file
    FSK 8-byte Differential Manchester encoded TPMS data with CRC-8.

    Copyright (C) 2017 Christian W. Zuckschwerdt <zany@triq.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/
/**
FSK 8-byte Differential Manchester encoded TPMS data with CRC-8.
Pacific PMV-107J TPMS (315MHz) sensors used by Toyota
based on work by Werner Johansson.

66 bits Differential Manchester encoded TPMS data with CRC-8.

    II II II I F* PP NN TT CC

- I: ID (28 bit)
- F*: Flags, 6 bits (BCCURF, battery_low, repeat_counter, Unknown, rapid_change, failed)
    battery_low 1 is low, 0 is okay, inverted for battery_ok
    repeat_counter 2 bits, normally each message is 1, 2, 3, then repeat
    Unknown "Must be zero for the packet to be recognized by the car" https://github.com/xnk/pacific-tpms
    rapid_change 1 when there is a rapid pressure change, the sensor will
        not wait for the normal 60 second time slot, and will repeat.
    failed (self test?) 1 if failed, 0 if okay
- P: Tire pressure (PSI/0.363 + 40 or kPa/2.48 + 40)
- N: Inverted tire pressure
- T: Tire temperature (Celsius +40, range from -40 to +215 C)
- C: CRC over bits 0 - 57, poly 0x13, init 0
*/

#include "decoder.h"

static int tpms_pmv107j_decode(r_device *decoder, bitbuffer_t *bitbuffer, unsigned row, unsigned bitpos)
{
    uint8_t packet_bits[9] = {0};
    unsigned packet_bits_len = 0;
    uint8_t b[9];

    unsigned start_pos = bitbuffer_differential_manchester_decode(bitbuffer, row, bitpos, packet_bits, &packet_bits_len, 70); // 67 bits expected
    if (start_pos - bitpos < 67 * 2) {
        return 0;
    }
    decoder_log_bitrow(decoder, 2, __func__, packet_bits, packet_bits_len, "");

    // realign the buffer, prepending 6 bits of 0.
    b[0] = packet_bits[0] >> 6;
    bitrow_extract_bytes(packet_bits, packet_bits_len, 2, b + 1, 64);
    decoder_log_bitrow(decoder, 2, __func__, b, 72, "Realigned");

    int crc = b[8];
    if (crc8(b, 8, 0x13, 0x00) != crc) {
        return 0;
    }

    unsigned id            = (uint32_t)b[0] << 26 | b[1] << 18 | b[2] << 10 | b[3] << 2 | b[4] >> 6; // realigned bits 6 - 34
    unsigned status        = b[4] & 0x3f;                                                  // status bits and 0 filler
    unsigned battery_low   = (b[4] & 0x20) >> 5;
    unsigned counter       = (b[4] & 0x18) >> 3;
    // unknown bit         = (b[4] & 0x4) >> 2;
    unsigned rapid_change  = (b[4] & 0x2) >> 1;
    unsigned failed        = b[4] & 0x01;
    unsigned pressure1     = b[5];
    unsigned pressure2     = b[6] ^ 0xff;
    unsigned temp          = b[7];
    float pressure_kpa  = (pressure1 - 40.0f) * 2.48f;
    float temperature_c = temp - 40.0f;

    if (pressure1 != pressure2) {
        decoder_logf(decoder, 1, __func__, "Toyota TPMS pressure check error: %02x vs %02x", pressure1, pressure2);
        return 0;
    }

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%08x", id);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",             NULL,         "PMV-107J");
    data_str(data, "type",             "",             NULL,         "TPMS");
    data_str(data, "id",               "",             NULL,         id_str);
    data_int(data, "status",           "",             NULL,         status);
    data_int(data, "battery_ok",       "",             NULL,         !battery_low);
    data_int(data, "counter",          "",             NULL,         counter);
    data_int(data, "rapid_change",     "",             NULL,         rapid_change);
    data_str(data, "failed",           "",             NULL,         failed ? "FAIL" : "OK");
    data_dbl(data, "pressure_kPa",     "",             NULL,         pressure_kpa);
    data_dbl(data, "temperature_C",    "",             "%.1f C",     temperature_c);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/** @sa tpms_pmv107j_decode() */
static int tpms_pmv107j_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // full preamble is (7 bits) 11111 10
    uint8_t const preamble_pattern[1] = {0xf8}; // 6 bits

    unsigned bitpos = 0;
    int ret         = 0;
    int events      = 0;

    // Find a preamble with enough bits after it that it could be a complete packet
    while ((bitpos = bitbuffer_search(bitbuffer, 0, bitpos, preamble_pattern, 6)) + 67 * 2 <=
            bitbuffer->bits_per_row[0]) {
        ret = tpms_pmv107j_decode(decoder, bitbuffer, 0, bitpos + 6);
        if (ret > 0)
            events += ret;
        bitpos += 2;
    }

    return events > 0 ? events : ret;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "status",
        "battery_ok",
        "counter",
        "rapid_change",
        "failed",
        "pressure_kPa",
        "temperature_C",
        "mic",
        NULL,
};

r_device const tpms_pmv107j = {
        .name        = "PMV-107J (Toyota) TPMS",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 100, // 25 samples @250k
        .long_width  = 100, // FSK
        .reset_limit = 250, // Maximum gap size before End Of Message [us].
        .decode_fn   = &tpms_pmv107j_callback,
        .fields      = output_fields,
};
