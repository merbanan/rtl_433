/** @file
    Davis Instruments Vantage Pro2 / Vantage Vue ISS.

    Copyright (C) 2026 Caleb Cabral

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

#include <math.h>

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

Message types (high nibble of byte 0), "10 bit" is (X << 2) | (Y >> 6):

- 0x2: supercap voltage, 10 bit / 300 V
- 0x4: UV index, 10 bit / 50 (0x3ff = no sensor)
- 0x5: rain rate, not decoded
- 0x6: solar radiation, 10 bit * 1.757936 W/m2 (0x3fe and 0x3ff = no sensor)
- 0x7: solar cell voltage, 10 bit / 300 V
- 0x8: outside temperature, digital sensor if bit 3 of Y is set: 0.1 F, signed, (X << 8 | Y) >> 4,
  otherwise a thermistor with a 10 bit value (0x3ff = no sensor)
- 0x9: wind gust in mph (X)
- 0xa: humidity, h = ((Y >> 4) << 8) | X, digital sensor if bit 3 of Y is set: 0.1 %,
  otherwise 710.23 - 0.301 * h (0 = no sensor)
- 0xe: rain, bucket tips counter (X & 0x7f, rolls over at 128, 0x80 = no sensor)

The analog sensors and the values for missing sensors are from the weewx-rtldavis driver,
the thermistor formula is from https://github.com/cmatteri/CC1101-Weather-Receiver/wiki
*/

static int davis_vantage_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble[] = {0xaa, 0xcb, 0x89}; // end of preamble and sync word
    uint8_t b[8];

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (pos + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, sizeof(b) * 8);
    reflect_bytes(b, sizeof(b));

    // All zeros would pass the CRC.
    if (!b[0] && !b[1] && !b[2] && !b[3] && !b[4] && !b[5]) {
        return DECODE_FAIL_SANITY;
    }

    if (crc16(b, 8, 0x1021, 0x0000)) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "CRC error");
        return DECODE_FAIL_MIC;
    }

    int msg_type    = b[0] >> 4;
    int battery_low = (b[0] & 0x08) >> 3;
    int id          = (b[0] & 0x07) + 1;
    int wind_dir    = (b[2] * 360 + 127) / 255;
    int raw10       = b[3] << 2 | b[4] >> 6;
    int digital     = b[4] & 0x08;

    int has_temp  = msg_type == 0x8 && (digital || (raw10 > 0 && raw10 <= 1000));
    double temp_f = 0.0;
    if (has_temp && digital) {
        temp_f = ((int16_t)(b[3] << 8 | b[4]) >> 4) * 0.1;
    }
    else if (has_temp) {
        double r_kohm = 0.01881099 / (1.0 / raw10 - 0.0009988027);
        temp_f        = (1.0 / (0.002783573 + 0.0002509406 * log(r_kohm)) - 273.0) * 1.8 + 32.0;
    }

    int hum_raw     = (b[4] >> 4) << 8 | b[3];
    int has_hum     = msg_type == 0xa && hum_raw != 0;
    double humidity = digital ? hum_raw * 0.1 : 710.23 - 0.301 * hum_raw;
    humidity        = MAX(0.0, MIN(100.0, humidity));

    int has_supercap = msg_type == 0x2 && raw10 != 0x3ff;
    int has_uv       = msg_type == 0x4 && raw10 != 0x3ff;
    int has_solar    = msg_type == 0x6 && raw10 < 0x3fe;
    int has_cell     = msg_type == 0x7 && raw10 != 0x3ff;
    int has_gust     = msg_type == 0x9;
    int has_rain     = msg_type == 0xe && b[3] != 0x80;

    char raw_str[13];
    bitrow_snprint(b, 6 * 8, raw_str, sizeof(raw_str));

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",                 DATA_STRING, "Davis-VantagePro2",
            "id",               "ID",               DATA_INT,    id,
            "msg_type",         "Message type",     DATA_FORMAT, "%x", DATA_INT, msg_type,
            "battery_ok",       "Battery",          DATA_INT,    !battery_low,
            "wind_avg_mi_h",    "Wind speed",       DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)b[1],
            "wind_dir_deg",     "Wind direction",   DATA_INT,    wind_dir,
            "wind_max_mi_h",    "Wind gust",        DATA_COND,   has_gust, DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)b[3],
            "temperature_F",    "Temperature",      DATA_COND,   has_temp, DATA_FORMAT, "%.1f F", DATA_DOUBLE, temp_f,
            "humidity",         "Humidity",         DATA_COND,   has_hum, DATA_FORMAT, "%.1f %%", DATA_DOUBLE, humidity,
            "rain_count",       "Rain count",       DATA_COND,   has_rain, DATA_INT, b[3] & 0x7f,
            "uvi",              "UV index",         DATA_COND,   has_uv, DATA_FORMAT, "%.1f", DATA_DOUBLE, raw10 / 50.0,
            "solar_radiation_W_m2", "Solar radiation", DATA_COND, has_solar, DATA_FORMAT, "%.0f W/m2", DATA_DOUBLE, raw10 * 1.757936,
            "supercap_V",       "Supercap",         DATA_COND,   has_supercap, DATA_FORMAT, "%.2f V", DATA_DOUBLE, raw10 / 300.0,
            "solar_cell_V",     "Solar cell",       DATA_COND,   has_cell, DATA_FORMAT, "%.2f V", DATA_DOUBLE, raw10 / 300.0,
            "raw",              "Raw",              DATA_STRING, raw_str,
            "mic",              "Integrity",        DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "msg_type",
        "battery_ok",
        "wind_avg_mi_h",
        "wind_dir_deg",
        "wind_max_mi_h",
        "temperature_F",
        "humidity",
        "rain_count",
        "uvi",
        "solar_radiation_W_m2",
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
