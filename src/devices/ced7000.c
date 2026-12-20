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

#define NUM_BITS_PREAMBLE (32)
#define NUM_BITS_DATA     (169)
#define NUM_BITS_TOTAL    (201)

/**
CED7000 Shot Timer, also CED8000.

FSK_PCM with 1300 us short, 1300 us long, and 3500 us gap.
Sync is a 0xaa4d5e, then payload.
The data is repeated 3 times.

Data layout:

    II II CC FF FF FS SS SS UU UX E

- I: RFID, 16 bit LSB, reversed in order, decimal representation per 4 bits, 4 digits
- C: shot counter, 8 bit LSB, reversed in order, decimal representation per 4 bits, 2 digits
- F: final time, 20 bit LSB, reversed in order, decimal representation per 4 bits, 5 digits with 2 decimal points assumed
- S: split time, 20 bit LSB, reversed in order, decimal representation per 4 bits, 5 digits with 2 decimal points assumed
- U: unknown 12 bits, currently used as packet_id to distinguish the rows and packets on ultra fast shooting
- X: XOR 4 bit, Checksum
- E: Stop Bit

*/
static int ced7000_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // needed here to be able to update in loop and use later outside
    int lastpacketid = -1;
    uint8_t lastcorrectB[11];

    bitbuffer_t localbit = *bitbuffer;
    bitbuffer_invert(&localbit);

    uint8_t const sync_pattern[3] = {0xaa, 0x4d, 0x5e};

    for (int i = 0; i < bitbuffer->num_rows; i++) {
        int bitpos = 0;

        // check for more than one data packet per row
        while (bitpos + 190 <= bitbuffer->bits_per_row[i]) {
            bitpos = bitbuffer_search(bitbuffer, i, bitpos, sync_pattern, 24) + 24;
            if (bitpos >= bitbuffer->bits_per_row[i]) {
                break; // no or no more packet in row, skip to next row
            }

            bitbuffer_t decoded = {0};
            int ret             = 0;
            uint8_t *b;

            ret = bitbuffer_manchester_decode(&localbit, i, bitpos, &decoded, NUM_BITS_DATA);

            // 11 bytes need for correct data packet
            if (ret < 88) {
                continue;
            }

            /* Get the decoded data fields */
            /* IIIIIIII IIIIIIII CCCCCCCC FFFFFFFF FFFFFFFF FFFFSSSS
               SSSSSSSS SSSSSSSS UUUUUUUU UUUUXXXX EEEExxxx*/
            b = decoded.bb[0];

            /* Reverse the bit order per nibble */
            reflect_nibbles(b, ret / 8);

            // no stop bit
            if (b[11 - 1] != 0xF0) {
                continue;
            }

            // check xor without stop-byte 0xF0
            uint8_t expected_xor = xor_bytes(b, 11 - 2);
            expected_xor         = (expected_xor >> 4) ^ (expected_xor & 0x0F);
            expected_xor ^= (b[11 - 2] >> 4);
            expected_xor = expected_xor & 0x0F;

            // xor in low nibble right in front of stop-byte
            uint8_t actual_xor = b[11 - 2] & 0x0F;

            decoder_logf(decoder, 2, __func__, "XOR received: %02X, calculated: %02X", actual_xor, expected_xor);

            // false xor, try next packet
            if (actual_xor != expected_xor) {
                continue;
            }

            int packet_id = ((b[9] >> 4) << 8) | ((b[8] >> 4) << 4) | (b[8] & 0x0F);

            // new correct packet, save for later
            if (packet_id != lastpacketid) {
                memcpy(lastcorrectB, b, 11);
                lastpacketid = packet_id;
            }

            decoder_log_bitrow(decoder, 2, __func__, b, 88, "Bytes used for decoding:");

            bitpos += NUM_BITS_DATA;
        }
    }

    // only read and send decoded values if correct packet is in storage
    if (lastpacketid != -1) {
        /* Read the values */
        int id        = (lastcorrectB[1] & 0xF) * 1000 + (lastcorrectB[1] >> 4) * 100 + (lastcorrectB[0] & 0xF) * 10 + (lastcorrectB[0] >> 4);
        int count     = (lastcorrectB[2] & 0xF) * 10 + (lastcorrectB[2] >> 4);
        double final  = ((lastcorrectB[5] >> 4) * 10000 + (lastcorrectB[4] & 0xF) * 1000 + (lastcorrectB[4] >> 4) * 100 + (lastcorrectB[3] & 0xF) * 10 + (lastcorrectB[3] >> 4) * 1) / 100.0;
        double split  = ((lastcorrectB[7] & 0xF) * 10000 + (lastcorrectB[7] >> 4) * 1000 + (lastcorrectB[6] & 0xF) * 100 + (lastcorrectB[6] >> 4) * 10 + (lastcorrectB[5] & 0xF) * 1) / 100.0;
        int packet_id = ((lastcorrectB[9] >> 4) << 8) | ((lastcorrectB[8] >> 4) << 4) | (lastcorrectB[8] & 0x0F);

        /* clang-format off */
        data_t *data = data_make(
            "model",    "Model",       DATA_STRING, "CED7000",
            "id",       "ID",          DATA_FORMAT, "%04d",    DATA_INT, id,
            "count",    "Shot Count",  DATA_INT,    count,
            "final",    "Final Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, final,
            "split",    "Split Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, split,
            "packet_id","Packet ID",   DATA_INT, packet_id,
            "mic",      "Integrity",   DATA_STRING, "CHECKSUM",
            NULL);
        /* clang-format on */

        decoder_output_data(decoder, data);
        return 1;
    }
    else {
        return DECODE_ABORT_EARLY;
    }
}

static char const *const output_fields[] = {
        "model",
        "id",
        "count",
        "final",
        "split",
        "packet_id",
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
        .tolerance   = 20,
        .decode_fn   = &ced7000_decode,
        .disabled    = 1, // no fix id
        .fields      = output_fields,
};
