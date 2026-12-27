/** @file
    TFA WeatherHub / Mobile Alerts sensors.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
TFA WeatherHub / Mobile Alerts sensors.

Also sold by Technoline, ELV, and La Crosse. The sensors send each 3.5 to 7 minutes on 868.3 MHz.
Based on the work of https://github.com/baycom/tfrec and https://github.com/sarnau/MMMMobileAlerts

DBPSK with 6000 baud, G3RUH scrambled (x^17 + x^12 + 1), bytes are sent LSB first. Each message is sent twice.

    SYNC:4b2dd42b LEN:8d ID:48h COUNTER:16h DATA:... CRC:32h

- LEN: length from LEN to CRC
- ID: printed on the sensor, the first byte is the type
- COUNTER: battery low flag, event flag, 14 bit counter (24 bit for types 0b and 18)
- DATA: current and previous values, 16 bit big endian
- CRC: CRC-32, poly 0x04c11db7, init 0xc704dd7b, final XOR 0xffffffff

Temperatures are signed with 11 bits, scale 10. Bit 13 is set on overflow, bit 12 on a sensor error.

Types:

- 01: temperature, cable probe
- 02: temperature (30.3300, 30.3301, MA10100)
- 03: temperature, humidity (MA10200)
- 04: temperature, humidity, water detector (MA10350)
- 05: temperature, humidity, outdoor temperature, CO2 (WL2000)
- 06: temperature, humidity, pool temperature (MA10700)
- 07: temperature, humidity, outdoor temperature and humidity (MA10410)
- 08: rain (MA10650)
- 09: temperature, humidity, cable probe (MA10320)
- 0a: smoke detector monitor (MA10860), not decoded
- 0b: wind (MA10660)
- 0e: temperature, humidity with 0.1 % steps (30.3312.02)
- 0f: temperature, outdoor temperature (MA10450)
- 10: door/window contact (MA10800)
- 11: temperature and humidity, 3 more sensors (30.3060.01)
- 12: temperature, humidity, average humidity (MA10230)
- 15: button (MA10880), not decoded
- 18: temperature, humidity, pressure (MA10238)

Only type 02 is tested with recordings.
*/

#define WEATHERHUB_MAX_LEN 64

typedef struct {
    uint8_t type;
    uint8_t len;
    // positions of the values in the message, 0 if not available
    uint8_t temperature[4];
    uint8_t humidity[4];
} weatherhub_type_t;

static weatherhub_type_t const weatherhub_types[] = {
        {0x01, 0x16, {9, 11}, {0}},
        {0x02, 0x12, {9}, {0}},
        {0x03, 0x16, {9}, {11}},
        {0x04, 0x18, {9}, {11}},
        {0x05, 0x1e, {11, 9}, {13}},
        {0x06, 0x1a, {9, 11}, {13}},
        {0x07, 0x1e, {9, 13}, {11, 15}},
        {0x08, 0x25, {9}, {0}},
        {0x09, 0x1a, {9, 11}, {13}},
        {0x0b, 0x26, {0}, {0}},
        {0x0e, 0x1c, {9}, {11}},
        {0x0f, 0x16, {9, 11}, {0}},
        {0x10, 0x17, {0}, {0}},
        {0x11, 0x2e, {21, 9, 13, 17}, {23, 11, 15, 19}},
        {0x12, 0x1d, {13}, {14}},
        {0x18, 0x24, {10}, {11}},
};

static uint32_t weatherhub_crc32(uint8_t const *b, unsigned len)
{
    uint32_t crc = 0xc704dd7b;
    for (unsigned i = 0; i < len; ++i) {
        crc ^= (uint32_t)b[i] << 24;
        for (int bit = 0; bit < 8; ++bit) {
            crc = crc & 0x80000000 ? crc << 1 ^ 0x04c11db7 : crc << 1;
        }
    }
    return ~crc;
}

static int tfa_weatherhub_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    // The sync word, always scrambled the same as the preamble is all zero
    uint8_t const sync[] = {0xd2, 0xb9, 0x69, 0x1e};

    unsigned const pos = bitbuffer_search(bitbuffer, 0, 0, sync, 32) + 32;
    if (pos + 11 * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[WEATHERHUB_MAX_LEN + 1] = {0};
    uint8_t const *bits   = bitbuffer->bb[0];
    unsigned const num    = MIN((bitbuffer->bits_per_row[0] - pos) / 8, WEATHERHUB_MAX_LEN);
    for (unsigned i = 0; i < num * 8; ++i) {
        unsigned const n = pos + i;
        int const bit    = bitrow_get_bit(bits, n) ^ bitrow_get_bit(bits, n - 12) ^ bitrow_get_bit(bits, n - 17);
        b[i / 8] |= bit << (i % 8);
    }

    unsigned const len = b[0];
    if (len < 13 || len > num) {
        return DECODE_ABORT_LENGTH;
    }
    uint32_t const crc = (uint32_t)b[len - 4] << 24 | b[len - 3] << 16 | b[len - 2] << 8 | b[len - 1];
    if (weatherhub_crc32(b, len - 4) != crc) {
        return DECODE_FAIL_MIC;
    }
    decoder_log_bitrow(decoder, 1, __func__, b, len * 8, "");

    int const type = b[1];
    char id[13];
    snprintf(id, sizeof(id), "%02x%02x%02x%02x%02x%02x", b[1], b[2], b[3], b[4], b[5], b[6]);

    weatherhub_type_t const *info = NULL;
    for (unsigned i = 0; i < sizeof(weatherhub_types) / sizeof(*weatherhub_types); ++i) {
        if (weatherhub_types[i].type == type) {
            info = &weatherhub_types[i];
        }
    }
    if (!info || len != info->len) {
        decoder_logf_bitrow(decoder, 1, __func__, b, len * 8, "Unknown type %02x", type);
        return DECODE_FAIL_OTHER;
    }

    int const is_wide = type == 0x0b || type == 0x18; // with a 24 bit counter
    int const event   = b[7] >> 6 & 1;

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",                 NULL,         "TFA-WeatherHub");
    data_str(data, "id",               "",                 NULL,         id);
    data_int(data, "type",             "",                 "%02x",       type);
    if (!is_wide) {
        data_int(data, "battery_ok",       "Battery",          NULL,         !(b[7] >> 7));
    }
    if (!is_wide) {
        data_int(data, "event",            "Event",            NULL,         event);
    }
    /* clang-format on */

    char const *const temperature_keys[] = {"temperature_C", "temperature_2_C", "temperature_3_C", "temperature_4_C"};
    char const *const humidity_keys[]    = {"humidity", "humidity_2", "humidity_3", "humidity_4"};
    for (unsigned i = 0; i < 4; ++i) {
        unsigned const t = info->temperature[i];
        // the cable probe of type 09 has a larger range
        int const size = type == 0x09 && i == 1 ? 12 : 11;
        if (t && !(b[t] & 0x30)) {
            int const temp_raw = (b[t] << 8 | b[t + 1]) & ((1 << size) - 1);
            int const temp     = temp_raw >> (size - 1) ? temp_raw - (1 << size) : temp_raw;
            data = data_dbl(data, temperature_keys[i], "Temperature", "%.1f C", temp * 0.1f);
        }
        unsigned const h = info->humidity[i];
        if (h && type == 0x0e) {
            data = data_dbl(data, humidity_keys[i], "Humidity", "%.1f %%", ((b[h] & 0x03) << 8 | b[h + 1]) * 0.1f);
        }
        else if (h) {
            data = data_int(data, humidity_keys[i], "Humidity", "%u %%", b[h + 1] & 0x7f);
        }
    }

    if (type == 0x04) {
        data = data_int(data, "detect_wet", "Water", NULL, !(b[13] & 1));
    }
    else if (type == 0x05) {
        data = data_int(data, "co2_ppm", "CO2", "%d ppm", (b[16] & 0x7f) * 50);
    }
    else if (type == 0x08) {
        data = data_dbl(data, "rain_mm", "Rain", "%.1f mm", (b[11] << 8 | b[12]) * 0.258f);
    }
    else if (type == 0x0b) {
        data = data_dbl(data, "wind_avg_m_s", "Wind speed", "%.1f m/s", ((b[10] & 0x02) << 7 | b[11]) * 0.1f);
        data = data_dbl(data, "wind_max_m_s", "Wind gust", "%.1f m/s", ((b[10] & 0x01) << 8 | b[12]) * 0.1f);
        data = data_dbl(data, "wind_dir_deg", "Wind direction", "%.1f", (b[10] >> 4) * 22.5f);
    }
    else if (type == 0x10) {
        data = data_int(data, "contact_open", "Open", NULL, b[9] >> 7);
    }
    else if (type == 0x18) {
        data = data_dbl(data, "pressure_hPa", "Pressure", "%.1f hPa", (b[13] << 8 | b[14]) * 0.1f);
    }

    data = data_str(data, "mic", "Integrity", NULL, "CRC");

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "type",
        "battery_ok",
        "event",
        "temperature_C",
        "temperature_2_C",
        "temperature_3_C",
        "temperature_4_C",
        "humidity",
        "humidity_2",
        "humidity_3",
        "humidity_4",
        "detect_wet",
        "co2_ppm",
        "rain_mm",
        "wind_avg_m_s",
        "wind_max_m_s",
        "wind_dir_deg",
        "contact_open",
        "pressure_hPa",
        "mic",
        NULL,
};

r_device const tfa_weatherhub = {
        .name        = "TFA WeatherHub / Mobile Alerts sensors (-f 868.25M)",
        .modulation  = PSK_PULSE_DBPSK,
        .short_width = 166.67,
        .long_width  = 166.67,
        .reset_limit = 5000,
        .decode_fn   = &tfa_weatherhub_decode,
        .fields      = output_fields,
};
