/** @file
    Davis Vantage Pro 1 (original, OOK) wireless Integrated Sensor Suite (ISS).

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"
#include <math.h>

/**
Davis Vantage Pro 1 (original, about 1999 to 2004) wireless ISS, 915 MHz band.

This is the original OOK model. It is not the Vantage Pro 2, which uses FSK and
frequency hopping and is not supported.
Frequency is about 916.5 MHz, tested with `-f 916.45M`.

- Modulation: OOK PCM, 210 us per bit (about 4762 baud), no frequency hopping.
- Each byte is sent as a UART 8N1 frame: start bit 0, 8 data bits LSB first, stop bit 1.
  The line level is inverted with respect to the demodulator output.
- A message is 6 bytes, 60 bits on the air, one message every 2.5 seconds.
- A 10 second cycle has four slots: temperature, rain clicks, rain rate timer and
  a rotating slot (gust, unknown 0x1C, humidity, solar, UV, each repeating every 50 seconds).

Data layout (6 bytes after UART decoding):

    TTTTTIII SSSSSSSS DDDDDDDD VVVVVVVV 0FHHNNNN CCCCCCCC

- T: 5 bit message type, see below
- I: 3 bit ISS (transmitter) id, 0 to 7
- S: 8 bit wind speed in mph, sent in every message
- D: 8 bit wind direction, 360/256 degrees per count, 0 is north, clockwise, sent in every message
- V: 8 bit value byte, meaning depends on the message type
- 0: always 0, except in gust messages
- F: 1 bit flag, purpose unknown
- H: 2 bit extra bits of the value, meaning depends on the message type
- N: 4 bit noise, ignored

In gust messages the upper nibble of the fifth byte (0FHH) is a value of 0 to 9, purpose unknown
(it grows with the gust speed), so bit 7 is set there in about 12 % of the messages.
- C: 8 bit CRC-8, poly 0xE7, init 0x00, over the first 5 bytes

Format string:

    TYPE:5h ID:3d WSPD:8d WDIR:8d VAL:8h ?:1 FLAG:1 HI:2d NOISE:4h CRC:8h

Message types:

- 0x18 temperature: 10 bit raw `v = V * 4 + H`, larger is colder
- 0x1A humidity: 10 bit raw `v = H * 256 + V`, larger is drier
- 0x19 wind gust: `V` is the maximum wind speed (mph) over the last 10 minutes
- 0x16 solar radiation: 10 bit raw `v = V * 4 + H`, 1 at night
- 0x1E rain clicks: `V` is a cumulative tip counter, 7 bit, wraps from 127 to 0, 0.01 in per tip
- 0x15 rain rate timer: 10 bit `t = H * 256 + V`,
  t = 1023 for no tip in the last 15 minutes or so,
  t < 512 is seconds since (or between) tips as t * 0.125 s,
  t >= 512 is (t - 512) * 2 s
- 0x14 UV: `V` = 0xFF means no UV sensor fitted
- 0x1C unknown: `V` is always 8

Conversions:

The temperature element is a thermistor in a ratiometric divider.
The raw value is converted with a thermistor divider and a two term Steinhart-Hart curve,
the constants were fitted to outdoor reference stations, a freezer and a heated box (accuracy about 1.5 F,
less above 105 F where there is only one reference point):

    R_kohm = 13.75 / (1 / v - 0.000981) / 1000
    T_C    = 1 / (0.002783573 + 0.0002509406 * ln(R_kohm)) - 273
    T_F    = T_C * 1.8 + 32 - 13.3

with v limited to 1 .. 1000. Values outside -40 .. 150 F (the rated range) are not reported.
The raw value is always reported as `temperature_raw`.

Humidity is a straight line fitted to a freezer test and outdoor stations (about +-4 % RH,
untested below about 25 % RH): `RH = 71 - 0.23 * (v - 600)`, limited to 0 .. 100 %.

Solar radiation: `W/m2 = v - 1` is an estimate (+-15 %), the raw value is `solar_raw`.

Rain rate: `0.01 in * 3600 / seconds`, using the 0.01 in per tip of the Davis specification.
The decoder is stateless, the rain tip counter is reported as `rain_clicks`,
rain since a given time is the difference of two counters modulo 128 times 0.01 in.
Note that a rain bucket without a funnel also tips with wind.

Credits: framing, UART and CRC were found by ProfBoc75 and Nawor3565, see issue #3744.
*/

#define DAVIS_VP1_BITS 60 // 6 bytes of 10 bit UART frames

enum davis_vp1_type {
    DAVIS_VP1_UV         = 0x14,
    DAVIS_VP1_RAIN_RATE  = 0x15,
    DAVIS_VP1_SOLAR      = 0x16,
    DAVIS_VP1_TEMP       = 0x18,
    DAVIS_VP1_GUST       = 0x19,
    DAVIS_VP1_HUMIDITY   = 0x1a,
    DAVIS_VP1_UNKNOWN_1C = 0x1c,
    DAVIS_VP1_RAIN_CLICK = 0x1e,
};

static double davis_vp1_temperature_f(unsigned raw)
{
    double v      = raw < 1 ? 1.0 : (raw > 1000 ? 1000.0 : (double)raw);
    double r_kohm = 13.75 / (1.0 / v - 0.000981) / 1000.0;
    double t_c    = 1.0 / (0.002783573 + 0.0002509406 * log(r_kohm)) - 273.0;
    return t_c * 1.8 + 32.0 - 13.3;
}

static double davis_vp1_humidity(unsigned raw)
{
    double rh = 71.0 - 0.23 * ((double)raw - 600.0);
    return rh < 0.0 ? 0.0 : (rh > 100.0 ? 100.0 : rh);
}

// seconds between or since rain tips, or a negative value for "no recent tip"
static double davis_vp1_rain_timer_s(unsigned t)
{
    if (t >= 1023) {
        return -1.0;
    }
    return t < 512 ? t * 0.125 : (t - 512) * 2.0;
}

static int davis_vp1_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int ret = DECODE_ABORT_LENGTH;

    // the line is inverted with respect to the demodulator output
    bitbuffer_invert(bitbuffer);

    for (int row = 0; row < bitbuffer->num_rows; ++row) {
        if (bitbuffer->bits_per_row[row] < DAVIS_VP1_BITS) {
            continue; // not enough bits for 6 UART frames
        }

        uint8_t b[6];
        if (extract_bytes_uart_8n1(bitbuffer->bb[row], 0, DAVIS_VP1_BITS, b) != 6) {
            ret = DECODE_ABORT_EARLY; // start or stop bit error
            continue;
        }

        if (crc8(b, 6, 0xe7, 0x00) != 0) {
            decoder_log(decoder, 1, __func__, "bad CRC");
            ret = DECODE_FAIL_MIC;
            continue;
        }

        int type = b[0] >> 3;

        // The CRC of all zeros is zero. A weak CRC and a busy band need some more checks.
        // Bit 7 of the fifth byte is only ever set in gust messages (where the high nibble is 0 to 9).
        if ((b[0] | b[1] | b[2] | b[3] | b[4]) == 0 || (type != DAVIS_VP1_GUST && (b[4] & 0x80))) {
            ret = DECODE_FAIL_SANITY;
            continue;
        }

        switch (type) {
        case DAVIS_VP1_UV:
        case DAVIS_VP1_RAIN_RATE:
        case DAVIS_VP1_SOLAR:
        case DAVIS_VP1_TEMP:
        case DAVIS_VP1_GUST:
        case DAVIS_VP1_HUMIDITY:
        case DAVIS_VP1_UNKNOWN_1C:
        case DAVIS_VP1_RAIN_CLICK:
            break;
        default:
            ret = DECODE_FAIL_SANITY; // unknown message type
            continue;
        }

        int id          = b[0] & 0x07;
        int wind_speed  = b[1];
        double wind_dir = b[2] * 360.0 / 256.0;
        int hi          = (b[4] >> 4) & 0x03;

        // type specific values, all computed and only the ones for this message type are reported
        int temp_raw      = b[3] * 4 + hi;
        double temp_f     = davis_vp1_temperature_f(temp_raw);
        int has_temp      = type == DAVIS_VP1_TEMP;
        int has_temp_conv = has_temp && temp_f > -40.0 && temp_f < 150.0; // rated range

        int hum_raw = hi * 256 + b[3];
        double hum  = davis_vp1_humidity(hum_raw);
        int has_hum = type == DAVIS_VP1_HUMIDITY;

        int has_gust = type == DAVIS_VP1_GUST;

        int solar_raw = b[3] * 4 + hi;
        double solar  = solar_raw > 1 ? solar_raw - 1.0 : 0.0;
        int has_solar = type == DAVIS_VP1_SOLAR;

        int rain_clicks = b[3] & 0x7f;
        int has_clicks  = type == DAVIS_VP1_RAIN_CLICK;

        double tip_s     = davis_vp1_rain_timer_s(hi * 256 + b[3]);
        double rain_rate = tip_s < 0.0 ? 0.0 : 0.01 * 3600.0 / (tip_s < 0.125 ? 0.125 : tip_s);
        int has_rate     = type == DAVIS_VP1_RAIN_RATE;

        int has_uv = type == DAVIS_VP1_UV && b[3] != 0xff;
        int uv_raw = b[3] * 4 + hi;

        /* clang-format off */
        data_t *data = data_make(
                "model",            "",                 DATA_STRING, "Davis-VP1",
                "id",               "ISS id",           DATA_INT,    id,
                "msg_type",         "Message type",     DATA_FORMAT, "0x%02x", DATA_INT, type,
                "wind_avg_mi_h",    "Wind avg speed",   DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)wind_speed,
                "wind_dir_deg",     "Wind direction",   DATA_FORMAT, "%.1f", DATA_DOUBLE, wind_dir,
                "temperature_F",    "Temperature",      DATA_COND,   has_temp_conv, DATA_FORMAT, "%.1f F", DATA_DOUBLE, temp_f,
                "temperature_raw",  "Temperature raw",  DATA_COND,   has_temp, DATA_INT, temp_raw,
                "humidity",         "Humidity",         DATA_COND,   has_hum,  DATA_FORMAT, "%.1f %%", DATA_DOUBLE, hum,
                "humidity_raw",     "Humidity raw",     DATA_COND,   has_hum,  DATA_INT, hum_raw,
                "wind_max_mi_h",    "Wind gust",        DATA_COND,   has_gust, DATA_FORMAT, "%.0f mi/h", DATA_DOUBLE, (double)b[3],
                "solar_radiation_W_m2", "Solar radiation", DATA_COND, has_solar, DATA_FORMAT, "%.0f W/m2", DATA_DOUBLE, solar,
                "solar_raw",        "Solar raw",        DATA_COND,   has_solar, DATA_INT, solar_raw,
                "rain_clicks",      "Rain clicks",      DATA_COND,   has_clicks, DATA_INT, rain_clicks,
                "rain_rate_in_h",   "Rain rate",        DATA_COND,   has_rate, DATA_FORMAT, "%.2f in/h", DATA_DOUBLE, rain_rate,
                "uv_raw",           "UV raw",           DATA_COND,   has_uv, DATA_INT, uv_raw,
                "mic",              "Integrity",        DATA_STRING, "CRC",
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
        "msg_type",
        "wind_avg_mi_h",
        "wind_dir_deg",
        "temperature_F",
        "temperature_raw",
        "humidity",
        "humidity_raw",
        "wind_max_mi_h",
        "solar_radiation_W_m2",
        "solar_raw",
        "rain_clicks",
        "rain_rate_in_h",
        "uv_raw",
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
        .disabled    = 0,
        .fields      = output_fields,
};
