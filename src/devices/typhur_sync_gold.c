/** @file
    Typhur and subsidiary ThermoMaven meat thermometer probes.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

#include <math.h>

/**
Typhur Sync Gold and ThermoMaven WTP series meat thermometer probes.

Typhur reverse engineered in issue #3138 by \@hakong and \@kevin-david, with
guidance from \@zuckschwerdt. ThermoMaven reverse engineered in issue #3627 by
\@sfowlr and extended by \@dandwyer.

FSK_PCM at 12.5 us/bit, long 0xaa preamble, 16 bit sync word `0x5754`,
24 byte payload:

    ID:24h ?:8h STATUS:8h VARIANT:8h T1:16h T2:16h T3:16h T4:16h T5:16h
    AMBIENT:16h BATTERY:16h COUNTER:16h CRC:16h

- ID: 24 bit, one per physical probe
- STATUS: bit 3 set when the probe is seated in its charging base
- VARIANT: constant per model
    - 0x57 = Typhur Sync Gold
    - 0x1d = ThermoMaven G1 / WT10 (915 MHz)
    - 0x22 = ThermoMaven G2 / WT07 and X2 / WT12 (916 MHz)
- T1-T5: probe temperature sensors, little-endian
- AMBIENT: ambient temperature sensor, little-endian
- BATTERY: little-endian
- COUNTER: little-endian, increments every transmission
- CRC: CRC-16 poly 0x8005 init 0x0000 over the preceding 22 bytes

Typhur sends temperatures: T1-T5 with scale 0.01 C, AMBIENT with scale 0.1 C and
BATTERY with scale 0.01 V.

ThermoMaven sends the raw ADC codes of NTC thermistors, higher is colder. BATTERY
is also an ADC code, with bit 11 set when AMBIENT uses the high temperature range,
above about 120 C. The conversions are fitted to readings of the vendor app and match
within 0.3 C, but AMBIENT in the high range can be off by 5 C, and by 13 C at 400 C.
*/

#define TYPHUR_PAYLOAD_LEN 24

/// Find the payload and check the CRC, returns 1 if valid or a DECODE_ code.
static int typhur_payload(r_device *decoder, bitbuffer_t *bitbuffer, uint8_t *b)
{
    uint8_t const sync[] = {0x57, 0x54};

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, sync, 16) + 16;
    if (pos + TYPHUR_PAYLOAD_LEN * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, TYPHUR_PAYLOAD_LEN * 8);

    // All zeros would pass the CRC.
    if (!b[0] && !b[1] && !b[2]) {
        return DECODE_FAIL_SANITY;
    }

    if (crc16(b, TYPHUR_PAYLOAD_LEN, 0x8005, 0x0000)) {
        decoder_log_bitrow(decoder, 1, __func__, b, TYPHUR_PAYLOAD_LEN * 8, "CRC error");
        return DECODE_FAIL_MIC;
    }

    return 1;
}

/// Little-endian 16 bit value.
static int typhur_le16(uint8_t const *b)
{
    return b[1] << 8 | b[0];
}

/**
Typhur Sync Gold.
@sa thermomaven_wtp_decode()
*/
static int typhur_sync_gold_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t b[TYPHUR_PAYLOAD_LEN];
    int ret = typhur_payload(decoder, bitbuffer, b);
    if (ret <= 0) {
        return ret;
    }

    if (b[5] != 0x57) {
        decoder_logf(decoder, 1, __func__, "Not a Typhur variant: %02x", b[5]);
        return DECODE_ABORT_EARLY;
    }

    int id          = b[0] << 16 | b[1] << 8 | b[2];
    int in_base     = (b[4] & 0x08) >> 3;
    float temp_1_c  = typhur_le16(&b[6]) * 0.01f;
    float temp_2_c  = typhur_le16(&b[8]) * 0.01f;
    float temp_3_c  = typhur_le16(&b[10]) * 0.01f;
    float temp_4_c  = typhur_le16(&b[12]) * 0.01f;
    float temp_5_c  = typhur_le16(&b[14]) * 0.01f;
    float ambient_c = typhur_le16(&b[16]) * 0.1f;
    float battery_v = typhur_le16(&b[18]) * 0.01f;
    int counter     = typhur_le16(&b[20]);

    /* clang-format off */
    data_t *data = data_make(
            "model",        "",             DATA_STRING, "Typhur-SyncGold",
            "id",           "",             DATA_FORMAT, "%06x", DATA_INT, id,
            "in_base",      "In base",      DATA_INT,    in_base,
            "counter",      "Counter",      DATA_INT,    counter,
            "battery_V",    "Battery",      DATA_FORMAT, "%.2f V", DATA_DOUBLE, battery_v,
            "temperature_1_C", "Probe 1",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_1_c,
            "temperature_2_C", "Probe 2",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_2_c,
            "temperature_3_C", "Probe 3",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_3_c,
            "temperature_4_C", "Probe 4",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_4_c,
            "temperature_5_C", "Probe 5",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_5_c,
            "ambient_C",    "Ambient",      DATA_FORMAT, "%.1f C", DATA_DOUBLE, ambient_c,
            "mic",          "Integrity",    DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/// Convert an NTC ADC code to degrees Celsius.
static float thermomaven_ntc_temp_c(int adc, float const *k)
{
    // R = adc / (N - adc), then Steinhart-Hart: 1/T = A + B*ln(R) + C*ln(R)^2 + D*ln(R)^3
    float n = k[0];
    float v = adc < 1 ? 1.0f : adc > n - 1.0f ? n - 1.0f : adc;
    float l = logf(v / (n - v));
    return 1.0f / (k[1] + l * (k[2] + l * (k[3] + l * k[4]))) - 273.15f;
}

/**
ThermoMaven WTP.
@sa typhur_sync_gold_decode()
*/
static int thermomaven_wtp_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // N, A, B, C, D
    static float const ntc_probe[]        = {42784.11f, 3.38191203e-03f, 3.15996392e-04f, 1.28546405e-05f, 1.88934100e-06f};
    static float const ntc_ambient_low[]  = {50257.07f, 3.29390756e-03f, 3.48641617e-04f, 7.82776569e-05f, 1.80483142e-05f};
    static float const ntc_ambient_high[] = {38194.51f, 2.02454117e-03f, 2.17752569e-04f, -3.11401505e-06f, -3.26078685e-06f};

    uint8_t b[TYPHUR_PAYLOAD_LEN];
    int ret = typhur_payload(decoder, bitbuffer, b);
    if (ret <= 0) {
        return ret;
    }

    // Other variants could have other thermistors and give wrong temperatures.
    if (b[5] != 0x1d && b[5] != 0x22) {
        decoder_logf(decoder, 1, __func__, "Not a ThermoMaven variant: %02x", b[5]);
        return DECODE_ABORT_EARLY;
    }

    int id           = b[0] << 16 | b[1] << 8 | b[2];
    int in_base      = (b[4] & 0x08) >> 3;
    float temp_1_c   = thermomaven_ntc_temp_c(typhur_le16(&b[6]), ntc_probe);
    float temp_2_c   = thermomaven_ntc_temp_c(typhur_le16(&b[8]), ntc_probe);
    float temp_3_c   = thermomaven_ntc_temp_c(typhur_le16(&b[10]), ntc_probe);
    float temp_4_c   = thermomaven_ntc_temp_c(typhur_le16(&b[12]), ntc_probe);
    float temp_5_c   = thermomaven_ntc_temp_c(typhur_le16(&b[14]), ntc_probe);
    int battery_raw  = typhur_le16(&b[18]);
    int ambient_high = battery_raw & 0x0800;
    float ambient_c  = thermomaven_ntc_temp_c(typhur_le16(&b[16]), ambient_high ? ntc_ambient_high : ntc_ambient_low);
    // Assumes a 10 bit ADC with 1.4 V reference and a 140k/100k divider, gives plausible values.
    float battery_v = (battery_raw & 0x07ff) * (1.4f / 1024 * 2.4f);
    int counter     = typhur_le16(&b[20]);

    /* clang-format off */
    data_t *data = data_make(
            "model",        "",             DATA_STRING, "ThermoMaven-WTP",
            "id",           "",             DATA_FORMAT, "%06x", DATA_INT, id,
            "in_base",      "In base",      DATA_INT,    in_base,
            "counter",      "Counter",      DATA_INT,    counter,
            "battery_V",    "Battery",      DATA_FORMAT, "%.2f V", DATA_DOUBLE, battery_v,
            "temperature_1_C", "Probe 1",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_1_c,
            "temperature_2_C", "Probe 2",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_2_c,
            "temperature_3_C", "Probe 3",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_3_c,
            "temperature_4_C", "Probe 4",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_4_c,
            "temperature_5_C", "Probe 5",   DATA_FORMAT, "%.2f C", DATA_DOUBLE, temp_5_c,
            "ambient_C",    "Ambient",      DATA_FORMAT, "%.1f C", DATA_DOUBLE, ambient_c,
            "mic",          "Integrity",    DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "in_base",
        "counter",
        "battery_V",
        "temperature_1_C",
        "temperature_2_C",
        "temperature_3_C",
        "temperature_4_C",
        "temperature_5_C",
        "ambient_C",
        "mic",
        NULL,
};

r_device const typhur_sync_gold = {
        .name        = "Typhur Sync Gold meat thermometer probe",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 13,
        .long_width  = 13,
        .reset_limit = 3000,
        .decode_fn   = &typhur_sync_gold_decode,
        .fields      = output_fields,
};

r_device const thermomaven_wtp = {
        .name        = "ThermoMaven WTP Meat Thermometer Probe",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 13,
        .long_width  = 13,
        .reset_limit = 3000,
        .decode_fn   = &thermomaven_wtp_decode,
        .fields      = output_fields,
};
