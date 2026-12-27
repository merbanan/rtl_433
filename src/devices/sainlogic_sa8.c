/** @file
    Sainlogic SA8 Weather Station.

    Copyright (C) 2026 Bruno OCTAU (\@ProfBoc75)

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Sainlogic SA8 Weather Station.

Desciption:
- All in one Weather station, with indor display and outdor Weather sensors for Wind Speed/Gust/Direction, Temp/Humidity and Rain Gauge

Compatible rebrand:
- Gevanti SA8

FCC ID:
- 2BP5V-8SA8P

Brand from FCC ID information:
- Dong Guan Zhen Ke Technology Co., LTD - Original Equipment

S.a. issue #3445 open by \@lrbison

RF Information:
- 433.92 Mhz, OOK PCM signal, UART coded.
- flex decoder:

    rtl_433 -X 'n=SA8,m=OOK_PCM,s=200,l=200,r=2500,bits>=800,bits<=1100,preamble=fc95,decode_uart'

Data layout:

    Byte Position   0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40
    Sample         46 54 24 cd ab 26 0c d0 bd c3 75 39 e3 39 e3 e8 44 f3 00 6f 00 3d 00 00 00 00 00 b4 00 7e 00 41 00 53 00 00 00 f1 10 17 1d
                   SS SS SS[II II II II II II ?? ?? ?? ?? ?? ?? CC CC ?? ?? TT TT HH 00 00 00 00 00 GG GG WW WW DD DD RR RR ?? ?? BB BB]XX XX


- SS: {24} Fixed value 0x465424, synchro word, not part of the CRC16.
- II: {48} Fixed value, ID / MAC address of the Outdor Weather Station, to be confirmed
- ??: {16} fixed value, 0xc375
- ??: {16} fixed value, 0x39e3
- ??: {16} fixed value, 0x39e3, repeated value above
- CC: {16} little endian LSB/MSB, Counter, +1 each message transmit
- ??: {16} fixed value 0xf300
- TT: {16} little endian LSB/MSB, signed value, Temp °C, scale 10
- HH:  {8} Humidity %
- 00: {40} Fixed value to 0
- GG: {16} little endian LSB/MSB, Wind Gust in m/s, scale 100
- WW: {16} little endian LSB/MSB, Wind Average in m/s, scale 100
- DD: {16} little endian LSB/MSB, Wind Direction in °, 0 = North, 180 = South
- RR: {16} little endian LSB/MSB, Rain Gauge in mm scale 0.42893617f
- ??: {16} little endian LSB/MSB, another unknown counter
- BB: {16} little endian LSB/MSB, looks battery level in mV. From first byte, battery flags 0x10 = battery OK, 0x01 = battery KO or missing
- XX: {16} little endian LSB/MSB, CRC 16 of [previous bytes except 3 first ones], poly 0x8005, init 0xffff, XOROUT 0x0000

*/

static int sainlogic_sa8_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{

    uint8_t const preamble_pattern[] = {0xfc, 0x95};
    uint8_t b[41];

    if (bitbuffer->num_rows != 1) {
        decoder_logf(decoder, 2, __func__, "Too many rows: %d", bitbuffer->num_rows);
        return DECODE_ABORT_EARLY;
    }

    unsigned offset = bitbuffer_search(bitbuffer, 0, 0, preamble_pattern, 16) + 16;

    if (offset >= bitbuffer->bits_per_row[0]) {
        decoder_log(decoder, 2, __func__, "Sync word not found");
        return DECODE_ABORT_EARLY;
    }

    int num_bits = bitbuffer->bits_per_row[0] - offset;
    num_bits = MIN((size_t)num_bits, sizeof (b) * 10);
    int len = extract_bytes_uart_8n1(bitbuffer->bb[0], offset, num_bits, b);

    if (len < 41) {
        decoder_log(decoder, 2, __func__, "Message too short");
        return DECODE_ABORT_LENGTH;
    }

    decoder_log_bitrow(decoder, 1, __func__, b, sizeof (b) * 8, "UART decoded MSG");

    // crc checksum here when guessed
    uint16_t crc_calculated = crc16(&b[3], 36, 0x8005, 0xffff);
    if ( crc_calculated != (b[40] << 8 | b[39])) {
        decoder_log(decoder, 2, __func__, "CRC error");
    }

    // ID b[0] to b[14], 15 bytes
    char ID[6 * 2 + 1];
    snprintf(ID, sizeof(ID), "%02x%02x%02x%02x%02x%02x", b[4], b[3], b[6], b[5], b[8], b[7]);
    uint16_t counter   = b[16] << 8 | b[15];
    int16_t temp_raw   = b[20] << 8 | b[19];
    int humidity       = b[21];
    int gust_raw       = b[28] << 8 | b[27];
    int wind_raw       = b[30] << 8 | b[29];
    int dir_degree     = b[32] << 8 | b[31];
    uint16_t rain_raw  = b[34] << 8 | b[33];
    uint16_t unknown   = b[36] << 8 | b[35]; // may be rain/h counter
    int battery_ok     = (b[38] & 0x10) >> 4;
    uint16_t bat_mv    = b[38] << 8 | b[37]; // bat level not confirmed, kept as battery flags

    float temp_c      = temp_raw * 0.1f;
    float gust_km_h   = gust_raw * 0.036f; // orignal value is m/s but for Customary conversion, km/h is better
    float wind_km_h   = wind_raw * 0.036f; // orignal value is m/s but for Customary conversion, km/h is better
    float rain_mm     = rain_raw * 0.42893617f;

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",           "",               NULL,         "Sainlogic-SA8");
    data_str(data, "id",              "",               NULL,         ID);
    data_int(data, "battery_ok",      "Battery_OK",     NULL,         battery_ok);
            //"battery_mV",      "Battery Voltage",DATA_FORMAT, "%u mV",     DATA_INT,    bat_mv, // not confirmed
    data_int(data, "counter",         "Counter",        NULL,         counter);
    data_dbl(data, "temperature_C",   "Temperature",    "%.1f C",     temp_c);
    data_int(data, "humidity",        "Humidity",       "%u %%",      humidity);
    data_dbl(data, "wind_avg_km_h",   "Wind avg speed", "%.1f km/h",  wind_km_h);
    data_dbl(data, "wind_max_km_h",   "Wind max speed", "%.1f km/h",  gust_km_h);
    data_int(data, "wind_dir_deg",    "Wind Direction", NULL,         dir_degree);
    data_dbl(data, "rain_mm",         "Total rainfall", "%.1f mm",    rain_mm);
    data_int(data, "unknown",         "Unknown",        "%04x",       unknown);
    data_int(data, "flags",           "Flags",          "%04x",       bat_mv);
    data_str(data, "mic",             "Integrity",      NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "battery_mV",
        "counter",
        "temperature_C",
        "humidity",
        "wind_avg_m_s",
        "wind_max_m_s",
        "wind_dir_deg",
        "rain_mm",
        "unknown",
        "flags",
        "mic",
        NULL,
};

r_device const sainlogic_sa8 = {
        .name        = "Sainlogic SA8, Gevanti SA8 Weather Station",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 200,
        .long_width  = 200,
        .reset_limit = 2500,
        .decode_fn   = &sainlogic_sa8_decode,
        .fields      = output_fields,
};
