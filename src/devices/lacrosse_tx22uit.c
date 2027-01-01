/** @file
    LaCrosse Technology View TX22U-IT temperature, humidity, wind speed/direction
    and rain sensor.

    Copyright (C) 2020 Caz Yokoyama, caz at caztech dot com

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

static int decode_3bcd(uint8_t *p)
{
    int d2 = *p & 0x0f;
    int d1 = *(p + 1) >> 4;
    int d0 = *(p + 1) & 0x0f;
    if (d2 > 9 || d1 > 9 || d0 > 9) {
        return -1;
    }
    return (d2 * 100) + (d1 * 10) + d0;
}

static int decode_3nybble(uint8_t *p)
{
    return ((*p & 0x0f) << 8) | *(p + 1);
}

/**
LaCrosse Technology TX22U-IT temperature, humidity, wind speed/direction
and rain sensor.

LaCrosse Color Forecast Station (model WS-1611-IT) utilizes the remote
Thermo/Hygro/Wind/Rain TX22U-IT multi sensor transmitting in the 915 MHz band.

Product pages:
https://www.lacrossetechnology.com/products/ws-1611-it

Specifications:
- Wind Speed Range: 0 to 178 km/h
- Degrees of Direction: 360 deg with 16 Cardinal Directions
- Outdoor Temperature Range: -29 C to 60 C
- Outdoor Humidity Range: 10 to 99 %RH
- Update Interval: Every 31 Seconds

No internal inspection of the sensor was performed so can only
speculate that the remote sensor utilizes a HopeRF CMT2119A ISM
transmitter chip which is tuned to 915 MHz.

(http://www.cmostek.com/download/CMT2119A_v0.95.pdf)

Protocol Specification:

Data bits are FSK_PCM encoded with logical 1 and 0 bits 116 us in length.

Checksum is CRC-8 poly 0x31 init 0x00 over all bytes following the sync word.

After power-on the transmitter sends a full 5-quartet acquisition-phase packet
every ~4.5 seconds for approximately 5 hours. Thereafter, shorter packets
containing only 1-3 quartets are sent every 13-14 seconds.

Each quartet is a 2-byte pair where the high nibble of the first byte is the
type indicator and the remaining 12 bits carry the data value.

Acquisition phase (full packet):

    SYNC:24h ID:8h FLAGS:8h Q1_TYPE:4h Q1_DATA:12d Q2_TYPE:4h Q2_DATA:12d Q3_TYPE:4h Q3_DATA:12d Q4_TYPE:4h Q4_DATA:12d Q5_TYPE:4h Q5_DATA:12d CRC:8h END:8h

Post-acquisition (shorter packets, 1-3 quartets):

    SYNC:24h ID:8h FLAGS:8h Q1_TYPE:4h Q1_DATA:12d ... CRC:8h END:8h

Quartet types:
- 0: temperature, 3 nibbles BCD coded tenths of C plus 400 (e.g. 0x628 -> 22.8 C)
- 1: humidity, 3 nibbles BCD coded percent (e.g. 0x033 -> 33 %RH)
- 2: rain, 3 nibbles counter of contact closures (scale factor 0.518 mm)
- 3: wind, first nibble direction (x 22.5 for degrees), next two nibbles speed in 0.1 m/s
- 4: wind gust, 3 nibbles speed in 0.1 m/s

Flags:
- 0xc0: part of the sensor ID
- 0x20: acquisition phase
- 0x10: error, e.g. no wind sensor
- 0x08: low battery (from lacrosse_tx31u.c, not verified)
- 0x07: number of quartets

Without a wind sensor the error flag is set, wind speed is 0xfe and wind gust is 0x1fe.

See also http://www.g-romahn.de/ws1600/Datepakete_raw.txt

Test messages (Caz Yokoyama, acquisition phase):

    {152} aa aa 2d d4 a2 a5 05 72 10 58 20 00 38 00 40 00 fc 00 00
    -> ID:a2 flags:a5 temp:17.2C hum:58% rain:0.00mm wind:0.0km/h dir:180 gust:0.0km/h

Test messages (Caz Yokoyama, post-acquisition):

    {120} aa aa 2d d4 a2 83 10 72 20 1c 38 00 33 00 00
    -> ID:a2 flags:83 hum:72% rain:14.50mm wind:0.0km/h dir:67

    {104} aa aa 2d d4 a2 82 04 89 20 1c 70 00 00
    -> ID:a2 flags:82 temp:8.9C rain:14.50mm

    {88} aa aa 2d d4 a2 81 20 1c f7 00 00
    -> ID:a2 flags:81 wind:dir:180 speed:0.0km/h

Note: The older TX22U IT+ protocol described at nikseresht.com/blog/?p=99 uses a
different nibble-organized format with 8.621 kbps bit rate and no 0x2dd4 sync word.
That protocol is NOT compatible with this decoder.

An OOK variant of this protocol also exists (inverted polarity, 120 us bit width).
This is decoded by lacrosse_tx22uit_ook which uses OOK_PULSE_PCM + bit inversion.
*/

static int lacrosse_tx22uit_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // A leading 0xaa (part of the training sequence shown in this file's own
    // test messages, e.g. "aa aa 2d d4") distinguishes this from the LaCrosse
    // LTV-R1/R3/W1 family (lacrosse_r1.c), which shares the same "aa 2d d4"
    // tail but always precedes it with 0xd2 instead - otherwise this shorter
    // pattern also matches inside their sync word.
    uint8_t const preamble_pattern[] = {0xaa, 0xaa, 0x2d, 0xd4};

    data_t *data;
    uint8_t b[64], *p;
    uint32_t id;
    int flags, offset, size;
    int raw_temp = -1, humidity = -1, raw_speed = -1, raw_gust = -1, direction = -1;
    float temp_c, rain_mm = -1.0f, speed_kmh, wind_gust_kmh;

    offset = bitbuffer_search(bitbuffer, 0, 0,
            preamble_pattern, sizeof(preamble_pattern) * 8);

    if (offset >= bitbuffer->bits_per_row[0]) {
        decoder_log(decoder, 1, __func__, "Sync word not found");
        return DECODE_ABORT_EARLY;
    }

    offset += sizeof(preamble_pattern) * 8;
    size = bitbuffer->bits_per_row[0] - offset;
    if (size > (int)sizeof(b) * 8)
        size = sizeof(b) * 8;
    bitbuffer_extract_bytes(bitbuffer, 0, offset, b, size);
    size /= 8;

    // Message: ID(1), FLAGS(1), N*quartets(2*N), CRC(1), END(1)
    // CRC is over ID+FLAGS+N*quartets (2+2*N bytes)
    // Per the doc above, a genuine packet is either a full 5-quartet
    // acquisition-phase packet or a 1-3 quartet post-acquisition packet;
    // 4 quartets is not a documented format, so don't try it as a candidate
    // length - it only widens the surface for a coincidental CRC match.
    int quartets = 0;
    for (int n = 5; n >= 1; n--) {
        if (n == 4)
            continue;
        int data_len = 2 + 2 * n;
        if (data_len + 2 <= size && crc8(b, data_len, 0x31, 0x00) == b[data_len]) {
            quartets = n;
            break;
        }
    }
    if (!quartets) {
        return DECODE_FAIL_MIC;
    }

    size = 2 + 2 * quartets + 2;
    if (decoder->verbose)
        bitbuffer_print(bitbuffer);

    p = b;
    id = *p++;
    flags = *p++;
    int seen_types = 0;
    for (; p < &b[size] - 2; p += 2) {
        int qtype = *p >> 4;
        // Every quartet in a frame must have a distinct valid type (0..4).
        if (qtype > 4 || (seen_types & (1 << qtype))) {
            decoder_log(decoder, 2, __func__, "invalid or duplicate quartet type");
            return DECODE_FAIL_SANITY;
        }
        seen_types |= (1 << qtype);

        switch (qtype) {
        case 0:
            raw_temp = decode_3bcd(p);
            break;
        case 1:
            humidity = decode_3bcd(p);
            break;
        case 2:
            rain_mm = 0.5180f * decode_3nybble(p);
            break;
        case 3:
            direction = (*p & 0x0f) * 22.5;
            raw_speed = *(p + 1);
            break;
        case 4:
            raw_gust = decode_3nybble(p);
            break;
        }
    }

    // The error flag might have other causes, only omit the no sensor values
    if (flags & 0x10) {
        if (raw_speed == 0xfe) {
            raw_speed = -1;
            direction = -1;
        }
        if (raw_gust == 0x1fe) {
            raw_gust = -1;
        }
    }

    temp_c        = (raw_temp - 400) * 0.1f;
    speed_kmh     = raw_speed * 0.36f; // 0.1 m/s to km/h
    wind_gust_kmh = raw_gust * 0.36f;

    int valid_temp = -40.0f < temp_c && temp_c <= 70.0f;
    int valid_hum  = 0 < humidity && humidity <= 100;
    int valid_rain = 0.0f <= rain_mm && rain_mm <= (0xfff * 0.5180f);
    int valid_wind = 0.0f <= speed_kmh && speed_kmh <= 200.0f;
    int valid_gust = 0.0f <= wind_gust_kmh && wind_gust_kmh <= 200.0f;
    int valid_dir  = 0 <= direction && direction <= 360;

    if (!valid_temp && !valid_hum && !valid_rain && !valid_wind && !valid_gust) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",               NULL,         "LaCrosse-TX22UIT");
    data_int(data, "id",               "Sensor ID",      "%02x",       id);
    data_int(data, "flags",            "Flags",          "%02x",       flags);
    if (valid_temp) {
        data_dbl(data, "temperature_C",    "Temperature",    "%.1f C",     temp_c);
    }
    if (valid_hum) {
        data_int(data, "humidity",         "Humidity",       "%u %%",      humidity);
    }
    if (valid_rain) {
        data_dbl(data, "rain_mm",          "Rainfall",       "%.2f mm",    rain_mm);
    }
    if (valid_wind) {
        data_dbl(data, "wind_avg_km_h",    "Wind speed",     "%.1f km/h",  speed_kmh);
    }
    if (valid_gust) {
        data_dbl(data, "wind_gust_km_h",   "Wind gust",      "%.1f km/h",  wind_gust_kmh);
    }
    if (valid_dir) {
        data_int(data, "wind_dir_deg",     "Wind direction", NULL,         direction);
    }
    data_str(data, "mic",              "Integrity",      NULL,         "CRC");

    decoder_output_data(decoder, data);
    return 1;
}

/**
@sa lacrosse_tx22uit_decode()
*/
static int lacrosse_tx22uit_fsk_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    return lacrosse_tx22uit_decode(decoder, bitbuffer);
}

/**
@sa lacrosse_tx22uit_decode()
*/
static int lacrosse_tx22uit_ook_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    bitbuffer_invert(bitbuffer);
    return lacrosse_tx22uit_decode(decoder, bitbuffer);
}

static char const *const output_fields[] = {
        "model",
        "id",
        "flags",
        "temperature_C",
        "humidity",
        "rain_mm",
        "wind_avg_km_h",
        "wind_gust_km_h",
        "wind_dir_deg",
        "mic",
        NULL,
};

r_device const lacrosse_tx22uit = {
        .name        = "LaCrosse Technology TX22U-IT",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 116,
        .long_width  = 116,
        .reset_limit = 5900,
        .decode_fn   = &lacrosse_tx22uit_fsk_decode,
        .fields      = output_fields,
};

r_device const lacrosse_tx22uit_ook = {
        .name        = "LaCrosse Technology TX22U-IT (OOK)",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 120,
        .long_width  = 120,
        .reset_limit = 5000,
        .decode_fn   = &lacrosse_tx22uit_ook_decode,
        .fields      = output_fields,
};
