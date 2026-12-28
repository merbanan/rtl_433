/** @file
    Fine Offset Electronics sensor protocol.

    Copyright (C) 2017 Tommy Vestermark
    Enhanced (C) 2019 Christian W. Zuckschwerdt <zany@triq.net>
    Added WH51 Soil Moisture Sensor (C) 2019 Marco Di Leo

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Fine Offset Electronics WH2 Temperature/Humidity sensor protocol.

- Fine Offset Electronics WH2 Temperature/Humidity sensor,
- also Agimex Rosenborg 66796 (sold in Denmark), collides with WH5,
- also ClimeMET CM9088 (Sold in UK),
- also TFA Dostmann/Wertheim 30.3157 (Temperature only!) (sold in Germany).

The sensor sends two identical packages of 48 bits each ~48s. The bits are PWM modulated with On Off Keying.

The data is grouped in 6 bytes / 12 nibbles.

    [pre] [pre] [type] [id] [id] [temp] [temp] [temp] [humi] [humi] [crc] [crc]

There is an extra checksum byte (after the CRC) in WH2A messages:
b[5] == b[0]+b[1]+b[2]+b[3]+b[4] (mod 256).

- pre is always 0xFF
- type is always 0x4 (may be different for different sensor type?)
- id is a random id that is generated when the sensor starts
- temp is 12 bit signed magnitude scaled by 10 celsius
- humi is 8 bit relative humidity percentage

Based on reverse engineering with gnu-radio and the nice article here:
http://lucsmall.com/2012/04/29/weather-station-hacking-part-2/

Also TFA Dostmann 30.3225.10 (the outdoor temperature sensor of the
"Rainman" rain gauge kit, 30.3004), which shares the exact same 55-bit
0xFE-preamble wire format as WH2A but is temperature-only. It sets the
humidity byte to a fixed 0xFF (no humidity) and uses a different, WH5-
style temperature encoding (unsigned, offset by 40, scaled by 10) rather
than WH2A's signed magnitude; the top bit of the 12-bit temperature field
is repurposed as a low-battery indicator instead of a sign bit. Confirmed
against 100 real messages and the checksum above in
https://github.com/merbanan/rtl_433/issues/1759 -- the humidity==0xFF
byte is a reliable discriminator since real WH2A units always report a
plausible 0-100% humidity there.
*/
#define MODEL_WH2 2
#define MODEL_WH2A 3
#define MODEL_WH5 5
#define MODEL_TP 7
#define MODEL_TFA303225 8
static int fineoffset_WH2_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    bitrow_t *bb = bitbuffer->bb;
    uint8_t b[6] = {0};

    int model_num;
    if (bitbuffer->bits_per_row[0] == 48 &&
            bb[0][0] == 0xFF) { // WH2
        bitbuffer_extract_bytes(bitbuffer, 0, 8, b, 40);
        model_num = MODEL_WH2;

    }
    else if (bitbuffer->bits_per_row[0] == 55 &&
            bb[0][0] == 0xFE) { // WH2A, TFA-303225
        bitbuffer_extract_bytes(bitbuffer, 0, 7, b, 48);
        // TFA-303225 is temperature-only and always sets the humidity byte
        // to 0xFF; a real WH2A always reports a plausible 0-100% humidity.
        model_num = b[3] == 0xff ? MODEL_TFA303225 : MODEL_WH2A;

    }
    else if (bitbuffer->bits_per_row[0] == 47 &&
            bb[0][0] == 0xFE) { // WH5
        bitbuffer_extract_bytes(bitbuffer, 0, 7, b, 40);
        model_num = MODEL_WH5;
        // Note: this could also be a Rosenborg-66796
    }
    else if (bitbuffer->bits_per_row[0] == 49 &&
            bb[0][0] == 0xFF && (bb[0][1] & 0x80) == 0x80) { // Telldus
        bitbuffer_extract_bytes(bitbuffer, 0, 9, b, 40);
        model_num = MODEL_TP;

    }
    else {
        return DECODE_ABORT_LENGTH;
    }

    // Validate package
    if (b[4] != crc8(&b[0], 4, 0x31, 0)) { // x8 + x5 + x4 + 1 (x8 is implicit)
        return DECODE_FAIL_MIC;
    }

    if (model_num == MODEL_TFA303225 && (add_bytes(b, 5) & 0xff) != b[5]) {
        return DECODE_FAIL_MIC;
    }

    // Nibble 2 contains type, must be 0x04 -- or is this a (battery) flag maybe? please report.
    int type = b[0] >> 4;
    if (type != 4) {
        decoder_logf(decoder, 1, __func__, "Unknown type: (%d) %d", model_num, type);
        return DECODE_FAIL_SANITY;
    }

    // Nibble 3,4 contains id
    int id = ((b[0]&0x0F) << 4) | ((b[1]&0xF0) >> 4);

    // Nibble 5,6,7 contains 12 bits of temperature
    int temp = ((b[1] & 0x0F) << 8) | b[2];
    int low_battery = 0;
    if (model_num == MODEL_TFA303225) {
        // The top bit is a low-battery indicator, not part of the magnitude.
        low_battery = (temp & 0x800) != 0;
        temp &= 0x7FF;
        // The temperature is unsigned offset by 40 C and scaled by 10
        temp -= 400;
    }
    else if (model_num == MODEL_WH5) {
        // The temperature is unsigned offset by 40 C and scaled by 10
        temp -= 400;
    }
    else { // WH2, Telldus, WH2A
        // The temperature is signed magnitude and scaled by 10
        if (temp & 0x800) {
            temp &= 0x7FF; // remove sign bit
            temp = -temp; // reverse magnitude
        }
    }
    float temperature = temp * 0.1f;

    // WH5 shares its exact wire format (47 bits, 0xFE preamble, same CRC-8)
    // with the disabled-by-default Rosenborg-66796 decoder, differing only
    // in temperature encoding (unsigned+offset vs signed-magnitude); a real
    // Rosenborg capture (tests/fineoffset/fineoffset_wh2/02) decodes here as
    // a wildly implausible 173.3 C. Reject implausible temperatures for WH5
    // as an independent filter for that overlap.
    if (model_num == MODEL_WH5 && (temperature < -40.0f || temperature > 60.0f)) {
        decoder_logf(decoder, 2, __func__, "implausible temperature: %.1f C", (double)temperature);
        return DECODE_FAIL_SANITY;
    }

    // Nibble 8,9 contains humidity
    int humidity = b[3];

    /* clang-format off */
    data_t *data = data_new();
    if (model_num == MODEL_WH2) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH2");
    }
    if (model_num == MODEL_WH2A) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH2A");
    }
    if (model_num == MODEL_WH5) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH5");
    }
    if (model_num == MODEL_TP) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-TelldusProove");
    }
    if (model_num == MODEL_TFA303225) {
        data_str(data, "model",            "",             NULL,         "TFA-303225");
    }
    data_int(data, "id",               "ID",           NULL,         id);
    if (model_num == MODEL_TFA303225) {
        data_int(data, "battery_ok",       "Battery",      NULL,         !low_battery);
    }
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    if (humidity != 0xff) {
        data_int(data, "humidity",         "Humidity",     "%u %%",      humidity);
    }
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Agimex Rosenborg 66796 (sold in Denmark), collides with WH5 (WH2 variant).

The sensor sends two identical packages of 47 bits each ~48s. The bits are PWM modulated with On Off Keying.

The data is grouped in 6 bytes / 12 nibbles.

    [pre] [pre] [type] [id] [id] [temp] [temp] [temp] [humi] [humi] [crc] [crc]

- pre is always 0xFE (7 bits)
- type is always 0x4 (may be different for different sensor type?)
- id is a random id that is generated when the sensor starts
- temp is 12 bit signed magnitude scaled by 10 celsius
- humi is 8 bit relative humidity percentage
*/
static int fineoffset_WH5RB_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    bitrow_t *bb = bitbuffer->bb;

    if (bitbuffer->bits_per_row[0] != 47 || bb[0][0] != 0xFE) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[6] = {0};
    bitbuffer_extract_bytes(bitbuffer, 0, 7, b, 40);

    // Validate package
    if (b[4] != crc8(&b[0], 4, 0x31, 0)) { // x8 + x5 + x4 + 1 (x8 is implicit)
        return DECODE_FAIL_MIC;
    }

    // Nibble 2 contains type, must be 0x04 -- or is this a (battery) flag maybe? please report.
    int type = b[0] >> 4;
    if (type != 4) {
        decoder_logf(decoder, 1, __func__, "Unknown type: (%d)", type);
        return DECODE_FAIL_SANITY;
    }

    // Nibble 3,4 contains id
    int id = ((b[0] & 0x0F) << 4) | ((b[1] & 0xF0) >> 4);

    // Nibble 5,6,7 contains 12 bits of temperature
    int temp_raw = ((b[1] & 0x0F) << 8) | b[2];
    // The temperature is signed magnitude and scaled by 10
    if (temp_raw & 0x800) {
        temp_raw &= 0x7FF; // remove sign bit
        temp_raw = -temp_raw;  // reverse magnitude
    }
    float temperature = temp_raw * 0.1f;

    // Nibble 8,9 contains humidity
    int humidity = b[3];

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",             NULL,         "Rosenborg-66796");
    data_int(data, "id",               "ID",           NULL,         id);
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    if (humidity != 0xff) {
        data_int(data, "humidity",         "Humidity",     "%u %%",      humidity);
    }
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Fine Offset Electronics WH24, WH65, HP1000 and derivatives Temperature/Humidity/Pressure sensor protocol.

Also: Misol WS2320 (rebranded WH65, 433MHz)

Note the WH65 and WS69 come in three variants: A, B, C, where the characters A, B and C stand for the transmission frequency,
A: 868 MHz, B: 915 MHz and C (or nothing): 433 MHz.
The first WH65 analyzed was 915 MHz that way it's named WH65B in some places here.

The sensor sends a package each ~16 s with a width of ~11 ms. The bits are PCM modulated with Frequency Shift Keying.

Example:

         [00] {196} d5 55 55 55 55 16 ea 12 5f 85 71 03 27 04 01 00 25 00 00 80 00 00 47 83 9
      aligned {199} 1aa aa aa aa aa 2d d4 24 bf 0a e2 06 4e 08 02 00 4a 00 01 00 00 00 8f 07 2
    Payload:                              FF II DD VT TT HH WW GG RR RR UU UU LL LL LL CC BB
    Reading: id: 191, temp: 11.8 C, humidity: 78 %, wind_dir 266 deg, wind_speed: 1.12 m/s, gust_speed 2.24 m/s, rainfall: 22.2 mm

The WH65 sends the same data with a slightly longer preamble and postamble:

            {209} 55 55 55 55 55 51 6e a1 22 83 3f 14 3a 08 00 00 00 08 00 10 00 00 04 60 a1 00 8
    aligned  {208} a aa aa aa aa aa 2d d4 24 50 67 e2 87 41 00 00 00 01 00 02 00 00 00 8c 14 20 1
    Payload:                              FF II DD VT TT HH WW GG RR RR UU UU LL LL LL CC BB

- Preamble:  aa aa aa aa aa
- Sync word: 2d d4
- Payload:   FF II DD VT TT HH WW GG RR RR UU UU LL LL LL CC BB

- F: 8 bit Family Code, fixed 0x24
- I: 8 bit Sensor ID, set on battery change
- D: 8 bit Wind direction
- V: 4 bit Various bits, D11S, wind dir 8th bit, wind speed 8th bit
- B: 1 bit low battery indicator
- T: 11 bit Temperature (+40*10), top bit is low battery flag
- H: 8 bit Humidity
- W: 8 bit Wind speed
- G: 8 bit Gust speed
- R: 16 bit rainfall counter
- U: 16 bit UV value
- L: 24 bit light value
- C: 8 bit CRC checksum of the 15 data bytes
- B: 8 bit Bitsum (sum without carry, XOR) of the 16 data bytes

There are two hardware editions of the WS69 -- older ones with a 4 bit sensor ID, newer ones with a 8 bit sensor ID.
The 8 bit sensor ID is needed for the console to process a potential additional pressure sensor (the default sensor
is T&H whereas a T&HP sensor is also possible now).

Note factory reset or hardware reset (i.e. rain counter reset) needs a cold start from depleted battery and super-capacitor.

The WS69 sends the same data with additional 8 bytes (6 bytes plus CRC and SUM):

    {263}aaaaaaaaaaa 2dd4 241c8801ca63000000330000000000 acd5 01ff ffff 002f 835a 0
    {263}aaaaaaaaaaa 2dd4 241c5981b06304010033000000001e 8e11 01ff ffff 002f 96e5 0
    {263}aaaaaaaaaaa 2dd4 241c5981b06304000033000000001e c749 01ff ffff 002f 9857 0
    {263}aaaaaaaaaaa 2dd4 241c5981b06303000033000000001e 9f20 01ff ffff 002f df4c 0
    {263}aaaaaaaaaaa 2dd4 241c5981b06302000033000000001e 2aaa 01ff ffff 002f 5fe0 0
    {263}aaaaaaaaaaa 2dd4 241c5981b063000000330000000014 aa1e 01ff ffff 002f b41a 0

Pressure data:
Found by \@Gyvate108
Bytes 17-19 with 17 bits (0-16); Byte 19, Byte 18 and 1st bit (0) of Byte 17.
Byte 20 is the pressure data checksum. There are two checksums: 1st is Byte 16 (Bytes 0-15) and 2nd is Byte 24 (Bytes 0-23)
Full payload length: 25 Bytes
When the pressure module is not present, the value provided will be 0x1FFFF, correct local pressure (ABS) is value/100 in hPa.

The WS69 also seems to sends another type of packet, 100 us FSK PCM, that has not been analyzed:

    5555 5555 d395 d395 d90a ba0b 5cb7 1d

    rtl_433 -f 868.2M -s 1000k -Y minmax -R 0 -X 'n=name,m=FSK_PCM,s=100,l=100,r=3000,preamble=d395d395'
 */
#define MODEL_WH24 24 /* internal identifier for model WH24, family code is always 0x24 */
#define MODEL_WH65 65 /* internal identifier for model WH65, family code is always 0x24 */
#define MODEL_WS69 69 /* internal identifier for model WS69, family code is always 0x24 */
static int fineoffset_WH24_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t const preamble[] = {0xAA, 0x2D, 0xD4}; // part of preamble and sync word
    uint8_t b[17 + 8]; // aligned packet data, 17 bytes general, 25 bytes for WS69
    unsigned bit_offset;
    int type;

    // Validate package, WH24 nominal size is 196 bit periods, WH65 is 209 bit periods, WS69 is 260 bits.
    if (bitbuffer->bits_per_row[0] < 190 || bitbuffer->bits_per_row[0] > 268) {
        decoder_logf(decoder, 1, __func__, "wrong package size %u", bitbuffer->bits_per_row[0]);
        return DECODE_ABORT_LENGTH;
    }

    // Find a data package and extract data buffer
    bit_offset = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (bit_offset + 17 * 8 > bitbuffer->bits_per_row[0]) { // Did not find a big enough package
        decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "short package. Header index: %u", bit_offset);
        return DECODE_ABORT_LENGTH;
    }

    // Classification heuristics
    if (bitbuffer->bits_per_row[0] - bit_offset - 17 * 8 < 8) {
        // WH24 has up to 57 bits until the end of the sync word, a WH65 with a cut off postamble 60 or more
        if (bit_offset < 59) {
            type = MODEL_WH24; // nominal 3 bits postamble
        }
        else {
            type = MODEL_WH65;
        }
    }
    else {
        type = MODEL_WH65; // nominal 12 bits postamble
    }
    if (bitbuffer->bits_per_row[0] > 215) { // minimum 27*8=216
        // we could also check the extra 6 bytes plus crc and sum.
        type = MODEL_WS69; // nominal 260 bits
    }

    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, b, 25 * 8);

    decoder_logf_bitrow(decoder, 1, __func__, b, 25 * 8, "Raw @ bit_offset [%u]", bit_offset);

    if (b[0] != 0x24) { // Check for family code 0x24
        decoder_logf(decoder, 1, __func__, "unknown family code: 0x%02x", b[0]);
        return DECODE_FAIL_SANITY;
    }

    // Verify checksum, same as other FO Stations: Reverse 1Wire CRC (poly 0x131)
    uint8_t crc = crc8(b, 16, 0x31, 0x00);
    uint8_t sum = add_bytes(b, 16);
    if (crc != 0 || sum != b[16]) {
        decoder_logf(decoder, 1, __func__, "Checksum error: %02x %02x", crc, sum);
        return DECODE_FAIL_MIC;
    }

    float pressure_hpa = -1.0f;
    if (type == MODEL_WS69) {
        int pressure_raw = b[17] << 16 | b[18] << 8 | b[19]; // 0x01ffff if invalid

        uint8_t p_crc = crc8(b, 24, 0x31, 0x00);
        uint8_t p_sum = add_bytes(b, 24);
        if (p_crc != 0 || p_sum != b[24]) {
            decoder_logf(decoder, 1, __func__, "Checksum error in pressure: %02x %02x", p_crc, p_sum);
        } else if (pressure_raw < 0x01ffff) {
            pressure_hpa = pressure_raw * 0.01f;
        }
    }

    // Decode data
    int id              = b[1];                      // changes on battery change
    int wind_dir        = b[2] | (b[3] & 0x80) << 1; // range 0-359 deg, 0x1ff if invalid
    int low_battery     = (b[3] & 0x08) >> 3;
    int temp_raw        = (b[3] & 0x07) << 8 | b[4]; // 0x7ff if invalid
    float temperature   = (temp_raw - 400) * 0.1f; // range -40.0-60.0 C
    int humidity        = b[5];                      // 0xff if invalid
    int wind_speed_raw  = b[6] | (b[3] & 0x10) << 4; // 0x1ff if invalid
    float wind_speed_factor, rain_cup_count;
    // Wind speed factor is 1.12 m/s (1.19 per specs?) for WH24, 0.51 m/s for WH65
    // Rain cup each count is 0.3mm for WH24, 0.01inch (0.254mm) for WH65
    if (type == MODEL_WH24) { // WH24
        wind_speed_factor = 1.12f;
        rain_cup_count = 0.3f;
    } else { // WH65
        wind_speed_factor = 0.51f;
        rain_cup_count = 0.254f;
    }
    // Wind speed is scaled by 8, wind speed = raw / 8 * 1.12 m/s (0.51 for WH65)
    float wind_speed_ms = wind_speed_raw * 0.125f * wind_speed_factor;
    int gust_speed_raw  = b[7];             // 0xff if invalid
    // Wind gust is unscaled, multiply by wind speed factor 1.12 m/s
    float gust_speed_ms = gust_speed_raw * wind_speed_factor;
    int rainfall_raw    = b[8] << 8 | b[9]; // rain tip counter
    float rainfall_mm   = rainfall_raw * rain_cup_count; // each tip is 0.3mm / 0.254mm
    int uv_raw          = b[10] << 8 | b[11];               // range 0-20000, 0xffff if invalid
    int light_raw       = b[12] << 16 | b[13] << 8 | b[14]; // 0xffffff if invalid
    double light_lux     = light_raw * 0.1; // range 0.0-300000.0lux
    // Light = value/10 ; Watts/m Sqr. = Light/683 ;  Lux to W/m2 = Lux/126

    // UV value   UVI
    // 0-432      0
    // 433-851    1
    // 852-1210   2
    // 1211-1570  3
    // 1571-2017  4
    // 2018-2450  5
    // 2451-2761  6
    // 2762-3100  7
    // 3101-3512  8
    // 3513-3918  9
    // 3919-4277  10
    // 4278-4650  11
    // 4651-5029  12
    // >=5230     13
    int uvi_upper[] = {432, 851, 1210, 1570, 2017, 2450, 2761, 3100, 3512, 3918, 4277, 4650, 5029};
    int uv_index   = 0;
    while (uv_index < 13 && uvi_upper[uv_index] < uv_raw) ++uv_index;

    /* clang-format off */
    data = data_new();
    if (type == MODEL_WH24) {
        data_str(data, "model",            "",                 NULL,         "Fineoffset-WH24");
    }
    if (type == MODEL_WH65) {
        data_str(data, "model",            "",                 NULL,         "Fineoffset-WH65B");
    }
    if (type == MODEL_WS69) {
        data_str(data, "model",            "",                 NULL,         "Fineoffset-WS69");
    }
    data_int(data, "id",               "ID",               NULL,         id);
    data_int(data, "battery_ok",       "Battery",          NULL,         !low_battery);
    if (temp_raw != 0x7ff) {
        data_dbl(data, "temperature_C",    "Temperature",      "%.1f C",     temperature);
    }
    if (humidity != 0xff) {
        data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
    }
    if (pressure_hpa >= 0) {
        data_dbl(data, "pressure_hPa",     "Pressure",         "%.2f hPa",   pressure_hpa);
    }
    if (wind_dir != 0x1ff) {
        data_int(data, "wind_dir_deg",     "Wind direction",   NULL,         wind_dir);
    }
    if (wind_speed_raw != 0x1ff) {
        data_dbl(data, "wind_avg_m_s",     "Wind speed",       "%.1f m/s",   wind_speed_ms);
    }
    if (gust_speed_raw != 0xff) {
        data_dbl(data, "wind_max_m_s",     "Gust speed",       "%.1f m/s",   gust_speed_ms);
    }
    data_dbl(data, "rain_mm",          "Rainfall",         "%.1f mm",    rainfall_mm);
    if (uv_raw != 0xffff) {
        data_int(data, "uv",               "UV",               NULL,         uv_raw);
    }
    if (uv_raw != 0xffff) {
        data_dbl(data, "uvi",              "UV Index",         "%.0f",       (double)uv_index);
    }
    if (light_raw != 0xffffff) {
        data_dbl(data, "light_lux",        "Light",            "%.1f lux",   light_lux);
    }
    data_str(data, "mic",              "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Fine Offset Electronics WH0290 Wireless Air Quality Monitor.

- Fine Offset Electronics WH0290 Wireless Air Quality Monitor
- Also: Ambient Weather PM25
- Also: Misol PM25
- Also: Ecowitt WH0290, Ecowitt WH41

The sensor sends a data burst every 10 minutes.  The bits are PCM
modulated with Frequency Shift Keying.

Ecowitt advertises this device as a PM2.5 sensor.  It contains a
Honeywell PM2.5 sensor:

  https://sensing.honeywell.com/honeywell-sensing-particulate-hpm-series-datasheet-32322550.pdf

However, the Honeywell datasheet says that it also has a PM10 output
which is "calculated from" the PM2.5 reading.  While there is an
accuracy spec for PM2.5, there is no specification of an kind from
PM10.  The datasheet does not explain the calculation, and does not
give references to papers in the scientific literature.

Note that PM2.5 is the mass of particles <= 2.5 microns in 1 m^3 of
air, and PM10 is the mass of particles <= 10 microns.  Therefore the
difference in those measurements is the mass of particles > 2.5
microns and <= 10 microns, sometimes called PM2.5-10.  By definition
these particles are not included in the PM2.5 measurement, so
"calculating" doesn't make sense.  Rather, this appears an assumption
about correlation, meaning how much mass of larger particles is likely
to be present based on the mass of the smaller particles.

The serial stream from the sensor has fields for PM2.5 and PM10 and
these fields have been verified to appear in the transmitted signal by
cross-comparing the internal serial lines and data received via
rtl_433.

The Ecowitt displays show only PM2.5, and Ecowitt confirmed that the
second field is the PM10 output of the sensor but said the value is
not accurate so they have not adopted it.

By observation of an Ecowitt WH41, the formula is pm10 = pm2.5 +
increment(pm2.5), where the increment is by ranges from the following
table (with gaps when no samples have been observed).  It is left as
future work to compare with an actual PM10 sensor.

0 to 24     | 1
25 to 106   | 2
109 to 185  | 3
190 to 222  | 4
311         | 5
390         | 6


Data layout:
             41 c7 41 ae 01 c2 f9 b3 00000, Ecowitt 41
    aa 2d d4 42 cc 41 9a 41 ae c1 99 9
             FF DD ?P PP ?A AA CC BB

- F: 8 bit Family Code?
- D: 8 bit device id (corresponds to sticker on device in hex)
- ?: 1 bit?
- b: 1 bit MSB of battery bars out of 5
- P: 14 bit PM2.5 reading in ug/m3
- b: 2 bits LSBs of battery bars out of 5
- A: 14 bit PM10.0 reading in ug/m3
- C: 8 bit CRC checksum of the previous 6 bytes
- B: 8 bit Bitsum (sum without carry, XOR) of the previous 7 bytes

BitBench Examples
{129} 55 55 55 55 55 51 6e a2 0c ba 02 d0 03 25 13 c0 00 [pm2=9 pm10=10 id=151 0x97 battery 4/5bars]
{128} 55 55 55 55 55 51 6e a2 0c ba 03 70 03 c3 43 30 [pm2=11 pm10=12 id=151 0x97 battery 4/5bars]
{129} 55 55 55 55 55 51 6e a2 0c b8 01 46 01 94 9c 2c 00 [pm2=4 pm10=5 id=151 0x97 3/5 bars]
Preamble: aa2dd4
FAM:8d ID: 8h 1b Bat_MSB:1d PMTWO:14d Bat_LSB:2d PMTEN:14d CRC:8h BITSIM:8h bbbbb
*/
static int fineoffset_WH0290_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t const preamble[] = {0xAA, 0x2D, 0xD4};
    uint8_t b[8];
    unsigned bit_offset;

    bit_offset = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (bit_offset + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {  // Did not find a big enough package
        decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "short package. Row length: %u. Header index: %u", bitbuffer->bits_per_row[0], bit_offset);
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, b, sizeof(b) * 8);

    // Verify checksum, same as other FO Stations: Reverse 1Wire CRC (poly 0x131)
    uint8_t crc = crc8(b, 6, 0x31, 0x00);
    uint8_t checksum = 0;
    for (unsigned n = 0; n < 7; ++n) {
        checksum += b[n];
    }
    if (crc != b[6] || checksum != b[7]) {
        decoder_logf(decoder, 1, __func__, "Checksum error: %02x %02x", crc, checksum);
        return DECODE_FAIL_MIC;
    }

    // Decode data
    uint8_t family    = b[0];
    uint8_t id        = b[1];
    uint8_t unknown1  = (b[2] & 0x80) ? 1 : 0;
    int pm25          = (b[2] & 0x3f) << 8 | b[3];
    int pm100         = (b[4] & 0x3f) << 8 | b[5];
    int battery_bars  = (b[2] & 0x40) >> 4 | (b[4] & 0xC0) >> 6; //out of 5
    int battery_lvl   = battery_bars * 20; // convert out of 5 bars to 0 (0 bars) to 100 (5 bars)

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Fineoffset-WH0290");
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         battery_lvl > 20);
    data_int(data, "battery_pct",      "Battery level", "%d %%",     battery_lvl); // Note: this might change with #3103
    data_int(data, "pm2_5_ug_m3",      "2.5um Fine Particulate Matter",  "%d ug/m3",   pm25/10);
    data_int(data, "estimated_pm10_0_ug_m3",     "Estimate of 10um Coarse Particulate Matter",  "%d ug/m3",   pm100/10);
    data_int(data, "family",           "FAMILY",       NULL,         family);
    data_int(data, "unknown1",         "UNKNOWN1",     NULL,         unknown1);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Fine Offset Electronics WH25 / WH32 / WH32B / WN32B Temperature/Humidity/Pressure sensor protocol.

The sensor sends a package each ~64 s with a width of ~28 ms. The bits are PCM modulated with Frequency Shift Keying.

Example: 22.6 C, 40 %, 1001.7 hPa

    [00] {500} 80 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 2a aa aa aa aa aa 8b 75 39 40 9c 8a 09 c8 72 6e ea aa aa 80 10

Data layout:

    aa 2d d4 e5 02 72 28 27 21 c9 bb aa
             MI IT TT HH PP PP CC XX

- M: 4 bit Model code, 0xd: old model, 0xe: new model.
- I: 8 bit Sensor ID (based on 2 different sensors). Does not change at battery change.
- B: 1 bit low battery indicator
- F: 1 bit invalid reading indicator
- T: 10 bit Temperature (+40*10), top two bits are flags
- H: 8 bit Humidity
- P: 16 bit Pressure (*10)
- C: 8 bit Checksum of previous 6 bytes (binary sum truncated to 8 bit)
- X: 8 bit Bitsum (XOR) of the 6 data bytes (high and low nibble exchanged)

WH32B is the same as WH25 but two packets in one transmission of {971} and XOR sum missing.

    TYPE:4h ID:8d FLAGS:2b TEMP_C:10d HUM:8d HPA:16d CHK:8h

*/
static int fineoffset_WH25_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t const preamble[] = {0xAA, 0x2D, 0xD4};
    uint8_t b[8];
    int type = 25;
    unsigned bit_offset;

    // Validate package
    if (bitbuffer->bits_per_row[0] < 160) {
        // Nominal length of WH0290 is 129 bits
        return fineoffset_WH0290_callback(decoder, bitbuffer); // abort and try WH0290
    }
    else if (bitbuffer->bits_per_row[0] < 190) {
        // Nominal length of WN32B is 173 bits
        type = 32; // new WN32B
    }
    else if (bitbuffer->bits_per_row[0] < 440) {             // Nominal size is 488 bit periods
        return fineoffset_WH24_callback(decoder, bitbuffer); // abort and try WH24, WH65, HP1000
    }

    if (bitbuffer->bits_per_row[0] > 510) { // WH32B has nominal size of 971 bit periods
        type = 32;
    }

    // Find a data package and extract data payload
    // Nominal index of WH25 is 367, and 123, 570 for WH32B
    bit_offset = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (bit_offset + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {  // Did not find a big enough package
        decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "short package. Header index: %u", bit_offset);
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, b, sizeof(b) * 8);
    decoder_log_bitrow(decoder, 2, __func__, b, sizeof(b) * 8, "Packet");

    // Verify type code
    int msg_type = b[0] & 0xf0;
    if (type == 32 && msg_type == 0xd0) {
        // this is an older "WH32", does not have a barometric sensor
        type = 31;
    }
    else if (msg_type != 0xe0) {
        decoder_logf(decoder, 1, __func__, "Msg type unknown: 0x%02x", b[0]);
        if (b[0] == 0x41) {
            return fineoffset_WH0290_callback(decoder, bitbuffer); // abort and try WH0290
        }
        return DECODE_ABORT_EARLY;
    }

    // Verify checksum
    int sum = (add_bytes(b, 6) & 0xff) - b[6];
    if (sum) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Checksum error");
        return DECODE_FAIL_MIC;
    }

    // Verify xor-sum
    int bitsum = xor_bytes(b, 6);
    bitsum = ((bitsum & 0x0f) << 4) | (bitsum >> 4); // Swap nibbles
    if (type == 25 && bitsum != b[7]) { // only check for WH25
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Bitsum error");
        return DECODE_FAIL_MIC;
    }

    // Decode data
    uint8_t id        = ((b[0]&0x0f) << 4) | (b[1] >> 4);
    int low_battery   = (b[1] & 0x08) >> 3;
    //int invalid_flag  = (b[1] & 0x04) >> 2;
    int temp_raw      = (b[1] & 0x03) << 8 | b[2]; // 0x7ff if invalid
    float temperature = (temp_raw - 400) * 0.1f;    // range -40.0-60.0 C
    uint8_t humidity  = b[3];
    int pressure_raw  = (b[4] << 8 | b[5]);
    float pressure    = pressure_raw * 0.1f;

    /* clang-format off */
    data = data_new();
    if (type == 31) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH32");
    }
    if (type == 32) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH32B");
    }
    if (type == 25) {
        data_str(data, "model",            "",             NULL,         "Fineoffset-WH25");
    }
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         !low_battery);
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    data_int(data, "humidity",         "Humidity",     "%u %%",      humidity);
    if (pressure_raw != 0xffff) {
        data_dbl(data, "pressure_hPa",     "Pressure",     "%.1f hPa",   pressure);
    }
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Fine Offset WH51, Ecowitt WH51, WN31, MISOL/1 Soil Moisture Sensor.

Also: SwitchDoc Labs SM23 Soil Moisture Sensor.
Also: Ecowitt WN31 temperature humidity sensor.

Test decoding with: rtl_433 -f 433920000  -X "n=soil_sensor,m=FSK_PCM,s=58,l=58,t=5,r=5000,g=4000,preamble=aa2dd4"

Note: for WH51 at 915MHz: try also "-Y classic" i.e. : rtl_433 -f 915M -Y classic -- see https://github.com/merbanan/rtl_433/issues/2235

Data format:

                   00 01 02 03 04 05 06 07 08 09 10 11 12 13
    aa aa aa 2d d4 51 00 6b 58 6e 7f 24 f8 d2 ff ff ff 3c 28 8
                   FF II II II TB YY MM ZA AA XX XX XX CC SS

- Sync:     aa aa aa ...
- Preamble: 2d d4
- FF:       Family code 0x51 (Ecowitt/FineOffset WH51)
- IIIIII:   ID (3 bytes)
- T:        Transmission period boost: highest 3 bits set to 111 on moisture change and decremented each transmission;
-           if T = 0 period is 70 sec, if T > 0 period is 10 sec
- B:        Battery voltage: lowest 5 bits are battery voltage * 10 (e.g. 0x0c = 12 = 1.2V). Transmitter works down to 0.7V (0x07)
- YY:       ? Fixed: 0x7f
- MM:       Moisture percentage 0%-100% (0x00-0x64) MM = (AD - 70) / (450 - 70)
- Z:        ? Fixed: leftmost 7 bit 1111 100
- AAA:      9 bit AD value MSB byte[07] & 0x01, LSB byte[08]
- XXXXXX:   ? Fixed: 0xff 0xff 0xff
- CC:       CRC of the preceding 12 bytes (Polynomial 0x31, Initial value 0x00, Input not reflected, Result not reflected)
- SS:       Sum of the preceding 13 bytes % 256

See http://www.ecowitt.com/upfile/201904/WH51%20Manual.pdf for relationship between AD and moisture %

Short explanation:
- Soil Moisture Percentage = (Moisture AD - 0%AD) / (100%AD - 0%AD) * 100
- 0%AD = 70
- 100%AD = 450 (manual states 500, but sensor internal computation are closer to 450)
- If sensor-calculated moisture percentage are inaccurate at low/high values, use the AD value and the above formaula
  changing 0%AD and 100%AD to cover the full scale from dry to damp
*/
static int fineoffset_WH51_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t const preamble[] = {0xAA, 0x2D, 0xD4};
    uint8_t b[14];
    unsigned bit_offset;

    // Validate package
    if (bitbuffer->bits_per_row[0] < 120) {
        return DECODE_ABORT_LENGTH;
    }

    // Find a data package and extract data payload
    bit_offset = bitbuffer_search(bitbuffer, 0, 0, preamble, sizeof(preamble) * 8) + sizeof(preamble) * 8;
    if (bit_offset + sizeof(b) * 8 > bitbuffer->bits_per_row[0]) {  // Did not find a big enough package
        decoder_logf_bitbuffer(decoder, 1, __func__, bitbuffer, "short package. Header index: %u", bit_offset);
        return DECODE_ABORT_LENGTH;
    }
    bitbuffer_extract_bytes(bitbuffer, 0, bit_offset, b, sizeof(b) * 8);

    // Verify family code
    if (b[0] != 0x51) {
        decoder_logf(decoder, 1, __func__, "Msg family unknown: 0x%02x", b[0]);
        return DECODE_ABORT_EARLY;
    }

    // Verify checksum
    if ((add_bytes(b, 13) & 0xff) != b[13]) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Checksum error");
        return DECODE_FAIL_MIC;
    }

    // Verify crc
    if (crc8(b, 12, 0x31, 0) != b[12]) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Bitsum error");
        return DECODE_FAIL_MIC;
    }

    // Decode data
    char id[7];
    snprintf(id, sizeof(id), "%02x%02x%02x", b[1], b[2], b[3]);
    int boost           = (b[4] & 0xe0) >> 5;
    int battery_mv_bits = b[4] & 0x1f;
    int battery_mv      = (battery_mv_bits) * 100;
    int ad_raw          = (((int)b[7] & 0x01) << 8) | (int)b[8];
    int moisture        = b[6];

    /*
     * We assume that an alkaline cell (1 AA) is in use, because
     * that's the least expensive cell that is likely to work
     * reasonably, with over 2 year life observed.  With a report of
     * 1300 mV or higher, operation was reliable.  Within hours of
     * reporting 1200 mV, I observed grossly incorrect moisture
     * reports, a bad battery report of 500 mV, and periods of not
     * reporting.  Removing the battery and waiting a few minutes, the
     * open-circuit voltage was 1.27V and a pulse-type tester assessed
     * it as 0%.
     *
     * Thus, 1600 is a brand new battery (anecdata says it remains in
     * that state for 6 minutes), changing to 1500 quickly.  There is
     * then a long period at 1500, 1400, 1300, with 1200 indicating
     * imminent failure -- not long enough to change it before bad
     * things.  For reliable operation, one has to change the battery
     * at 1300 mV, and it's unfortunate there isn't greater precision.
     * Mapping values into comfort level and fractional life
     * remaining, I'd say:
     *   1600   100%
     *   1500   90%
     *   1400   50%
     *   1300   10%
     *   1200   0%
     *
     * To deal with other chemistries, we map >= 1600 to 100% and <=
     * 1200 to 0%.
     */
    int battery_lvl;
    if (battery_mv_bits >= 16) {
      battery_lvl = 100;
    } else if (battery_mv_bits == 15) {
      battery_lvl = 90;
    } else if (battery_mv_bits == 14) {
      battery_lvl = 50;
    } else if (battery_mv_bits == 13) {
      battery_lvl = 10;
    } else {
      battery_lvl = 0;
    }

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",                 NULL,         "Fineoffset-WH51");
    data_str(data, "id",               "ID",               NULL,         id);
    data_int(data, "battery_ok",       "Battery",          NULL,         battery_lvl > 20);
    data_int(data, "battery_pct",      "Battery level",    "%d %%",      battery_lvl); // Note: this might change with #3103
    data_int(data, "battery_mV",       "Battery",          "%d mV",      battery_mv);
    data_int(data, "moisture",         "Moisture",         "%u %%",      moisture);
    data_int(data, "boost",            "Transmission boost", NULL,         boost);
    data_int(data, "ad_raw",           "AD raw",           NULL,         ad_raw);
    data_str(data, "mic",              "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}


/**
Alecto WS-1200 V1.0 decoder by Christian Zuckschwerdt, documentation by Andreas Untergasser, help by curlyel.

A Thermometer with clock and wireless rain unit with temperature sensor.

Manual available at
https://www.alecto.nl/media/blfa_files/WS-1200_manual_NL-FR-DE-GB_V2.2_8712412532964.pdf

Data layout:

    1111111 FFFFIIII IIIIB?TT TTTTTTTT RRRRRRRR RRRRRRRR 11111111 CCCCCCCC

- 1: 7 bit preamble of 1's
- F: 4 bit fixed message type (0x3)
- I: 8 bit random sensor ID, changes at battery change
- B: 1 bit low battery indicator
- T: 10 bit temperature in Celsius offset 40 scaled by 10
- R: 16 bit (little endian) rain count in 0.3 mm steps, absolute with wrap around at 65536
- C: 8 bit CRC-8 poly 0x31 init 0x0 for 7 bytes

Format string:

    PRE:7b TYPE:4b ID:8b BATT:1b ?:1b T:10d R:<16d ?:8h CRC:8h
*/
static int alecto_ws1200v1_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    bitrow_t *bb = bitbuffer->bb;
    uint8_t b[7];

    // Validate package
    if (bitbuffer->bits_per_row[0] != 63 // Match exact length to avoid false positives
            || (bb[0][0] >> 1) != 0x7F   // Check preamble (7 bits)
            || (bb[0][1] >> 5) != 0x3)   // Check message type (4 bits)
        return DECODE_ABORT_LENGTH;

    bitbuffer_extract_bytes(bitbuffer, 0, 7, b, sizeof (b) * 8); // Skip first 7 bits

    // Verify checksum
    int crc = crc8(b, 7, 0x31, 0);
    if (crc) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Alecto WS-1200 v1.0: CRC error ");
        return DECODE_FAIL_MIC;
    }

    int id            = ((b[0] & 0x0f) << 4) | (b[1] >> 4);
    int battery_low   = (b[1] >> 3) & 0x1;
    int temp_raw      = (b[1] & 0x7) << 8 | b[2];
    float temperature = (temp_raw - 400) * 0.1f;
    int rainfall_raw  = b[4] << 8 | b[3];   // rain tip counter
    float rainfall    = rainfall_raw * 0.3f; // each tip is 0.3mm

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Alecto-WS1200v1");
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         !battery_low);
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    data_dbl(data, "rain_mm",          "Rain",         "%.1f mm",    rainfall);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Alecto WS-1200 V2.0 DCF77 decoder by Christian Zuckschwerdt, documentation by Andreas Untergasser, help by curlyel.

A Thermometer with clock and wireless rain unit with temperature sensor.

Manual available at
https://www.alecto.nl/media/blfa_files/WS-1200_manual_NL-FR-DE-GB_V2.2_8712412532964.pdf

Data layout:

    1111111 FFFFFFFF IIIIIIII B??????? ..YY..YY ..MM..MM ..DD..DD ..HH..HH ..MM..MM ..SS..SS CCCCCCCC AAAAAAAA

- 1: 7 bit preamble of 1's
- F: 8 bit fixed message type (0x52)
- I: 8 bit random sensor ID, changes at battery change
- B: 1 bit low battery indicator
- ?: 7 bit unknown

- T: 10 bit temperature in Celsius offset 40 scaled by 10
- R: 16 bit (little endian) rain count in 0.3 mm steps, absolute with wrap around at 65536
- C: 8 bit CRC-8 poly 0x31 init 0x0 for 10 bytes
- A: 8 bit checksum (addition)

Format string:

    PRE:7b TYPE:8b ID:8b BATT:1b ?:1b ?:8b YY:4d YY:4d MM:4d MM:4d DD:4d DD:4d HH:4d HH:4d MM:4d MM:4d SS:4d SS:4d ?:16b

*/
static int alecto_ws1200v2_dcf_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    bitrow_t *bb = bitbuffer->bb;
    uint8_t b[11];

    // Validate package
    if (bitbuffer->bits_per_row[0] != 95 // Match exact length to avoid false positives
            || (bb[0][0] >> 1) != 0x7F   // Check preamble (7 bits)
            || (bb[0][1] >> 1) != 0x52)   // Check message type (8 bits)
        return DECODE_ABORT_LENGTH;

    bitbuffer_extract_bytes(bitbuffer, 0, 7, b, sizeof (b) * 8); // Skip first 7 bits

    // Verify CRC
    int crc = crc8(b, 10, 0x31, 0);
    if (crc) {
        //decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Alecto WS-1200 v2.0 DCF77: CRC error ");
        return DECODE_FAIL_MIC;
    }
    // Verify checksum
    int sum = add_bytes(b, 10) - b[10];
    if (sum & 0xff) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Alecto WS-1200 v2.0 DCF77: Checksum error ");
        return DECODE_FAIL_MIC;
    }

    int id          = (b[1]);
    int battery_low = (b[2] >> 7) & 0x1;
    // date/time fields are actually bcd, just print as hex.
    // TODO: the seconds fields sometimes has values like: 0xb8, 0x3c?
    int date_y      = b[4] + 0x2000; // (b[4] >> 4) * 10 + (b[4] & 0x0f) + 2000;
    int date_m      = b[5]; // (b[5] >> 4) * 10 + (b[5] & 0x0f);
    int date_d      = b[6]; // (b[6] >> 4) * 10 + (b[6] & 0x0f);
    int time_h      = b[7]; // (b[7] >> 4) * 10 + (b[7] & 0x0f);
    int time_m      = b[8]; // (b[8] >> 4) * 10 + (b[8] & 0x0f);
    int time_s      = b[9]; // (b[9] >> 4) * 10 + (b[9] & 0x0f);
    char clock_str[32];
    snprintf(clock_str, sizeof(clock_str), "%04x-%02x-%02xT%02x:%02x:%02x",
            date_y, date_m, date_d, time_h, time_m, time_s);

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Alecto-WS1200v2");
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         !battery_low);
    data_str(data, "radio_clock",      "Radio Clock",  NULL,         clock_str);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Alecto WS-1200 V2.0 decoder by Christian Zuckschwerdt, documentation by Andreas Untergasser, help by curlyel.

A Thermometer with clock and wireless rain unit with temperature sensor.

Manual available at
https://www.alecto.nl/media/blfa_files/WS-1200_manual_NL-FR-DE-GB_V2.2_8712412532964.pdf

Data layout:

    1111111 FFFFIIII IIIIB?TT TTTTTTTT RRRRRRRR RRRRRRRR 11111111 CCCCCCCC AAAAAAAA DDDDDDDD DDDDDDDD DDDDDDDD

- 1: 7 bit preamble of 1's
- F: 4 bit fixed message type (0x3)
- I: 8 bit random sensor ID, changes at battery change
- B: 1 bit low battery indicator
- T: 10 bit temperature in Celsius offset 40 scaled by 10
- R: 16 bit (little endian) rain count in 0.3 mm steps, absolute with wrap around at 65536
- C: 8 bit CRC-8 poly 0x31 init 0x0 for 7 bytes
- A: 8 bit checksum (addition)
- D: 24 bit DCF77 time, all 0 while training for the station connection

Format string:

    PRE:7b TYPE:4b ID:8b BATT:1b ?:1b T:10d R:<16d ?:8h CRC:8h MAC:8h DATE:24b
*/
static int alecto_ws1200v2_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    bitrow_t *bb = bitbuffer->bb;
    uint8_t b[11];

    // Validate package
    if (bitbuffer->bits_per_row[0] != 95 // Match exact length to avoid false positives
            || (bb[0][0] >> 1) != 0x7F   // Check preamble (7 bits)
            || (bb[0][1] >> 5) != 0x3)   // Check message type (8 bits)
        return alecto_ws1200v2_dcf_callback(decoder, bitbuffer);

    bitbuffer_extract_bytes(bitbuffer, 0, 7, b, sizeof (b) * 8); // Skip first 7 bits

    // Verify CRC
    int crc = crc8(b, 7, 0x31, 0);
    if (crc) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Alecto WS-1200 v2.0: CRC error ");
        return DECODE_FAIL_MIC;
    }
    // Verify checksum
    int sum = add_bytes(b, 7) - b[7];
    if (sum & 0xff) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Alecto WS-1200 v2.0: Checksum error ");
        return DECODE_FAIL_MIC;
    }

    int id            = ((b[0] & 0x0f) << 4) | (b[1] >> 4);
    int battery_low   = (b[1] >> 3) & 0x1;
    int temp_raw      = (b[1] & 0x7) << 8 | b[2];
    float temperature = (temp_raw - 400) * 0.1f;
    int rainfall_raw  = b[4] << 8 | b[3];   // rain tip counter
    float rainfall    = rainfall_raw * 0.3f; // each tip is 0.3mm

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Alecto-WS1200v2");
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         !battery_low);
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    data_dbl(data, "rain_mm",          "Rain",         "%.1f mm",    rainfall);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Fine Offset Electronics WH0530 Temperature/Rain sensor protocol.

- Fine Offset Electronics WH0530 Temperature/Rain sensor,
- also Agimex Rosenborg 35926 (sold in Denmark).

The sensor sends two identical packages of 71 bits each ~48s. The bits are PWM modulated with On Off Keying.
Data consists of 7 bit preamble and 8 bytes.

Data layout:
    38 a2 8f 02 00 ff e7 51
    FI IT TT RR RR ?? CC AA

- F: 4 bit fixed message type (0x3)
- I: 8 bit Sensor ID (guess). Does not change at battery change.
- B: 1 bit low battery indicator
- T: 11 bit Temperature (+40*10) (Upper bit is Battery Low indicator)
- R: 16 bit (little endian) rain count in 0.3 mm steps, absolute with wrap around at 65536
- ?: 8 bit Always 0xFF (maybe reserved for humidity?)
- C: 8 bit CRC-8 with poly 0x31 init 0x00
- A: 8 bit Checksum of previous 7 bytes (addition truncated to 8 bit)
*/
static int fineoffset_WH0530_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    bitrow_t *bb = bitbuffer->bb;
    uint8_t b[8];

    // try Alecto WS-1200 (v1, v2, DCF)
    if (bitbuffer->bits_per_row[0] == 63)
        return alecto_ws1200v1_callback(decoder, bitbuffer);
    if (bitbuffer->bits_per_row[0] == 95)
        return alecto_ws1200v2_callback(decoder, bitbuffer);

    // Validate package
    if (bitbuffer->bits_per_row[0] != 71) // Match exact length to avoid false positives
        return DECODE_ABORT_LENGTH;

    if ((bb[0][0] >> 1) != 0x7F   // Check preamble (7 bits)
            || (bb[0][1] >> 5) != 0x3)   // Check message type (8 bits)
        return DECODE_ABORT_EARLY;

    bitbuffer_extract_bytes(bitbuffer, 0, 7, b, sizeof(b) * 8); // Skip first 7 bits

    // Verify checksum
    int crc = crc8(b, 7, 0x31, 0);
    int sum = (add_bytes(b, 7) & 0xff) - b[7];

    if (crc || sum) {
        decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "Checksum error");
        return DECODE_FAIL_MIC;
    }

    int id            = ((b[0] & 0x0f) << 4) | (b[1] >> 4);
    int battery_low   = (b[1] >> 3) & 0x1;
    int temp_raw      = (b[1] & 0x7) << 8 | b[2];
    float temperature = (temp_raw - 400) * 0.1f;
    int rainfall_raw  = b[4] << 8 | b[3];   // rain tip counter
    float rainfall    = rainfall_raw * 0.3f; // each tip is 0.3mm

    /* clang-format off */
    data = data_new();
    data_str(data, "model",            "",             NULL,         "Fineoffset-WH0530");
    data_int(data, "id",               "ID",           NULL,         id);
    data_int(data, "battery_ok",       "Battery",      NULL,         !battery_low);
    data_dbl(data, "temperature_C",    "Temperature",  "%.1f C",     temperature);
    data_dbl(data, "rain_mm",          "Rain",         "%.1f mm",    rainfall);
    data_str(data, "mic",              "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "temperature_C",
        "humidity",
        "mic",
        NULL,
};

static char const *const output_fields_WH25[] = {
        "model",
        "id",
        "battery_ok",
        "temperature_C",
        "humidity",
        "pressure_hPa",
        // WH24
        "wind_dir_deg",
        "wind_avg_m_s",
        "wind_max_m_s",
        "rain_mm",
        "uv",
        "uvi",
        "light_lux",
        // WH0290
        "pm2_5_ug_m3",
        "estimated_pm10_0_ug_m3",
        "family",
        "unknown1",
        "mic",
        NULL,
};

static char const *const output_fields_WH51[] = {
        "model",
        "id",
        "battery_ok",
        "battery_mV",
        "moisture",
        "boost",
        "ad_raw",
        "mic",
        NULL,
};

static char const *const output_fields_WH0530[] = {
        "model",
        "id",
        "battery_ok",
        "temperature_C",
        "rain_mm",
        "radio_clock",
        "mic",
        NULL,
};

r_device const fineoffset_WH2 = {
        .name        = "Fine Offset Electronics, WH2, WH5, Telldus Temperature/Humidity/Rain Sensor",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 500,  // Short pulse 544 us, long pulse 1524 us, fixed gap 1036 us
        .long_width  = 1500, // Maximum pulse period (long pulse + fixed gap)
        .reset_limit = 1200, // We just want 1 package
        .tolerance   = 160,
        .decode_fn   = &fineoffset_WH2_decode,
        .fields      = output_fields,
};

r_device const fineoffset_wh5rb = {
        .name        = "Agimex Rosenborg 66796 (collides with Fine Offset Electronics WH5) Temperature/Humidity Sensor",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 500,  // Short pulse 544 us, long pulse 1524 us, fixed gap 1036 us
        .long_width  = 1500, // Maximum pulse period (long pulse + fixed gap)
        .reset_limit = 1200, // We just want 1 package
        .tolerance   = 160,
        .decode_fn   = &fineoffset_WH5RB_decode,
        .disabled    = 1, // Collides with WH5 (WH2 protocol)
        .fields      = output_fields,
};

r_device const fineoffset_WH25 = {
        .name        = "Fine Offset Electronics, WH25, WH32, WH32B, WN32B, WH24, WH65, WS69, HP1000, Misol WS2320 Temperature/Humidity/Pressure Sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 58,    // Bit width = 58 us (measured across 580 samples / 40 bits / 250 kHz)
        .long_width  = 58,    // NRZ encoding (bit width = pulse width)
        .reset_limit = 20000, // Package starts with a huge gap of ~18900 us
        .decode_fn   = &fineoffset_WH25_callback,
        .fields      = output_fields_WH25,
};

r_device const fineoffset_WH51 = {
        .name        = "Fine Offset Electronics/Ecowitt WH51, WN31, SwitchDoc Labs SM23 Soil Moisture Sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 58, // Bit width = 58 us (measured across 580 samples / 40 bits / 250 kHz)
        .long_width  = 58, // NRZ encoding (bit width = pulse width)
        .reset_limit = 5000,
        .decode_fn   = &fineoffset_WH51_callback,
        .fields      = output_fields_WH51,
};

r_device const fineoffset_WH0530 = {
        .name        = "Fine Offset Electronics, WH0530 Temperature/Rain Sensor",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 504,  // Short pulse 504 us
        .long_width  = 1480, // Long pulse 1480 us
        .reset_limit = 1200, // Fixed gap 960 us (We just want 1 package)
        .sync_width  = 0,    // No sync bit used
        .tolerance   = 160,
        .decode_fn   = &fineoffset_WH0530_callback,
        .fields      = output_fields_WH0530,
};
