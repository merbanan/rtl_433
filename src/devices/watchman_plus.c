/** @file
    Kingspan/Watchman Plus (Niveau) oil tank monitor, older probe sensor.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Kingspan/Watchman Plus (Niveau) oil tank monitor, older probe sensor.

A probe in the tank with a display that shows 0 to 9 or F for full. Not the
ultrasonic Watchman Sonic, see oil_watchman.c and oil_watchman_advanced.c.
Manual: https://www.commercialfuelsolutions.co.uk/downloads/manuals/oil_watchman.pdf

Each bit is sent as a group of equal OOK pulses, the gaps have the same width
as the pulses:

- 1: 5 pulses of 3250 us
- 0: 4 pulses of 4060 us

The message starts with 12 one bits. Then follow bytes with a start bit (0),
8 data bits LSB first and a stop bit (1):

    II II II FL SS       older sensors, or if the level sensor is disconnected
    II II II XX FL SS

- I: 24 bit ID, the serial number on the label is its octal value,
     least significant byte first
- X: 8 bit unknown, 0x13 or 0x0d
- F: 4 bit flags: 0x8 battery low, 0x2 bund sensor fault, 0x1 liquid in the bund
- L: 4 bit level, 0 to 9, 10 is F (full), 15 is a level sensor fault
- S: 8 bit checksum, the sum of all bytes is 0

The flags and the checksum were found by klohner and gconey in #2133.

See issues #2133 and #3604, https://groups.google.com/g/rtl_433/c/VJSPl7h0848
*/

static int watchman_plus_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // A message has 12 + 5 * 10 or 6 * 10 bits with 4 or 5 pulses each
    if (bitbuffer->num_rows != 1 || bitbuffer->bits_per_row[0] < 200 || bitbuffer->bits_per_row[0] > 400) {
        return DECODE_ABORT_LENGTH;
    }

    // Convert each group of equal pulses to bits
    bitbuffer_t bits = {0};
    uint8_t *row     = bitbuffer->bb[0];
    unsigned len     = bitbuffer->bits_per_row[0];
    for (unsigned pos = 0; pos < len;) {
        unsigned bit   = bitrow_get_bit(row, pos);
        unsigned start = pos;
        while (pos < len && bitrow_get_bit(row, pos) == bit) {
            pos++;
        }
        unsigned pulses = bit ? 5 : 4;
        for (unsigned n = (pos - start + 2) / pulses; n > 0; --n) {
            bitbuffer_add_bit(&bits, bit);
        }
    }

    // The end of the preamble and the first start bit
    uint8_t const preamble[] = {0xff, 0x00};
    unsigned pos = bitbuffer_search(&bits, 0, 0, preamble, 9) + 8;

    uint8_t b[6] = {0};
    int msg_len  = bits.bits_per_row[0] < pos + 59 ? 5 : 6;
    for (int i = 0; i < msg_len; ++i, pos += 10) {
        if (pos + 9 > bits.bits_per_row[0]) {
            return DECODE_ABORT_LENGTH;
        }
        // The last stop bit can be missing
        int stop = pos + 9 < bits.bits_per_row[0] ? bitrow_get_bit(bits.bb[0], pos + 9) : 1;
        if (bitrow_get_bit(bits.bb[0], pos) != 0 || stop != 1) {
            return DECODE_FAIL_SANITY;
        }
        b[i] = reverse8(bitrow_get_byte(bits.bb[0], pos + 1));
    }

    if ((add_bytes(b, msg_len) & 0xff) != 0) {
        return DECODE_FAIL_MIC;
    }

    unsigned id     = ((unsigned)b[2] << 16) | (b[1] << 8) | b[0];
    int status      = b[msg_len - 2];
    int battery_low = status >> 7;
    int bund_fault  = (status >> 5) & 1;
    int bund_alarm  = (status >> 4) & 1;
    int level       = status & 0x0f;
    int level_fault = level > 10;

    char id_str[9];
    snprintf(id_str, sizeof(id_str), "%08o", id);
    char level_str[2] = {level > 9 ? 'F' : (char)('0' + level), 0};

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Watchman-Plus");
    data_str(data, "id",           "",             NULL,         id_str);
    if (!level_fault) {
        data_str(data, "level",        "Level",        NULL,         level_str);
    }
    data_int(data, "level_fault",  "Level fault",  NULL,         level_fault);
    data_int(data, "bund_alarm",   "Bund alarm",   NULL,         bund_alarm);
    data_int(data, "bund_fault",   "Bund fault",   NULL,         bund_fault);
    data_int(data, "battery_ok",   "Battery",      NULL,         !battery_low);
    data_str(data, "mic",          "Integrity",    NULL,         "CHECKSUM");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "level",
        "level_fault",
        "bund_alarm",
        "bund_fault",
        "battery_ok",
        "mic",
        NULL,
};

r_device const watchman_plus = {
        .name        = "Kingspan/Watchman Plus (Niveau) oil tank monitor",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 3250,
        .long_width  = 4060,
        .reset_limit = 12000,
        .decode_fn   = &watchman_plus_decode,
        .fields      = output_fields,
};
