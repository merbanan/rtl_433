/** @file
    Generic solar TPMS with external valve-cap sensors, 433.92 MHz OOK Manchester, scrambled 64-bit frame.

    Copyright (C) 2026 rene-o

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Generic solar TPMS with external valve-cap sensors.

Unbranded aftermarket kit: a solar/USB-charged LCD monitor for the dashboard and four
external valve-cap sensors. Sold under many names; the brand of ours is unknown.

- Frequency: 433.92 MHz
- Modulation: OOK, Manchester, half-bit about 110 us (about 4.5 kbit/s)
- Each sensor sends about every 9-10 minutes, sooner on a pressure change.
- A transmission is a 48 ms burst of preamble pulses, then (about 1 s later) a burst with the
  64-bit frame sent twice, about 2 ms apart, each after a run of preamble.

Frame, after the preamble (Manchester 1010... = 1111...) and with "10" = 1:

    KK B1 B2 B3 B4 B5 B6 B7

- KK: per-transmission key, always 10xxxxxx (the top bits continue the preamble)
- B1..B7: data, scrambled with the key in 7-bit arithmetic on the low 7 bits of each byte:
  odd bytes d = (B - K) & 0x7f, even bytes d = (B + K) & 0x7f, with K = KK & 0x7f.
- d1: event flags: 0x00 periodic, 0x68 pressure change (refit, warming up while driving),
  0x78 sensor removed (raw values seen: 00, 68, e8, f8, 78)
- d2: temperature, approximately 106 - d2 C (fit against the monitor, +/- 1 C)
- d3, d4, d5 (low 7 bits) + the top bits of B4, B5, B6: sensor ID, 24 bits
- d6: pressure, bar = (127 - d6) * 0.05, i.e. kPa = (127 - d6) * 5; 0x7e = no pressure (sensor off)
- d7: low 7 bits always 0, i.e. B7 & 0x7f == KK & 0x7f; used as integrity check
- top bits of B3 and B7: vary between transmissions of the same reading; unknown

No checksum has been identified. Frames are accepted if both copies are the same, the key starts
with 10, B7 repeats the key's low 7 bits and all 64 bits are valid Manchester.
*/

/// Find and decode one copy of the frame, returns 0 if there is no complete frame in the row.
static int tpms_valvecap_solar_frame(bitbuffer_t *bitbuffer, unsigned row, bitbuffer_t *frame)
{
    // end of the preamble (1010 1010) and the key's first two bits (10 01)
    uint8_t const sync[] = {0xaa, 0x90};

    unsigned pos = bitbuffer_search(bitbuffer, row, 0, sync, 12) + 8;
    if (pos + 128 > bitbuffer->bits_per_row[row]) {
        return 0;
    }

    bitbuffer_manchester_decode(bitbuffer, row, pos, frame, 64);
    bitbuffer_invert(frame);
    return frame->bits_per_row[0] == 64;
}

static int tpms_valvecap_solar_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // One transmission is two rows with the same frame.
    if (bitbuffer->num_rows != 2) {
        return DECODE_ABORT_EARLY;
    }

    bitbuffer_t frame  = {0};
    bitbuffer_t repeat = {0};
    if (!tpms_valvecap_solar_frame(bitbuffer, 0, &frame)
            || !tpms_valvecap_solar_frame(bitbuffer, 1, &repeat)) {
        return DECODE_ABORT_LENGTH;
    }
    uint8_t *b = frame.bb[0];

    if (memcmp(b, repeat.bb[0], 8) || (b[7] & 0x7f) != (b[0] & 0x7f)) {
        decoder_log_bitrow(decoder, 1, __func__, b, 64, "Repeat or key check failed");
        return DECODE_FAIL_SANITY;
    }

    decoder_log_bitrow(decoder, 1, __func__, b, 64, "MSG");

    int key           = b[0] & 0x7f;
    int flags         = (b[1] - key) & 0x7f;
    int temperature_c = 106 - ((b[2] + key) & 0x7f);
    int id_1          = (b[3] - key) & 0x7f;
    int id_2          = (b[4] + key) & 0x7f;
    int id_3          = (b[5] - key) & 0x7f;
    int id            = (b[4] & 0x80) << 16 | (b[5] & 0x80) << 15 | (b[6] & 0x80) << 14 | id_1 << 14 | id_2 << 7 | id_3;
    int pressure_raw  = (b[6] + key) & 0x7f;

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%06x", id);

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",             DATA_STRING, "ValveCap-Solar",
            "type",             "",             DATA_STRING, "TPMS",
            "id",               "",             DATA_STRING, id_str,
            "flags",            "Flags",        DATA_FORMAT, "%02x", DATA_INT, flags,
            "pressure_kPa",     "Pressure",     DATA_COND, pressure_raw != 0x7e, DATA_FORMAT, "%.0f kPa", DATA_DOUBLE, (127 - pressure_raw) * 5.0,
            "temperature_C",    "Temperature",  DATA_FORMAT, "%.0f C", DATA_DOUBLE, (double)temperature_c,
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "flags",
        "pressure_kPa",
        "temperature_C",
        NULL,
};

r_device const tpms_valvecap_solar = {
        .name        = "Generic solar TPMS, external valve-cap sensors",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 111,
        .long_width  = 111,
        .gap_limit   = 1000,
        .reset_limit = 4000, // merge the two copies of the frame (about 2 ms apart)
        .decode_fn   = &tpms_valvecap_solar_decode,
        .fields      = output_fields,
};
