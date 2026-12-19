/** @file
    CED7000 Shot Timer

    Copyright (C) 2023 Pierros Papadeas <pierros@papadeas.gr>
    Modifications / additions (C) 2026 Martin Kellnberger

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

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
- X: CRC 4 bit, XOR
- E: Stop Bit

*/

#include "decoder.h"
#include <stdbool.h>

#define NUM_BITS_PREAMBLE (32)
#define NUM_BITS_DATA     (169)
#define NUM_BITS_TOTAL    (201)

/**
 * calculate 4 bit XOR CRC for one packet
 * packet has to be given without the stop-byte
 */
static uint8_t calc_nibble_xor(const uint8_t *data, size_t len)
{
    uint8_t byte_xor = 0;

    for (size_t i = 0; i < len - 1; i++) {
        byte_xor ^= data[i];
    }

    uint8_t nibble_xor = (byte_xor >> 4) ^ (byte_xor & 0x0F);
    nibble_xor ^= (data[len - 1] >> 4);

    return nibble_xor & 0x0F;
}

/**
 * Check full frame with crc and stop-byte (0xF0).
 */
static bool verify_frame(const uint8_t *frame, size_t total_len)
{
    // check if last byte is stop-byte 0xF0
    if (frame[total_len - 1] != 0xF0) {
        return false;
    }

    // check crc without stop-byte 0xF0
    uint8_t expected_crc = calc_nibble_xor(frame, total_len - 1);

    // crc in low nibble right in front of stop-byte
    uint8_t actual_crc = frame[total_len - 2] & 0x0F;

    return (expected_crc == actual_crc);
}

static int ced7000_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int lastpacketid     = -1;
    data_t *data         = NULL;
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

            // try next packet to find one with correct CRC
            if (!verify_frame(b, 11)) {
                continue;
            }

            /* Read the values */
            int id        = (b[1] & 0xF) * 1000 + (b[1] >> 4) * 100 + (b[0] & 0xF) * 10 + (b[0] >> 4);
            int count     = (b[2] & 0xF) * 10 + (b[2] >> 4);
            double final  = ((b[5] >> 4) * 10000 + (b[4] & 0xF) * 1000 + (b[4] >> 4) * 100 + (b[3] & 0xF) * 10 + (b[3] >> 4) * 1) / 100.0;
            double split  = ((b[7] & 0xF) * 10000 + (b[7] >> 4) * 1000 + (b[6] & 0xF) * 100 + (b[6] >> 4) * 10 + (b[5] & 0xF) * 1) / 100.0;
            int packet_id = ((b[9] >> 4) << 8) | ((b[8] >> 4) << 4) | (b[8] & 0x0F);

            /* clang-format off */
            if (packet_id != lastpacketid) {
                data_free(data);
                data = data_make(
                    "model",    "Model",       DATA_STRING, "CED7000",
                    "id",       "ID",          DATA_FORMAT, "%04d",    DATA_INT, id,
                    "count",    "Shot Count",  DATA_INT,    count,
                    "final",    "Final Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, final,
                    "split",    "Split Time",  DATA_FORMAT, "%.2f s", DATA_DOUBLE, split,
                    "packet_id","Packet ID",   DATA_INT, packet_id,
                    "mic",      "Integrity",   DATA_STRING, "CRC",
                    NULL);
                lastpacketid = packet_id;
            }
            /* clang-format on */

            decoder_logf(decoder, 2, __func__, "Bits: %d | Bytes: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                    ret, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10]);

            bitpos += NUM_BITS_DATA;
        }
    }

    if (data == NULL) {
        return DECODE_ABORT_EARLY;
    }

    decoder_output_data(decoder, data);
    return 1;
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
