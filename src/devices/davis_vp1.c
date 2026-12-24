/** @file
    Davis Vantage Pro 1 (original, OOK) wireless Integrated Sensor Suite (ISS).

    Copyright (C) 2026 the rtl_433 authors

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

#include <math.h>

/**
Davis Vantage Pro 1 (original, about 1999 to 2004) wireless ISS, 915 MHz band.

This is the original OOK model, not the Vantage Pro2 which uses FSK and frequency hopping.
Frequency is about 916.5 MHz, tested with `-f 916.45M`.

- Modulation: OOK PCM, 210 us per bit (about 4762 baud), no frequency hopping.
- Each byte is sent as a UART 8N1 frame: start bit 0, 8 data bits LSB first, stop bit 1.
  The line level is inverted with respect to the demodulator output.
- A message is 6 bytes, 60 bits on the air, one message every 2.5 seconds.
- A 10 second cycle has four slots: temperature, rain count, rain rate timer and
  a rotating slot (gust, unknown 0x1C, humidity, solar, UV, each repeating every 50 seconds).

Data layout (6 bytes after UART decoding):

    TTTTTIII SSSSSSSS DDDDDDDD VVVVVVVV ?RHHCCCC CCCCCCCC

- T: 5 bit message type, see below
- I: 3 bit transmitter ID - 1
- S: 8 bit wind speed in mph, the console applies a small correction to it
- D: 8 bit wind direction, 0-255 for 0-360 degrees, 0 is north, clockwise
- V: 8 bit value, depends on the message type
- ?: only set in gust messages, purpose unknown
- R: anemometer reed switch
- H: 2 bit extra bits of the value, depends on the message type
- C: 12 bit CRC-12, poly 0x80B, init 0x000, over the first 36 bits

Message types:

- 0x14 UV: `v = V * 4 + H`, UV index is v / 51, 1023 = no sensor
- 0x15 rain rate timer: `t = H * 256 + V`, time between or since the last tips,
  t < 512 is t * 0.125 s, otherwise (t - 512) * 2 s, 1023 = no tip in the last 15 minutes or so
- 0x16 solar radiation: `v = V * 4 + H`, v * 1800 / 1023 W/m2, 1023 = no sensor
- 0x18 temperature: `v = V * 4 + H`, thermistor, larger is colder
- 0x19 wind gust: `V` is the maximum wind speed (mph) over the last 10 minutes
- 0x1A humidity: `v = H * 256 + V`, larger is drier,
  250.3 - 0.304 * v up to 736 and 164.9 - 0.188 * v above
- 0x1C unknown: `V` is always 8
- 0x1E rain: `V` is a 7 bit tip counter, wraps from 127 to 0, 0.01 in per tip

The conversions match what the original console shows for the same values.

Framing and UART were found by ProfBoc75 and Nawor3565, the CRC-12 and the conversions
by reeces-pieces12, see issue #3744.
*/

enum davis_vp1_type {
    DAVIS_VP1_UV         = 0x14,
    DAVIS_VP1_RAIN_RATE  = 0x15,
    DAVIS_VP1_SOLAR      = 0x16,
    DAVIS_VP1_TEMP       = 0x18,
    DAVIS_VP1_GUST       = 0x19,
    DAVIS_VP1_HUMIDITY   = 0x1a,
    DAVIS_VP1_RAIN_COUNT = 0x1e,
};

static int davis_vp1_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // 6 UART frames of 10 bits, some more bits are normal at the end
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    if (bitbuffer->bits_per_row[0] < 60 || bitbuffer->bits_per_row[0] > 80) {
        return DECODE_ABORT_LENGTH;
    }

    // the line is inverted with respect to the demodulator output
    bitbuffer_invert(bitbuffer);

    uint8_t b[6];
    if (extract_bytes_uart_8n1(bitbuffer->bb[0], 0, 60, b) != 6) {
        return DECODE_ABORT_EARLY; // start or stop bit error
    }

    // All zeros would pass the CRC.
    if (!b[0]) {
        return DECODE_FAIL_SANITY;
    }

    // CRC-12 with poly 0x80b, left aligned
    if (crc16(b, 6, 0x80b0, 0x0000)) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof(b) * 8, "CRC error");
        return DECODE_FAIL_MIC;
    }

    int msg_type    = b[0] >> 3;
    int id          = (b[0] & 0x07) + 1;
    double wind_dir = b[2] * 360.0 / 255.0;
    int hi          = (b[4] >> 4) & 0x03;
    int raw_lo      = b[3] << 2 | hi; // the extra bits are the lowest bits
    int raw_hi      = hi << 8 | b[3]; // the extra bits are the highest bits

    int has_temp  = msg_type == DAVIS_VP1_TEMP && raw_lo > 0 && raw_lo <= 1000;
    double temp_f = 0.0;
    if (has_temp) {
        double r_kohm = 0.01881099 / (1.0 / raw_lo - 0.0009988027);
        temp_f        = (1.0 / (0.002783573 + 0.0002509406 * log(r_kohm)) - 273.0) * 1.8 + 32.0;
    }

    int has_hum     = msg_type == DAVIS_VP1_HUMIDITY && raw_hi != 0x3ff;
    double humidity = raw_hi <= 736 ? 250.3 - 0.304 * raw_hi : 164.9 - 0.188 * raw_hi;
    humidity        = MAX(0.0, MIN(100.0, humidity));

    double tip_s     = raw_hi < 512 ? raw_hi * 0.125 : (raw_hi - 512) * 2.0;
    int has_rate     = msg_type == DAVIS_VP1_RAIN_RATE && tip_s > 0.0;
    double rain_rate = has_rate && raw_hi != 0x3ff ? 0.01 * 3600.0 / tip_s : 0.0;

    int has_uv    = msg_type == DAVIS_VP1_UV && raw_lo != 0x3ff;
    int has_solar = msg_type == DAVIS_VP1_SOLAR && raw_lo != 0x3ff;
    int has_gust  = msg_type == DAVIS_VP1_GUST;
    int has_rain  = msg_type == DAVIS_VP1_RAIN_COUNT;

    char raw_str[13];
    bitrow_snprint(b, 6 * 8, raw_str, sizeof(raw_str));

    /* clang-format off */
    data_t *data = data_make(
            "model",            "",                 DATA_STRING, "Davis-VantagePro1",
            "id",               "ID",               DATA_INT,    id,
            "msg_type",         "Message type",     DATA_FORMAT, "%x", DATA_INT, msg_type,
            "wind_avg_mi_h",    "Wind speed",       DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)b[1],
            "wind_dir_deg",     "Wind direction",   DATA_FORMAT, "%.0f", DATA_DOUBLE, wind_dir,
            "wind_max_mi_h",    "Wind gust",        DATA_COND,   has_gust, DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)b[3],
            "temperature_F",    "Temperature",      DATA_COND,   has_temp, DATA_FORMAT, "%.1f F", DATA_DOUBLE, temp_f,
            "humidity",         "Humidity",         DATA_COND,   has_hum, DATA_FORMAT, "%.0f %%", DATA_DOUBLE, humidity,
            "rain_count",       "Rain count",       DATA_COND,   has_rain, DATA_INT, b[3] & 0x7f,
            "rain_rate_in_h",   "Rain rate",        DATA_COND,   has_rate, DATA_FORMAT, "%.2f in/h", DATA_DOUBLE, rain_rate,
            "uvi",              "UV index",         DATA_COND,   has_uv, DATA_FORMAT, "%.1f", DATA_DOUBLE, raw_lo / 51.0,
            "solar_radiation_W_m2", "Solar radiation", DATA_COND, has_solar, DATA_FORMAT, "%.0f W/m2", DATA_DOUBLE, raw_lo * 1800.0 / 1023.0,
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
        "wind_avg_mi_h",
        "wind_dir_deg",
        "wind_max_mi_h",
        "temperature_F",
        "humidity",
        "rain_count",
        "rain_rate_in_h",
        "uvi",
        "solar_radiation_W_m2",
        "raw",
        "mic",
        NULL,
};

r_device const davis_vp1 = {
        .name        = "Davis Vantage Pro 1 ISS weather station (-f 916.45M)",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 210,
        .long_width  = 210,
        .reset_limit = 2000,
        .decode_fn   = &davis_vp1_decode,
        .fields      = output_fields,
};
