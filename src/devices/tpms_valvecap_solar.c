/** @file
    Generic solar TPMS with external valve-cap sensors, 433.92 MHz OOK Manchester, scrambled 64-bit frame.

    Copyright (C) 2026 rene-o

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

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

No checksum has been identified, so the decoder is disabled by default (enable with -R).
Frames are accepted if the key starts with 10, B7 repeats the
key's low 7 bits and all 64 bits are valid Manchester. Pressure matched the monitor to within its
0.1 bar display on every check (3.9-5.1 bar). No false decodes in 320 other
recordings from the same receiver (cars' TPMS, weather stations, noise).
*/

#include "decoder.h"

#define TPMS_VALVECAP_BITS 64

static int tpms_valvecap_solar_decode(r_device *decoder, bitbuffer_t *bitbuffer, unsigned row, unsigned bitpos)
{
    bitbuffer_t packet_bits = {0};
    uint8_t *b;

    bitbuffer_manchester_decode(bitbuffer, row, bitpos, &packet_bits, TPMS_VALVECAP_BITS);
    if (packet_bits.bits_per_row[0] < TPMS_VALVECAP_BITS) {
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_invert(&packet_bits);
    b = packet_bits.bb[0];

    if ((b[0] & 0xc0) != 0x80) {
        return DECODE_FAIL_SANITY;
    }
    if ((b[7] & 0x7f) != (b[0] & 0x7f)) {
        decoder_logf(decoder, 1, __func__, "key check failed: %02x vs %02x", b[7], b[0]);
        return DECODE_FAIL_MIC;
    }

    int k = b[0] & 0x7f;
    int d[8];
    for (int i = 1; i < 8; ++i) {
        d[i] = (i & 1) ? ((b[i] & 0x7f) - k) & 0x7f : ((b[i] & 0x7f) + k) & 0x7f;
    }

    unsigned id = (unsigned)((b[4] >> 7) << 2 | (b[5] >> 7) << 1 | (b[6] >> 7)) << 21
            | (unsigned)d[3] << 14 | (unsigned)d[4] << 7 | (unsigned)d[5];
    int flags       = d[1];
    int temperature = 106 - d[2];
    int pressure_ok = d[6] != 0x7e;
    double pressure = (127 - d[6]) * 5.0;

    char id_str[7];
    snprintf(id_str, sizeof(id_str), "%06x", id);
    char code_str[17];
    snprintf(code_str, sizeof(code_str), "%02x%02x%02x%02x%02x%02x%02x%02x",
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",             DATA_STRING, "ValveCap-Solar",
            "type",             "",             DATA_STRING, "TPMS",
            "id",               "",             DATA_STRING, id_str,
            "flags",            "Flags",        DATA_FORMAT, "%02x", DATA_INT, flags,
            "pressure_kPa",     "Pressure",     DATA_COND, pressure_ok, DATA_FORMAT, "%.0f kPa", DATA_DOUBLE, pressure,
            "temperature_C",    "Temperature",  DATA_FORMAT, "%.0f C", DATA_DOUBLE, (double)temperature,
            "code",             "",             DATA_STRING, code_str,
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Generic solar valve-cap TPMS.
@sa tpms_valvecap_solar_decode()
*/
static int tpms_valvecap_solar_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // end of the preamble (1010 1010) and the key's first two bits (10 01)
    uint8_t const sync[2] = {0xaa, 0x90};

    int ret = 0;

    for (unsigned row = 0; row < bitbuffer->num_rows; ++row) {
        unsigned bitpos = 0;
        while ((bitpos = bitbuffer_search(bitbuffer, row, bitpos, sync, 12)) + 8 + TPMS_VALVECAP_BITS * 2 <=
                bitbuffer->bits_per_row[row]) {
            ret = tpms_valvecap_solar_decode(decoder, bitbuffer, row, bitpos + 8);
            if (ret > 0) {
                return ret; // the frame is sent twice; report it once
            }
            bitpos += 2;
        }
    }

    return ret;
}

static char const *const output_fields[] = {
        "model",
        "type",
        "id",
        "flags",
        "pressure_kPa",
        "temperature_C",
        "code",
        NULL,
};

r_device const tpms_valvecap_solar = {
        .name        = "Generic solar TPMS, external valve-cap sensors",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 111,
        .long_width  = 111,
        .gap_limit   = 1000,
        .reset_limit = 4000, // merge the two copies of the frame (about 2 ms apart)
        .decode_fn   = &tpms_valvecap_solar_callback,
        .fields      = output_fields,
        .disabled    = 1, // no checksum known, only a key repeat check
};
