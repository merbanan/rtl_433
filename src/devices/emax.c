/** @file
    First version was for Altronics X7064 temperature and humidity sensor.
    Then updated by Profboc75 with Optex 990040 (Emax full Weather station rain gauge/wind speed/wind direction ... ref EM3390W6 )

    Copyright (C) 2022 Christian W. Zuckschwerdt <zany@triq.net>
    based on protocol decoding by Thomas White

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Fuzhou Emax Electronic W6 Professional Weather Station.
Rebrand and devices decoded :
- Emax W6 / WEC-W6 / 3390TX W6 / EM3390W6 / EM3551H
- Altronics x7063/4
- Altronics x7064A, #3463, different temp coding and another checksum
- Optex 990040 / 990050 / 990051 / SM-040
- Infactory FWS-1200
- Newentor Q9
- Otio Weather Station Pro La Surprenante 810025
- Orium Pro Atlanta 13093, Helios 13123
- Protmex PT3390A
- Jula Marquant 014331 weather station /014332 temp hum sensor
- TechniSat IMETEO X6 76-4924-00 weather station without UV/LUX/Gust  #2753
- Auriol Weather Station With Multisensor HG11911
- LaCrosse Technology WS6262 weather station, sensor WSTX62TY (temperature in C not F)  #3199

S.a. issue #2000 #2299 #2326 #2375 PR #2300 #2346 #2374 #3463

- Likely a rebranded device, sold by Altronics
- Data length is 32 bytes with a preamble of 10 bytes (33 bytes for Rain/Wind Station)

Data Layout:

    // That fits nicely: aaa16e95 a3 8a ae 2d is channel 1, id 6e95, temp 38e (=910, 1 F, -17.2 C), hum 2d (=45).

Temp/Hum Sensor :

    Byte Position   0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33
    Layout         AA MC II IF AT TA AT HH AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA SS AA 00
                             |
       Flag bit position  4 3 2 1
                          B P M M

default empty value = 0xAA

- M: (4 bit) Sensor model type, = 0xA if Temp/Hum Sensor or = 0x0 if Weather Rain/Wind station
- C: (4 bit) channel ( = 4 for Weather Rain/wind station)
- I:(12 bit) ID
- B: (1 bit) Battery low flag
- P: (1 bit) TX pairing button pressed flag
- M: (2 bit) subtype model flags,  0b01 = X7063/X7064/990040/SM-40, 0b11 = X7064A, 0x10 = Weather station
- T:(12 bit) temperature, if subtype 0b01, in F, offset 900, scale 10, if subtype 0b11, in C, offset 500, scale 10
- H: (8 bit) humidity %
- A: (4 bit) fixed values of 0xA
- S: (8 bit) checksum, sum of the 31 byte & 0xff, except subtype 0b11, same sum formula but offset 0x9A

Raw data sample:

    FF FF AA AA AA AA AA CA CA 54
    AA A1 6E 95 A6 BA A5 3B AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA AA D4
    AA 00 0

Format string:

    12h CH:4h ID:12h FLAGS:4b TEMP:4x4h4h4x4x4h HUM:8d 184h CHKSUM:8h 8x

Decoded example:

    aaa CH:1 ID:6e9 FLAGS:0101 TEMP:6b5 HUM:059 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa CHKSUM:d4 000


Emax Rain / Wind speed / Wind Direction / Temp / Hum / UV / Lux

Weather Rain/Wind station : humidity not at same byte position as temp/hum sensor.
- With UV Lux without Wind Gust
    AA KC II IF 0T TT HH 0W WW 0D DD RR RR UU LL LL 04 05 06 07 08 09 10 11 12 13 14 15 16 17 xx SS yy
- Without UV LUX Wind Gust
    AA KC II IF 0T TT HH 0W WW 0D DD RR RR D9 01 01 04 05 06 07 08 09 10 11 12 13 14 15 16 17 xx SS yy
- Without UV / Lux , with Wind Gust
    AA KC II IF 0T TT HH 0W WW 0D DD RR RR ?0 01 01 GG 04 05 06 07 08 09 10 11 12 13 14 15 16 xx SS yy
- With UV / Lux and Wind Gust (LaCrosse WS6262 WSTX62TY sensor, temperature in C not F)
    AA KC II IF 0T TT HH 0W WW 0D DD RR RR UU LL LL GG 05 06 07 08 09 10 11 12 13 14 15 16 17 xx SS yy

default empty/null = 0x01 => value = 0

The last two layouts both end their filler sequence at byte 29 == 0x16
and are told apart by the subtype bits and bytes 14-15: EM3551H always has
the fixed 0x01 0x01 placeholder there (no UV/Lux data in this layout), while the
LaCrosse WS6262 has real UV/Lux data in those bytes. At night (0 lux) the WS6262
also sends 0x01 0x01, but its subtype bits are 0b11 (temperature in C), where the
EM3551H has 0b01 (temperature in F). See
merbanan/rtl_433#3199.

- K: (4 bit) Kind of device, = A if Temp/Hum Sensor or = 0 if Weather Rain/Wind station
- C: (4 bit) channel ( = 4 for Weather Rain/wind station)
- I: (12 bit) ID
- F: (4 bit) Flags: B P M M, B = Bat Low, P = TX pairing pressed, MM = 2 bit Subtype model, 0b10 for Weather station
- T: (12 bit) temperature in F, offset 900, scale 10
- H: (8 bit) humidity %
- R: (16) Rain
- W: (12) Wind speed
- D: (9 bit) Wind Direction
- U: (5 bit) UV index
- L: (1 + 15 bit) Lux value, if first bit = 1 , then x 10 the rest.
- G: (8 bit) Wind Gust
- ?: unknown
- A: (4 bit) fixed values of 0xA
- 0: (4 bit) fixed values of 0x0
- xx: incremental value each tx
- yy: incremental value each tx yy = xx + 1
- S: (8 bit) checksum

Raw Data:

    ff ff 80 00 aa aa aa aa aa ca ca 54
    aa 04 59 41 06 1f 42 01 01 01 81 01 16 01 01 01 04 05 06 07 08 09 10 11 12 13 14 15 16 17 9d ad 9e
    0000

Format string:

    8h K:4h CH:4h ID:12h Flags:4b 4h Temp:12h Hum:8h 4h Wind:12h 4h Direction: 12h Rain: 16h 4h UV:4h Lux:16h  112h xx:8d CHKSUM:8h

Decoded example:

    aa KD:0 CH:4 ID:594 FLAGS:0001 0 TEMP:61f (66.7F) HUM:42 (66%) Wind: 101 ( = 000 * 0.2 = 0 kmh) 0 Direction: 181 ( = 080 = 128°) Rain: 0116 ( 0015 * 0.2  = 4.2 mm) 0 UV: 1 (0 UV) Lux: 0101 (0 Lux) 04 05 ...16 17 xx:9d CHKSUM:ad yy:9e

*/

#define EMAX_MESSAGE_BITLEN     264   //33 * 8

static int emax_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // full preamble is ffffaaaaaaaaaacaca54
    uint8_t const preamble_pattern[] = {0xaa, 0xaa, 0xca, 0xca, 0x54};

    // Because of a gap false positive if LUX at max for weather station, only single row to be analyzed with expected 3 repeats inside the data.
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    int ret = 0;
    int pos = 0;
    while ((pos = bitbuffer_search(bitbuffer, 0, pos, preamble_pattern, sizeof(preamble_pattern) * 8)) + EMAX_MESSAGE_BITLEN <= bitbuffer->bits_per_row[0]) {

        if (pos >= bitbuffer->bits_per_row[0]) {
            decoder_log(decoder, 2, __func__, "Preamble not found");
            ret = DECODE_ABORT_EARLY;
            continue;
        }
        decoder_logf(decoder, 2, __func__, "Found Emax preamble pos: %d", pos);

        pos += sizeof(preamble_pattern) * 8;
        // we expect at least 32 bytes
        if (pos + 32 * 8 > bitbuffer->bits_per_row[0]) {
            decoder_log(decoder, 2, __func__, "Length check fail");
            ret = DECODE_ABORT_LENGTH;
            continue;
        }
        uint8_t b[32] = {0};
        bitbuffer_extract_bytes(bitbuffer, 0, pos, b, sizeof(b) * 8);

        int kind    = ((b[1] & 0xf0) >> 4);
        int subtype = b[3] & 0x03;

        // verify checksum, 2 formulas, depends on the subtype model
        int checksum = add_bytes(b, 31);
        if (kind != 0 && subtype == 0x3) { // same formula but 0x9A offset for Altronics-X7064A model only
            checksum -= 0x9A;
        }
        if ((checksum & 0xff) != b[31]) {
            decoder_log(decoder, 2, __func__, "Checksum fail");
            ret = DECODE_FAIL_MIC;
            continue;
        }

        int channel     = (b[1] & 0x0f);
        int id          = (b[2] << 4) | (b[3] >> 4);
        int battery_low = (b[3] & 0x08);
        int pairing     = (b[3] & 0x04);

        // depend if external temp/hum sensor or Weather rain/wind station the values are not decode the same
        float temp_f = 0;
        float temp_c = 0;

        if (kind != 0) {  // if not Rain/Wind ... sensor

            int temp_raw    = ((b[4] & 0x0f) << 8) | (b[5] & 0xf0) | (b[6] & 0x0f); // weird format
            if (subtype == 0x1) {
                temp_f    = (temp_raw - 900) * 0.1f;
            }
            if (subtype == 0x3) {
                temp_c    = (temp_raw - 500) * 0.1f;
            }
            int humidity    = b[7];

            /* clang-format off */
            data_t *data = data_new();
            if (subtype == 0x1) {
                data_str(data, "model",            "",                 NULL,         "Altronics-X7064");
            }
            if (subtype == 0x3) {
                data_str(data, "model",            "",                 NULL,         "Altronics-X7064A");
            }
            data_int(data, "id",               "",                 "%03x",       id);
            data_int(data, "channel",          "Channel",          NULL,         channel);
            data_int(data, "battery_ok",       "Battery_OK",       NULL,         !battery_low);
            if (subtype == 0x1) {
                data_dbl(data, "temperature_F",    "Temperature",      "%.1f F",     temp_f);
            }
            if (subtype == 0x3) {
                data_dbl(data, "temperature_C",    "Temperature",      "%.1f C",     temp_c);
            }
            data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
            if (pairing) {
                data_int(data, "pairing",          "Pairing",          NULL,         !!pairing);
            }
            data_str(data, "mic",              "Integrity",        NULL,         "CHECKSUM");
            /* clang-format on */

            decoder_output_data(decoder, data);
            return 1;
        }
        else {  // if Rain/Wind sensor

            int temp_raw      = ((b[4] & 0x0f) << 8) | (b[5]); // weird format
            temp_f      = (temp_raw - 900) * 0.1f;
            int humidity      = b[6];
            int wind_raw      = (((b[7] - 1) & 0xff) << 8) | ((b[8] - 1) & 0xff);   // need to remove 1 from byte , 0x01 - 1 = 0 , 0x02 - 1 = 1 ... 0xff -1 = 254 , 0x00 - 1 = 255.
            float speed_kmh   = wind_raw * 0.2f;
            int direction_deg = (((b[9] - 1) & 0x0f) << 8) | ((b[10] - 1) & 0xff);
            int rain_raw      = (((b[11] - 1) & 0xff) << 8) | ((b[12] - 1) & 0xff);
            float rain_mm     = rain_raw * 0.2f;

            if (b[29] == 0x17) {                               // with UV/Lux, without Wind Gust
                int uv_index      = (b[13] - 1) & 0x1f;
                int lux_14        = (b[14] - 1) & 0xFF;
                int lux_15        = (b[15] - 1) & 0xFF;
                int lux_multi     = ((lux_14 & 0x80) >> 7);
                int light_lux     = ((lux_14 & 0x7f) << 8) | (lux_15);
                if (lux_multi == 1) {
                    light_lux = light_lux * 10;
                }
                int tag           = ((b[13] - 1) & 0xC0)>>6;  // if tag = 3 = model IMETEO X6 without UV and LUX #2753
                /* clang-format off */
                data_t *data = data_new();
                if (tag !=3) {
                    data_str(data, "model",            "",                 NULL,         "Emax-W6");
                }
                if (tag ==3) {
                    data_str(data, "model",            "",                 NULL,         "IMETEO-X6");
                }
                data_int(data, "id",               "",                 "%03x",       id);
                data_int(data, "channel",          "Channel",          NULL,         channel);
                data_int(data, "battery_ok",       "Battery_OK",       NULL,         !battery_low);
                data_dbl(data, "temperature_F",    "Temperature",      "%.1f F",     temp_f);
                data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
                data_dbl(data, "wind_avg_km_h",    "Wind avg speed",   "%.1f km/h",  speed_kmh);
                data_int(data, "wind_dir_deg",     "Wind Direction",   NULL,         direction_deg);
                data_dbl(data, "rain_mm",          "Total rainfall",   "%.1f mm",    rain_mm);
                if (tag !=3) {
                    data_dbl(data, "uvi",              "UV Index",         "%.0f",       (double)uv_index);
                }
                if (tag !=3) {
                    data_int(data, "light_lux",        "Lux",              "%u",         light_lux);
                }
                if (pairing) {
                    data_int(data, "pairing",          "Pairing?",         NULL,         !!pairing);
                }
                data_str(data, "mic",              "Integrity",        NULL,         "CHECKSUM");
                /* clang-format on */

                decoder_output_data(decoder, data);
                return 1;
            }
            // A WS6262 (subtype 0b11, temperature in C) also sends 0x01 0x01 in bytes 14-15 when its light
            // sensor reads 0 lux (at night), so only a non-Celsius subtype can be an EM3551H.
            if (b[29] == 0x16 && subtype != 0x3 && b[14] == 0x01 && b[15] == 0x01) { //without UV/Lux with Wind Gust
                float gust_kmh = b[16] / 1.5f;
                /* clang-format off */
                data_t *data = data_new();
                data_str(data, "model",            "",                 NULL,         "Emax-EM3551H");
                data_int(data, "id",               "",                 "%03x",       id);
                data_int(data, "channel",          "Channel",          NULL,         channel);
                data_int(data, "battery_ok",       "Battery_OK",       NULL,         !battery_low);
                data_dbl(data, "temperature_F",    "Temperature",      "%.1f F",     temp_f);
                data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
                data_dbl(data, "wind_avg_km_h",    "Wind avg speed",   "%.1f km/h",  speed_kmh);
                data_dbl(data, "wind_max_km_h",    "Wind max speed",   "%.1f km/h",  gust_kmh);
                data_int(data, "wind_dir_deg",     "Wind Direction",   NULL,         direction_deg);
                data_dbl(data, "rain_mm",          "Total rainfall",   "%.1f mm",    rain_mm);
                if (pairing) {
                    data_int(data, "pairing",          "Pairing?",         NULL,         !!pairing);
                }
                data_str(data, "mic",              "Integrity",        NULL,         "CHECKSUM");
                /* clang-format on */

                decoder_output_data(decoder, data);
                return 1;
            }
            if (b[29] == 0x16) {                               // with UV/Lux and Wind Gust (LaCrosse WS6262)
                temp_c         = (temp_raw - 500) * 0.1f;
                float gust_kmh = b[16] / 1.5f;
                int uv_index   = (b[13] - 1) & 0x1f;
                int lux_14     = (b[14] - 1) & 0xff;
                int lux_15     = (b[15] - 1) & 0xff;
                int lux_multi  = ((lux_14 & 0x80) >> 7);
                int light_lux  = ((lux_14 & 0x7f) << 8) | (lux_15);
                if (lux_multi == 1) {
                    light_lux = light_lux * 10;
                }
                /* clang-format off */
                data_t *data = data_new();
                data_str(data, "model",            "",                 NULL,         "Lacrosse-WS6262");
                data_int(data, "id",               "",                 "%03x",       id);
                data_int(data, "channel",          "Channel",          NULL,         channel);
                data_int(data, "battery_ok",       "Battery_OK",       NULL,         !battery_low);
                data_dbl(data, "temperature_C",    "Temperature",      "%.1f C",     temp_c);
                data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
                data_dbl(data, "wind_avg_km_h",    "Wind avg speed",   "%.1f km/h",  speed_kmh);
                data_dbl(data, "wind_max_km_h",    "Wind max speed",   "%.1f km/h",  gust_kmh);
                data_int(data, "wind_dir_deg",     "Wind Direction",   NULL,         direction_deg);
                data_dbl(data, "rain_mm",          "Total rainfall",   "%.1f mm",    rain_mm);
                data_dbl(data, "uvi",              "UV Index",         "%.0f",       (double)uv_index);
                data_int(data, "light_lux",        "Lux",              "%u",         light_lux);
                if (pairing) {
                    data_int(data, "pairing",          "Pairing?",         NULL,         !!pairing);
                }
                data_str(data, "mic",              "Integrity",        NULL,         "CHECKSUM");
                /* clang-format on */

                decoder_output_data(decoder, data);
                return 1;
            }
        }
        pos += EMAX_MESSAGE_BITLEN;
    }
    return ret;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "channel",
        "battery_ok",
        "temperature_F",
        "temperature_C",
        "humidity",
        "wind_avg_km_h",
        "wind_max_km_h",
        "rain_mm",
        "wind_dir_deg",
        "uvi",
        "light_lux",
        "pairing",
        "mic",
        NULL,
};

r_device const emax = {
        .name        = "Emax W6, rebrand Altronics x7063/4/x7064A, Optex 990040/50/51, Orium 13093/13123, Infactory FWS-1200, Newentor Q9, Otio 810025, Protmex PT3390A, Jula Marquant 014331/32, TechniSat IMETEO X6 76-4924-00, Weather Station or temperature/humidity sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 90,
        .long_width  = 90,
        .reset_limit = 9000,
        .decode_fn   = &emax_decode,
        .fields      = output_fields,
};
