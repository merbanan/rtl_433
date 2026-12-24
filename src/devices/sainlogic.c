/** @file
    Sainlogic SA6/SA8/SA9 Weather Station.

    Copyright (C) 2026 Bruno OCTAU (\@ProfBoc75)

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/** @fn int sainlogic_decode(r_device *decoder, bitbuffer_t *bitbuffer, int type)
Sainlogic SA6/SA8/SA9 Weather Station.

Desciption:
- All in one Sainlogic Weather station
- With indor display and outdor Weather sensors for Wind Speed/Gust/Direction, Temp/Humidity and Rain Gauge
- SA9 also provide Light information.

Compatible rebrand:
- Gevanti SA8

FCC ID:
- 2BP5V-8SA8P
- 2A7KU-SA9
- 2BP5V-ZK101

Brand from FCC ID information:
- Dong Guan Zhen Ke Technology Co., LTD - Original Equipment
- Shen zhen jian pai mao yi you xian gong si

S.a. issue #3445 open by \@lrbison, #3851 for Sainlogic SA6, #3840 for Sainlogic SA9

RF Information SA8/SA9:
- 433.92 MHz, OOK PCM signal, UART 8n1 coded.
- flex decoder:

    rtl_433 -X 'n=SA8,m=OOK_PCM,s=200,l=200,r=2500,bits>=800,bits<=1100,preamble=fc95,decode_uart=8n1'

RF Information SA6:
- 868.3 MHz, FSK PCM signal, UART 8n1 coded.
- flex decoder:

    rtl_433 -X 'n=SA6,m=FSK_PCM,s=26,l=26,r=500,bits>=400,preamble=fc95,decode_uart=8n1'

Data layout:

    Byte Position   0  1  2  3  4  5  6  7  8  9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40
    Sample SA8     46 54 24 cd ab 26 0c d0 bd c3 75 39 e3 39 e3 e8 44 f3 00 6f 00 3d 00 00 00 00 00 b4 00 7e 00 41 00 53 00 00 00 f1 10 17 1d
    Sample SA9     46 54 24 cd ab c4 42 dc bd 6d ac 39 e3 39 e3 98 05 ff 00 ea 00 42 00 5c 68 0e 00 f4 00 ca 00 84 00 0a 00 00 00 91 13 90 39
    Sample SA6     46 54 24 cd ab d5 fa d5 be 77 65 39 e3 39 e3 bb 27 f3 00 5e 00 5f 00 00 00 00 00 37 01 02 01 0a 01 64 00 00 00 f0 11 91 18
                   SS SS SS[II II II II II II ?? ?? ?? ?? ?? ?? CC CC FF FF TT TT HH ?? LL LL LL LL GG GG WW WW DD DD RR RR ?? ?? BB BB]XX XX

- SS: {24} Fixed value 0x465424, synchro word, not part of the CRC16.
- II: {48} Fixed value, ID / MAC address of the Outdor Weather Station, to be confirmed
- ??: {16} fixed value, 0xc375 on SA8, 0x7765 on SA6, may be part of the ID ?
- ??: {16} fixed value, 0x39e3
- ??: {16} fixed value, 0x39e3, repeated value above
- CC: {16} little endian LSB/MSB, Counter, +1 each message transmit
- FF: {16} Frame Type ? fixed value 0xf300, or 0xff00 with UV/LUX sensor
- TT: {16} little endian LSB/MSB, signed value, Temp °C, scale 10
- HH:  {8} Humidity %
- ??:  {8} Fixed 0x00, may be Humidity MSB.
- LL: {40} Fixed value to 0 or with UV/LUX information, to be confirmed, unit or formula not guessed
- GG: {16} little endian LSB/MSB, Wind Gust in m/s, scale 100
- WW: {16} little endian LSB/MSB, Wind Average in m/s, scale 100
- DD: {16} little endian LSB/MSB, Wind Direction in °, 0 = North, 180 = South
- RR: {16} little endian LSB/MSB, Rain Gauge in mm scale 0.42893617f
- ??: {16} Fixed value to 0, probably for other models with UV/LUX sensor
- BB: {16} little endian LSB/MSB, looks battery level in mV. From first byte, battery flags 0x10 = battery OK, 0x01 = battery KO or missing
- XX: {16} CRC 16 of [previous 36 bytes], poly 0x8005 reflect 0xa001, init 0xffff, XOROUT 0x0000

*/

static int sainlogic_decode(r_device *decoder, bitbuffer_t *bitbuffer, int type)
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

    // crc
    uint16_t crc_calculated = crc16lsb(&b[3], 36, 0xa001, 0xffff); // 0x8005 reflect
    uint16_t crc_frame      = b[39] << 8 | b[40];
    if ( crc_calculated != crc_frame) {
        decoder_logf(decoder, 2, __func__, "CRC error expected %04x, calc %04x", crc_frame, crc_calculated);
        return DECODE_FAIL_MIC;
    }

    // ID b[0] to b[14], 15 bytes
    char ID[6 * 2 + 1];
    snprintf(ID, sizeof(ID), "%02x%02x%02x%02x%02x%02x", b[4], b[3], b[6], b[5], b[8], b[7]);
    uint16_t counter   = b[16] << 8 | b[15];
    uint16_t frame_ref = b[18] << 8 | b[17];
    int16_t temp_raw   = b[20] << 8 | b[19];
    int humidity       = b[21];
    //int unknown1     = b[22]; // Humidity MSB ?
    uint32_t light_raw = ((uint32_t)b[26] << 24) | (b[25] << 16) | (b[24] << 8) | b[23];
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
    data_t *data = data_make(
            "model",           "",               DATA_COND,   type == 0 && light_raw == 0, DATA_STRING, "Sainlogic-SA6",
            "model",           "",               DATA_COND,   type == 1 && light_raw == 0, DATA_STRING, "Sainlogic-SA8",
            "model",           "",               DATA_COND,   type == 1 && light_raw,  DATA_STRING, "Sainlogic-SA9",
            "id",              "",               DATA_STRING, ID,
            "battery_ok",      "Battery_OK",     DATA_INT,    battery_ok,
            "frame_ref",       "Frame type",     DATA_FORMAT, "%04x",      DATA_INT, frame_ref,
            //"battery_mV",      "Battery Voltage",DATA_FORMAT, "%u mV",     DATA_INT,    bat_mv, // not confirmed
            "counter",         "Counter",        DATA_INT,    counter,
            "temperature_C",   "Temperature",    DATA_FORMAT, "%.1f C",    DATA_DOUBLE, temp_c,
            "humidity",        "Humidity",       DATA_FORMAT, "%u %%",     DATA_INT,    humidity,
            "light_raw",       "Light raw",      DATA_COND,   light_raw,   DATA_FORMAT, "%08x",      DATA_INT, light_raw, // SA9 model, unit not guessed
            "wind_avg_km_h",   "Wind avg speed", DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, wind_km_h,
            "wind_max_km_h",   "Wind max speed", DATA_FORMAT, "%.1f km/h", DATA_DOUBLE, gust_km_h,
            "wind_dir_deg",    "Wind Direction", DATA_INT,    dir_degree,
            "rain_mm",         "Total rainfall", DATA_FORMAT, "%.1f mm",   DATA_DOUBLE, rain_mm,
            "unknown",         "Unknown",        DATA_FORMAT, "%04x",      DATA_INT,    unknown,
            "flags",           "Flags",          DATA_FORMAT, "%04x",      DATA_INT,    bat_mv,
            "mic",             "Integrity",      DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

/**
Sainlogic SA6/SA8/SA9 Weather Station.
@sa sainlogic_decode()
*/
static int sainlogic_sa6_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    return sainlogic_decode(decoder, bitbuffer, 0);
}

/**
Sainlogic SA6/SA8/SA9 Weather Station.
@sa sainlogic_decode()
*/
static int sainlogic_sa8_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    return sainlogic_decode(decoder, bitbuffer, 1);
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "frame_ref",
        "battery_mV",
        "counter",
        "temperature_C",
        "humidity",
        "light_raw", // unit not yet guessed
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
        .name        = "Sainlogic SA8/SA9, Gevanti SA8 Weather Station (OOK)",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 200,
        .long_width  = 200,
        .reset_limit = 2500,
        .decode_fn   = &sainlogic_sa8_callback,
        .fields      = output_fields,
};

r_device const sainlogic_sa6 = {
        .name        = "Sainlogic SA6 (FSK)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 26,
        .long_width  = 26,
        .reset_limit = 500,
        .decode_fn   = &sainlogic_sa6_callback,
        .fields      = output_fields,
};
