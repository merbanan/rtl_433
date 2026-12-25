/** @file
    CED7000 Shot Timer

    Copyright (C) 2023 Pierros Papadeas <pierros@papadeas.gr>
    Modifications / additions (C) 2026 Martin Kellnberger

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
CED7000 Shot Timer, also CED8000.

FSK_PCM with 1263 us short, 1263 us long, and 3500 us gap.
Sync is a 0xaa4d5e, then the inverted Manchester coded payload.
The data is repeated 3 times.

Data layout:

    II II CC FF FF FS SS SS XX YY E

- I: RFID, 16 bit LSB, reversed in order, decimal representation per 4 bits, 4 digits
- C: shot counter, 8 bit LSB, reversed in order, decimal representation per 4 bits, 2 digits
- F: final time, 20 bit LSB, reversed in order, decimal representation per 4 bits, 5 digits with 2 decimal points assumed
- S: split time, 20 bit LSB, reversed in order, decimal representation per 4 bits, 5 digits with 2 decimal points assumed
- X: XOR over the final time and the upper 3 split time digits
- Y: XOR over the ID, the shot counter and the lower 2 split time digits
- E: end nibble, always 0xf

*/
static int ced7000_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const sync_pattern[] = {0xaa, 0x4d, 0x5e};

    int ret       = DECODE_ABORT_EARLY;
    uint8_t *b    = NULL;
    bitbuffer_t decoded;

    // Fast shots cut off the transmission and repeats can end up in one row, so try every sync until a packet is valid
    for (int row = 0; row < bitbuffer->num_rows && !b; ++row) {
        unsigned bitpos = 0;
        while ((bitpos = bitbuffer_search(bitbuffer, row, bitpos, sync_pattern, 24) + 24) + 168 <= bitbuffer->bits_per_row[row]) {
            bitbuffer_clear(&decoded);
            bitbuffer_manchester_decode(bitbuffer, row, bitpos, &decoded, 84);
            if (decoded.bits_per_row[0] != 84) {
                ret = DECODE_FAIL_SANITY;
                continue;
            }
            bitbuffer_invert(&decoded);
            reflect_nibbles(decoded.bb[0], 11);

            uint8_t *d   = decoded.bb[0];
            uint8_t chk1 = d[3] ^ d[4] ^ (d[5] & 0xf0) ^ (d[6] << 4) ^ (d[7] << 4) ^ (d[7] >> 4);
            uint8_t chk2 = d[0] ^ d[1] ^ d[2] ^ (d[5] << 4) ^ (d[6] >> 4);
            if (chk1 != d[8] || chk2 != d[9] || d[10] != 0xf0) {
                ret = DECODE_FAIL_MIC;
                continue;
            }
            b = d;
            break;
        }
    }
    if (!b) {
        return ret;
    }

    int id       = (b[1] & 0xf) * 1000 + (b[1] >> 4) * 100 + (b[0] & 0xf) * 10 + (b[0] >> 4);
    int count    = (b[2] & 0xf) * 10 + (b[2] >> 4);
    int final_cs = (b[5] >> 4) * 10000 + (b[4] & 0xf) * 1000 + (b[4] >> 4) * 100 + (b[3] & 0xf) * 10 + (b[3] >> 4);
    int split_cs = (b[7] & 0xf) * 10000 + (b[7] >> 4) * 1000 + (b[6] & 0xf) * 100 + (b[6] >> 4) * 10 + (b[5] & 0xf);

    /* clang-format off */
    data_t *data = data_make(
            "model",    "Model",       DATA_STRING, "CED7000",
            "id",       "ID",          DATA_FORMAT, "%04d",   DATA_INT, id,
            "count",    "Shot Count",  DATA_INT,    count,
            "final",    "Final Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, final_cs * 0.01,
            "split",    "Split Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, split_cs * 0.01,
            "mic",      "Integrity",   DATA_STRING, "CHECKSUM",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "count",
        "final",
        "split",
        "mic",
        NULL,
};

r_device const ced7000 = {
        .name        = "CED7000 Shot Timer",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 1263,
        .long_width  = 1263,
        .gap_limit   = 3500,
        .reset_limit = 9000,
        .decode_fn   = &ced7000_decode,
        .disabled    = 1, // no fix id
        .fields      = output_fields,
};
