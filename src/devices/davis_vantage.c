/** @file
    Davis Instruments Vantage Pro2 / Vantage Vue ISS.

    Copyright (C) 2026 Caleb Cabral

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Davis Instruments Vantage Pro2 / Vantage Vue Integrated Sensor Suite (ISS).

The ISS is frequency hopping: the US version (6322 etc.) hops over 51 channels in 902-928 MHz,
the EU version over 5 channels in 868 MHz. rtl_433 listens on one frequency, so only the
packets that land in the receive bandwidth are decoded. The hop sequence repeats every 51 packets,
so a receiver parked on one US channel sees one packet every 51 * 2.5625 s = 130.7 s (ID 1).
The transmit interval is (41 + ID) / 16 seconds, i.e. 2.5625 s for transmitter ID 1.

Flex decoder equivalent (without the CRC check and bit reversal):

    rtl_433 -f 915M -X "n=Davis,m=FSK_PCM,s=52,l=52,r=1000,preamble=cb89"

Modulation:

- GFSK, 19200 baud, about +-10 kHz deviation
- preamble 0xaaaa, sync word 0xcb89 (sent MSB first)
- 10 bytes, each byte sent LSB first (shown here after reversing each byte):

    HW SS DD XX YY ZZ CC CC FF FF

- H: sensor type (high nibble), W: battery low (bit 3), transmitter ID - 1 (bits 0-2)
- S: wind speed in mph
- D: wind direction, 0-255 for 0-360 degrees (approximate)
- X Y Z: sensor data, depends on the type
- C: CRC-16, poly 0x1021, init 0x0000, over bytes 0-5 (CRC over bytes 0-7 is 0)
- F: trailer, usually 0xffff

Sensor types (high nibble of byte 0):

- 0x2: supercap voltage, ((X << 2) | (Y >> 6)) / 300 V
- 0x4: UV index (0x3ff = no sensor)
- 0x5: rain rate (0xff = no rain)
- 0x6: solar radiation (0x3ff = no sensor)
- 0x7: solar cell voltage, ((X << 2) | (Y >> 6)) / 300 V
- 0x8: outside temperature, 0.1 F, signed, (X << 8 | Y) >> 4
- 0x9: wind gust in mph (X)
- 0xa: humidity, 0.1 %, ((Y >> 4) << 8) | X
- 0xe: rain, bucket tips counter (X & 0x7f, rolls over at 128)
*/

#define DAVIS_BYTES 10

static int davis_vantage_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static uint8_t const preamble[] = {0xaa, 0xcb, 0x89}; // end of preamble and sync word

    int ret = DECODE_ABORT_EARLY;
    for (int row = 0; row < bitbuffer->num_rows; ++row) {
        unsigned len = bitbuffer->bits_per_row[row];
        unsigned pos = bitbuffer_search(bitbuffer, row, 0, preamble, 24);
        if (pos + 24 + 8 * 8 > len) {
            continue; // need at least the 8 bytes up to and including the CRC
        }
        pos += 24;

        uint8_t b[DAVIS_BYTES] = {0};
        unsigned avail = (len - pos) / 8;
        bitbuffer_extract_bytes(bitbuffer, row, pos, b, 8 * MIN(avail, DAVIS_BYTES));
        reflect_bytes(b, DAVIS_BYTES);

        if (crc16(b, 8, 0x1021, 0x0000) != 0) {
            decoder_log_bitrow(decoder, 2, __func__, b, 64, "CRC mismatch");
            ret = DECODE_FAIL_MIC;
            continue;
        }
        if ((b[0] | b[1] | b[2] | b[3] | b[4] | b[5]) == 0) {
            ret = DECODE_FAIL_SANITY; // all zeros passes the CRC
            continue;
        }

        int type        = b[0] >> 4;
        int id          = (b[0] & 0x07) + 1;
        int battery_low = (b[0] >> 3) & 1;
        int wind_mph    = b[1];
        int wind_dir    = (b[2] * 360 + 127) / 255;

        int has_temp = 0, has_hum = 0, has_gust = 0, has_rain = 0, has_uv = 0, has_solar = 0, has_cap = 0, has_cell = 0;
        double temp_f = 0, humidity = 0, uv = 0, solar = 0, supercap_v = 0, cell_v = 0;
        int gust_mph = 0, rain_tips = 0;
        int raw10 = ((b[3] << 8) | b[4]) >> 6;

        switch (type) {
        case 0x2:
            has_cap    = 1;
            supercap_v = (((b[3] << 2) | (b[4] >> 6)) & 0x3ff) / 300.0;
            break;
        case 0x7:
            has_cell = 1;
            cell_v   = (((b[3] << 2) | (b[4] >> 6)) & 0x3ff) / 300.0;
            break;
        case 0x4:
            has_uv = raw10 != 0x3ff;
            uv     = raw10 / 50.0;
            break;
        case 0x6:
            has_solar = raw10 != 0x3ff;
            solar     = raw10 * 1.757936;
            break;
        case 0x8:
            has_temp = 1;
            temp_f   = ((int16_t)((b[3] << 8) | b[4]) >> 4) * 0.1;
            break;
        case 0x9:
            has_gust = 1;
            gust_mph = b[3];
            break;
        case 0xa:
            has_hum  = 1;
            humidity = (((b[4] >> 4) << 8) | b[3]) * 0.1;
            break;
        case 0xe:
            has_rain  = 1;
            rain_tips = b[3] & 0x7f;
            break;
        default:
            break;
        }

        char raw_str[13];
        snprintf(raw_str, sizeof(raw_str), "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5]);

        /* clang-format off */
        data_t *data = data_make(
                "model",            "",             DATA_STRING, "Davis-VantagePro2",
                "id",               "ID",           DATA_INT,    id,
                "type",             "Type",         DATA_FORMAT, "%x", DATA_INT, type,
                "battery_ok",       "Battery",      DATA_INT,    !battery_low,
                "wind_avg_mi_h",    "Wind speed",   DATA_FORMAT, "%u mi/h", DATA_INT, wind_mph,
                "wind_dir_deg",     "Wind dir",     DATA_INT,    wind_dir,
                "wind_max_mi_h",    "Wind gust",    DATA_COND,   has_gust,  DATA_FORMAT, "%u mi/h", DATA_INT, gust_mph,
                "temperature_F",    "Temperature",  DATA_COND,   has_temp,  DATA_FORMAT, "%.1f F", DATA_DOUBLE, temp_f,
                "humidity",         "Humidity",     DATA_COND,   has_hum,   DATA_FORMAT, "%.1f %%", DATA_DOUBLE, humidity,
                "rain_tips",        "Rain tips",    DATA_COND,   has_rain,  DATA_INT, rain_tips,
                "uv",               "UV index",     DATA_COND,   has_uv,    DATA_FORMAT, "%.1f", DATA_DOUBLE, uv,
                "solar_W_m2",       "Solar",        DATA_COND,   has_solar, DATA_FORMAT, "%.0f W/m2", DATA_DOUBLE, solar,
                "supercap_V",       "Supercap",     DATA_COND,   has_cap,   DATA_FORMAT, "%.2f V", DATA_DOUBLE, supercap_v,
                "solar_cell_V",     "Solar cell",   DATA_COND,   has_cell,  DATA_FORMAT, "%.2f V", DATA_DOUBLE, cell_v,
                "raw",              "Raw",          DATA_STRING, raw_str,
                "mic",              "Integrity",    DATA_STRING, "CRC",
                NULL);
        /* clang-format on */

        decoder_output_data(decoder, data);
        return 1;
    }
    return ret;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "type",
        "battery_ok",
        "wind_avg_mi_h",
        "wind_dir_deg",
        "wind_max_mi_h",
        "temperature_F",
        "humidity",
        "rain_tips",
        "uv",
        "solar_W_m2",
        "supercap_V",
        "solar_cell_V",
        "raw",
        "mic",
        NULL,
};

r_device const davis_vantage = {
        .name        = "Davis Instruments Vantage Pro2 / Vue ISS",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 52,
        .long_width  = 52,
        .reset_limit = 1000,
        .decode_fn   = &davis_vantage_decode,
        .fields      = output_fields,
};
