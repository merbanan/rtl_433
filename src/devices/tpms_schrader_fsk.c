/** @file
    Schrader FSK TPMS sensor (Hyundai i20).

    Copyright (C) 2026 Dheeraj Reddy (acentauri92)

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Schrader FSK TPMS sensor (Hyundai i20).

FSK Manchester variant from Schrader Electronics (Sensata). Distinct from the OOK
Schrader variants in schraeder.c and from the FSK Schrader Motorcycle variant.
Seen on a Hyundai i20 (2021). One decoder covers both factory part numbers.

    52940-BV100  model AFFPA4  FCC ID MRXAFFPA4  (IC 2546A-AFFPA4)
    52940-E2100  model BG6FD4  FCC ID MRXBG6FD4  (IC 2546A-BG6FD4)

RF Signal:
    FSK, Manchester coded, half-bit 52.18 us (s = l = 52).
    Manchester polarity is the inverse of IEEE 802.3: 1 = high-low, 0 = low-high.

A transmission starts with an idle preamble (0101...), ending in a "..0110"
transition, then the payload. The decoder syncs on the last two idle bytes plus the
transition (0x55 0x55 0x56). The sensor transmits in bursts
of 4 frames while the vehicle is rolling.

Flex decoder:

    rtl_433 -X 'n=Schrader-FSK,m=FSK_PCM,s=52,l=52,r=150'

    Decoded frames (9 bytes / 72 bits, after Manchester decode):

    Rolling        (byte7=0x1c): 9187740a 54 07 58 1c 65
    Rolling        (byte7=0x1c): 9187740a 54 17 58 1c 75  (byte5 burst counter steps)
    Pressure alert (byte7=0x01): 9187740a 4e 00 5d 01 42
    Pressure alert (byte7=0x01): 861cd61b 3c 00 52 01 22  (another tire, 30 PSI)
    Pressure alert (byte7=0x01): 861cd397 00 00 57 01 64  (empty tire, 0 PSI)

Data layout (72 bits):

    IIIIIIII IIIIIIII IIIIIIII IIIIIIII PPPPPPPP PURRUQQQ TTTTTTTT MMMMMMMM CCCCCCCC
    byte 0   byte 1   byte 2   byte 3   byte 4   byte 5   byte 6   byte 7   byte 8

- I: {32} Sensor ID (bytes 0-3), hexadecimal string in output.
- P: {9} Raw tire pressure = (byte4 << 1) | (byte5 >> 7) [8 bits in byte4 + MSB of byte5].
    Pressure in PSI = raw * 0.25
- R: {2} Burst repeat counter (byte5 bits 5-4)
- Q: {3} Sequence (byte5 bits 2-0; not a monotonic counter, 0 in alert frames)
- U: {2} Unknown (byte5 bits 6 and 3), always 0
- T: {8} Temperature, degrees C = byte6 - 55.
- M: {8} Transmit Mode / Status (byte7). PARTIAL enumeration:
    - 0x1c: Rolling (normal; most common)
    - 0x1d: Rolling (hard accel/brake, tentative)
    - 0x0e: Rolling (less common, tentative)
    - 0x01: Pressure-change alert (on rapid fall or rise; verified by deflating and inflating)
    Other states not yet observed.
- C: {8} Checksum = sum(byte0..byte7) & 0xFF.

*/
static int tpms_schrader_fsk_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The last two idle bytes and the transition right before the payload.
    uint8_t const preamble[] = {0x55, 0x55, 0x56};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    // 72 bits are 144 Manchester half-bits, 1 or 2 more are normal at the end.
    // Many other TPMS use the same preamble and coding but have longer messages.
    if (pos + 144 > bitbuffer->bits_per_row[0] || pos + 144 + 8 < bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t decoded[9] = {0};
    unsigned decoded_len = 0;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, decoded, &decoded_len, 72);
    if (decoded_len < 72) {
        decoder_logf(decoder, 2, __func__, "Manchester decode stopped after %u bits", decoded_len);
        return DECODE_FAIL_SANITY;
    }

    // This sensor uses the opposite polarity to rtl_433's Manchester decoder.
    bitrow_invert(decoded, decoded_len);
    uint8_t *b = decoded;

    // An idle signal decodes to all zeros, which passes the checksum.
    if (!b[0] && !b[1] && !b[2] && !b[3]) {
        return DECODE_FAIL_SANITY;
    }

    if ((add_bytes(b, 8) & 0xff) != b[8]) {
        decoder_log_bitrow(decoder, 1, __func__, b, 72, "Checksum error");
        return DECODE_FAIL_MIC;
    }

    int pressure_raw  = (b[4] << 1) | (b[5] >> 7);
    int burst_repeat  = (b[5] >> 4) & 0x03;
    int sequence      = b[5] & 0x07;
    int temperature_c = b[6] - 55;
    int mode          = b[7];

    // The checksum is weak, reject implausible temperatures and unknown bits.
    if (temperature_c < -40 || temperature_c > 125 || (b[5] & 0x48)) {
        return DECODE_FAIL_SANITY;
    }

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%02x%02x%02x%02x", b[0], b[1], b[2], b[3]);

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",         "",             NULL,         "Schrader-FSK");
    data_str(data, "type",          "",             NULL,         "TPMS");
    data_str(data, "id",            "",             NULL,         id_str);
    data_dbl(data, "pressure_PSI",  "Pressure",     "%.2f PSI",   pressure_raw * 0.25);
    data_dbl(data, "temperature_C", "Temperature",  "%.0f C",     (double)temperature_c);
    data_int(data, "burst_repeat",  "Burst repeat", NULL,         burst_repeat);
    data_int(data, "sequence",      "Sequence",     NULL,         sequence);
    data_int(data, "mode",          "Mode",         "%02x",       mode);
    data_str(data, "mic",           "Integrity",    NULL,         "CHECKSUM");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "pressure_PSI",
        "temperature_C",
        "burst_repeat",
        "sequence",
        "mode",
        "mic",
        NULL,
};

r_device const tpms_schrader_fsk = {
        .name        = "Schrader FSK TPMS (Hyundai)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 52,
        .long_width  = 52,
        .reset_limit = 150,
        .decode_fn   = &tpms_schrader_fsk_decode,
        .fields      = output_fields,
};
