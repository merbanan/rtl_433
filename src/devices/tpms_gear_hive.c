/** @file
    Unbranded aftermarket TPMS sensor using CMT2220LY receiver module at 433.92 MHz.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Gear Hive / Unbranded aftermarket TPMS sensor.

The sensor operates at 433.92 MHz using OOK modulation with Manchester encoding
(MC_ZEROBIT). The original receiver module is based on the CMT2220LY chip.

The Manchester-decoded bitstream (NRZ) consists of:
- Preamble: 24 or more zero bits
- Sync word: 0x9653 (16 bits)
- Payload: 9 bytes differentially XOR encoded

Differential XOR decode (seeded from sync byte 0x53):
    p[0] = b[0] XOR 0x53
    p[i] = b[i] XOR b[i-1], for i = 1..8

Data layout:

    ?? II II II II PP TT FF ??

- ?: 8 bit unknown, changes with every new message (p[0])
- I: 32 bit sensor ID (p[1..4])
- P: 8 bit pressure, low byte (p[5])
- T: 8 bit temperature, offset 107 (p[6])
- F: 8 bit flags (p[7])
  - bit 7: always 1, possibly battery OK
  - bit 6: unknown, mostly set while the pressure changes
  - bits 5-4: upper part of the pressure, 1 or 2
  - bits 3-0: unknown
- ?: 8 bit unknown (p[8]), depends on the data but no checksum was found

Pressure:
    raw = (((p[7] >> 4) & 3) - 1) * 256 + ((p[5] - 60) & 0xff)
    pressure_psi = raw * 0.2146, from comparing with a display (issue #3831)

There is no known checksum. The preamble, the sync word and the exact message
length are checked instead, messages with lost or extra bits are common.

Flex decoder equivalent:
    rtl_433 -X 'n=name,m=OOK_MC_ZEROBIT,s=120,l=224,r=800,bits>=112,preamble=00009653'
*/

static int tpms_gear_hive_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble_pattern[] = {0x00, 0x00, 0x96, 0x53};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble_pattern, 32) + 32;
    if (pos + 72 != bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t b[9];
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, 72);

    // Differential XOR decode, seeded from the last sync byte
    uint8_t p[9];
    p[0] = b[0] ^ 0x53;
    for (int i = 1; i < 9; i++) {
        p[i] = b[i] ^ b[i - 1];
    }
    decoder_log_bitrow(decoder, 2, __func__, p, 72, "XOR decoded");

    unsigned id        = ((unsigned)p[1] << 24) | (p[2] << 16) | (p[3] << 8) | p[4];
    int flags          = p[7];
    int pressure_range = (flags >> 4) & 0x03;
    if (!id || !(flags & 0x80) || pressure_range < 1 || pressure_range > 2) {
        return DECODE_FAIL_SANITY;
    }

    int pressure_raw   = (pressure_range - 1) * 256 + ((p[5] - 60) & 0xff);
    float pressure_kpa = pressure_raw * 0.2146f * 6.89476f;
    int temperature    = p[6] - 107;
    if (temperature < -40 || temperature > 125) {
        return DECODE_FAIL_SANITY;
    }

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%08x", id);

    /* clang-format off */
    data_t *data = data_make(
            "model",         "",              DATA_STRING, "Gear-Hive",
            "type",          "",              DATA_STRING, "TPMS",
            "id",            "",              DATA_STRING, id_str,
            "pressure_kPa",  "Pressure",      DATA_FORMAT, "%.1f kPa", DATA_DOUBLE, pressure_kpa,
            "temperature_C", "Temperature",   DATA_FORMAT, "%.0f C",   DATA_DOUBLE, (double)temperature,
            "flags",         "Flags",         DATA_FORMAT, "%02x",     DATA_INT,    flags,
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "pressure_kPa",
        "temperature_C",
        "flags",
        NULL,
};

r_device const tmps_gear_hive = {
        .name        = "Gear Hive TPMS sensor",
        .modulation  = OOK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = 120,
        .long_width  = 224,
        .gap_limit   = 0,
        .reset_limit = 800,
        .decode_fn   = &tpms_gear_hive_decode,
        .fields      = output_fields,
};
