/** @file
    SmartFire Proflame 2 remote protocol.

    Copyright (C) 2021 Christian W. Zuckschwerdt <zany@triq.net>
    based on protocol decode Copyright (C) 2020 johnellinwood

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

/** @fn int proflame2_decode(r_device *decoder, bitbuffer_t *bitbuffer)
SmartFire Proflame 2 remote protocol.

See https://github.com/johnellinwood/smartfire

The command bursts are transmitted at 314,973 KHz using On-Off Keying (OOK).
Transmission rate is 2400 baud. Packet is transmitted 5 times, repetitions are separated by 12 low amplitude bits (zeros).

Encoded with a variant of Thomas Manchester encoding:
0 is represented by 01, a 1 by 10, zero padding (Z) by 00, and synchronization words (S) as 11.
The encoded command packet is 182 bits, and the decoded packet is 91 bits.

A packet is made up of 7 words (10 words for extended packets), each 13 bits,
starts with a synchronization symbol, followed by a 1 as a guard bit,
then 8 bits of data, a padding bit, a parity bit, and finally a 1 as an end guard bit.
The padding bit is 1 for the first word and 0 for all other words.
The parity bit is calculated over the data bits and the padding bit,
and is 0 if there are an even number of ones and 1 if there are an odd number of ones.

The payload data is 7 bytes:

- Serial 1
- Serial 2
- Serial 3
- Command 1
- Command 2
- Error Detection 1
- Error Detection 2

The error detection uses constants that are different for each remote and is not checked.

The payload data of extended packets is 10 bytes:

- Serial 1
- Serial 2
- Serial 3
- Command 1
- Command 2
- W6: setpoint in whole degrees
- W7: room temperature in 1/10 degrees, low byte
- W8: room temperature in 1/10 degrees, high byte
- W9: digest over bytes 1, 3, 5, 7
- W10: digest over bytes 2, 4, 6, 8

The pilot bit is 0 for IPI (intermittent) and 1 for CPI (continuous pilot ignition).
Bit 2 of command 1 selects the unit of both temperatures: 0 for Celsius, 1 for Fahrenheit.

*/
#include "decoder.h"

/// out needs to be at least (bits / 26, usually 7 or 10) bytes long
static int proflame2_mc(bitbuffer_t *bitbuffer, unsigned row, unsigned start, uint8_t *out, size_t out_len)
{
    uint8_t *b   = bitbuffer->bb[row];
    unsigned pos = start;
    for (int f = 0; f < (int)out_len; ++f) {
        if (bitbuffer->bits_per_row[row] - pos < 26)
            return f;
        // expect sync and start bit of "1110"
        int sync = bitrow_get_bit(b, pos + 0) << 3
                | bitrow_get_bit(b, pos + 1) << 2
                | bitrow_get_bit(b, pos + 2) << 1
                | bitrow_get_bit(b, pos + 3) << 0;
        pos += 4;
        if (sync != 0xe)
            return f;

        bitbuffer_t decoded = {0};
        pos = bitbuffer_manchester_decode(bitbuffer, row, pos, &decoded, 11);
        if (decoded.bits_per_row[0] != 11)
            return f;

        // invert IEEE MC to G.E.T. MC
        uint8_t data = decoded.bb[0][0] ^ 0xff;
        uint8_t flag = decoded.bb[0][1] ^ 0xe0;

        int pad = (flag >> 7) & 1;
        int par = (flag >> 6) & 1;
        int end = (flag >> 5) & 1;

        if (pad != (f == 0))
            return f;

        int par_chk = parity8(data) ^ pad ^ par;
        if (par_chk)
            return f;

        if (end != 1)
            return f;

        out[f] = data;
    }
    return out_len;
}

/// Digest over every other byte of an extended packet.
static uint8_t proflame2_digest(uint8_t const *b, int start)
{
    uint8_t acc = 0;
    for (int i = start; i < 8; i += 2) {
        uint8_t v = acc ^ b[i];
        int hi    = v >> 4;
        int lo    = v & 0x0f;
        acc       = (((hi ^ (hi << 1) ^ (lo << 1)) & 0x0f) << 4) | (hi ^ lo);
    }
    return acc;
}

static int proflame2_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // The packet is sent 5 times
    int row = bitbuffer_find_repeated_row(bitbuffer, 2, 182);
    if (row < 0) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[10] = {0};
    int words     = proflame2_mc(bitbuffer, row, 0, b, sizeof(b));
    // A damaged extended packet must not pass as a 7 word packet
    if ((words != 7 && words != 10) || words != bitbuffer->bits_per_row[row] / 26) {
        return DECODE_ABORT_LENGTH;
    }

    int extended = words == 10;
    if (extended && (proflame2_digest(b, 0) != b[8] || proflame2_digest(b, 1) != b[9])) {
        return DECODE_FAIL_MIC;
    }

    int id   = b[0] << 16 | b[1] << 8 | b[2];
    int cmd1 = b[3];
    int cmd2 = b[4];
    int err1 = b[5];
    int err2 = b[6];

    int pilot      = (b[3] >> 7);
    int light      = (b[3] & 0x70) >> 4;
    int thermostat = (b[3] & 0x02) >> 1;
    int power      = (b[3] & 0x01);
    int front      = (b[4] >> 7);
    int fan        = (b[4] & 0x70) >> 4;
    int aux        = (b[4] & 0x08) >> 3;
    int flame      = (b[4] & 0x07);

    // Only in extended packets
    int fahrenheit    = (b[3] & 0x04) >> 2;
    float setpoint    = b[5];
    float temperature = ((b[7] << 8) | b[6]) * 0.1f;

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Proflame2-Remote");
    data_int(data, "id",           "Id",           "%06x",       id);
    data_int(data, "cmd1",         "Cmd1",         "%02x",       cmd1); // add chk then remove this
    data_int(data, "cmd2",         "Cmd2",         "%02x",       cmd2); // add chk then remove this
    if (!extended) {
        data_int(data, "err1",         "Err1",         "%02x",       err1); // add chk then remove this
    }
    if (!extended) {
        data_int(data, "err2",         "Err2",         "%02x",       err2); // add chk then remove this
    }
    if (extended && !fahrenheit) {
        data_dbl(data, "setpoint_C",    "Setpoint",     "%.0f C",     setpoint);
    }
    if (extended && !fahrenheit) {
        data_dbl(data, "temperature_C", "Temperature",  "%.1f C",     temperature);
    }
    if (extended && fahrenheit) {
        data_dbl(data, "setpoint_F",    "Setpoint",     "%.0f F",     setpoint);
    }
    if (extended && fahrenheit) {
        data_dbl(data, "temperature_F", "Temperature",  "%.1f F",     temperature);
    }
    data_int(data, "pilot",        "Pilot",        NULL,         pilot);
    data_int(data, "light",        "Light",        NULL,         light);
    data_int(data, "thermostat",   "Thermostat",   NULL,         thermostat);
    data_int(data, "power",        "Power",        NULL,         power);
    data_int(data, "front",        "Front",        NULL,         front);
    data_int(data, "fan",          "Fan",          NULL,         fan);
    data_int(data, "aux",          "Aux",          NULL,         aux);
    data_int(data, "flame",        "Flame",        NULL,         flame);
    data_str(data, "mic",          "Integrity",    NULL,         extended ? "CHECKSUM" : "PARITY");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "cmd1",
        "cmd2",
        "err1",
        "err2",
        "setpoint_C",
        "temperature_C",
        "setpoint_F",
        "temperature_F",
        "pilot",
        "light",
        "thermostat",
        "power",
        "front",
        "fan",
        "aux",
        "flame",
        "mic",
        NULL,
};

r_device const proflame2 = {
        .name        = "SmartFire Proflame 2 remote control",
        .modulation  = OOK_PULSE_PCM,
        .short_width = 417, // 2400 baud
        .long_width  = 417,
        .gap_limit   = 1000, // 12 low amplitudes are 5000 us
        .reset_limit = 6000,
        .decode_fn   = &proflame2_decode,
        .fields      = output_fields,
};
