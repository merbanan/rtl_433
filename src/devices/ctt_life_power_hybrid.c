/** @file
    Cellular Tracking Technologies (CTT) LifeTag/PowerTag/HybridTag.

    Copyright (C) 2025 Jonathan Caicedo <jonathan@jcaicedo.com>
    Credit to https://github.com/tve for the CTT tag implementation details via their work on RadioJay (https://radiojay.org/) and Motus Test Tags (https://github.com/tve/motus-test-tags).

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/
/** @fn static int ctt_decode(r_device *decoder, bitbuffer_t *bitbuffer)
Cellular Tracking Technologies (https://celltracktech.com/) LifeTag/PowerTag/HybridTag.

The CTT LifeTag/PowerTag/HybridTag is a lightweight transmitter used for wildlife tracking and research - most commonly used with the Motus Wildlife Tracking System (https://motus.org/).
The tags transmit a unique identifier (ID) at a fixed bitrate of 25 kbps using Frequency Shift Keying (FSK) modulation on 434 MHz.

The packet format consists of:

- PREAMBLE: 24 bits of alternating 1/0 (0xAA if byte-aligned) for receiver bit-clock sync (preamble length can be shorter, depending on hardware)
- SYNC:     2 bytes fixed pattern 0xD3, 0x91 marking the packet start
- ID:       20-bit tag ID encoded into 4 bytes (5 bits per byte) using a 32-entry dictionary
- CRC:      1-byte SMBus CRC-8 over the 4 encoded ID bytes

    AA AA AA   D3 91   78 55 4C 33   58
   |--------| |-----| |-----------| |--|
    Preamble   Sync        ID       CRC

    A beep is a single packet.

- LifeTag: programmed with a standard 5-second beep rate.
- PowerTag: user-defined beep rate.
- HybridTag: transmits a beep every 2-15 seconds.

There's a 20-bit subset of the 32-bit ID space set aside for Motus tag use. We set `valid_motus` to true if all 4 bytes of the ID are present in the Motus code dictionary.
However, `valid_motus` not being set doesn't mean that a tag is invalid, just that it's not recognized as a tag used with Motus.

*/

#include "decoder.h"

static const uint8_t sync[2] = {0xD3, 0x91};

static const uint8_t motus_code[32] = {
        0x00, 0x07, 0x19, 0x1E, 0x2A, 0x2D, 0x33, 0x34,
        0x4B, 0x4C, 0x52, 0x55, 0x61, 0x66, 0x78, 0x7F,
        0x80, 0x87, 0x99, 0x9E, 0xAA, 0xAD, 0xB3, 0xB4,
        0xCB, 0xCC, 0xD2, 0xD5, 0xE1, 0xE6, 0xF8, 0xFF};

// Helper: check if a byte is in motus_code
static int byte_in_motus_code(uint8_t b)
{
    for (int j = 0; j < 32; ++j) {
        if (b == motus_code[j])
            return 1;
    }
    return 0;
}

static int ctt_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    int events = 0;
    int saw_bad_crc = 0;

    // Expect at least sync + payload (56 bits), but allow extra (e.g., preamble)
    const int min_bits = 56;

    for (int row = 0; row < bitbuffer->num_rows; ++row) {
        if (bitbuffer->bits_per_row[row] < min_bits) {
            continue; // DECODE_ABORT_LENGTH?
        }

        // Search for sync (allow 0 bit errors initially; increase to 2 for noisy signals)
        unsigned sync_pos = bitbuffer_search(bitbuffer, row, 0, sync, 16); // 2 bytes = 16 bits

        if (sync_pos >= bitbuffer->bits_per_row[row]) {
            continue; // DECODE_ABORT_EARLY?
        }

        // Ensure enough bits after sync for ID (4B) + CRC (1B) = 40 bits
        if (sync_pos + 16 + 40 > bitbuffer->bits_per_row[row]) {
            continue; // DECODE_ABORT_EARLY?
        }

        // Extract 5 bytes after sync
        uint8_t payload[5];
        bitbuffer_extract_bytes(bitbuffer, row, sync_pos + 16, payload, 40);

        // SMBus CRC-8 over the 4 encoded ID bytes.
        uint8_t calc_crc = crc8(payload, 4, 0x07, 0x00);
        if (calc_crc != payload[4]) {
            decoder_logf(decoder, 2, __func__, "CRC fail (calc 0x%02X != rx 0x%02X)", calc_crc, payload[4]);
            saw_bad_crc = 1;
            continue;
        }

        uint32_t id =
                ((uint32_t)payload[0] << 24) |
                ((uint32_t)payload[1] << 16) |
                ((uint32_t)payload[2] << 8) |
                (uint32_t)payload[3];

        // Check if all 4 ID bytes are in the Motus code dictionary; indicates a Motus-registered tag
        int motus_tag =
                byte_in_motus_code(payload[0]) &&
                byte_in_motus_code(payload[1]) &&
                byte_in_motus_code(payload[2]) &&
                byte_in_motus_code(payload[3]);

        /* clang-format off */
        data_t *data = data_new();
        data_str(data, "model",       "",                        NULL,         "CTT-Tag");
        data_int(data, "id",          "Tag ID",                  "0x%08X",     id);
        data_int(data, "valid_motus", "Valid Motus tag",         NULL,         motus_tag);
        data_str(data, "mic",         "Integrity",               NULL,         "CRC");
        /* clang-format on */

        decoder_output_data(decoder, data);
        events++;
    }

    return events > 0 ? events : saw_bad_crc ? DECODE_FAIL_MIC : 0;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "valid_motus",
        "mic",
        NULL,
};

r_device const ctt_life_power_hybrid = {
        .name       = "Cellular Tracking Technologies LifeTag/PowerTag/HybridTag",
        .modulation = FSK_PULSE_PCM,
        /* at BR=25 kbps, bit_time=40µs*/
        .short_width = 40,
        .long_width  = 40,
        .reset_limit = 500, /* 500 µs: slightly above max run of 0's */
        .decode_fn   = &ctt_decode,
        .fields      = output_fields,
        .disabled    = 0,
};
