/** @file
    LoRa PHY decoding, from the symbols of a frame to a packet.

    Gray coding, interleaver, Hamming code, header, whitening, and CRC. The
    symbols come from the demodulator in lora_fm.c.

    The decoding flow is based on LoRaPHY and the accompanying paper:
    https://github.com/jkadbear/LoRaPHY
    https://dl.acm.org/doi/10.1145/3546869

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "lora.h"
#include "bit_util.h"

#include <limits.h>
#include <string.h>

#define LORA_MIN_SF 7U
#define LORA_MAX_SF 12U
#define LORA_MAX_SYMBOLS 640U
#define LORA_REPAIR_MAX_CHANGES 8U

static uint8_t const whitening_bytes[LORA_MAX_PAYLOAD_LEN] = {
        0xff, 0xfe, 0xfc, 0xf8, 0xf0, 0xe1, 0xc2, 0x85, 0x0b, 0x17, 0x2f, 0x5e, 0xbc, 0x78, 0xf1, 0xe3,
        0xc6, 0x8d, 0x1a, 0x34, 0x68, 0xd0, 0xa0, 0x40, 0x80, 0x01, 0x02, 0x04, 0x08, 0x11, 0x23, 0x47,
        0x8e, 0x1c, 0x38, 0x71, 0xe2, 0xc4, 0x89, 0x12, 0x25, 0x4b, 0x97, 0x2e, 0x5c, 0xb8, 0x70, 0xe0,
        0xc0, 0x81, 0x03, 0x06, 0x0c, 0x19, 0x32, 0x64, 0xc9, 0x92, 0x24, 0x49, 0x93, 0x26, 0x4d, 0x9b,
        0x37, 0x6e, 0xdc, 0xb9, 0x72, 0xe4, 0xc8, 0x90, 0x20, 0x41, 0x82, 0x05, 0x0a, 0x15, 0x2b, 0x56,
        0xad, 0x5b, 0xb6, 0x6d, 0xda, 0xb5, 0x6b, 0xd6, 0xac, 0x59, 0xb2, 0x65, 0xcb, 0x96, 0x2c, 0x58,
        0xb0, 0x61, 0xc3, 0x87, 0x0f, 0x1f, 0x3e, 0x7d, 0xfb, 0xf6, 0xed, 0xdb, 0xb7, 0x6f, 0xde, 0xbd,
        0x7a, 0xf5, 0xeb, 0xd7, 0xae, 0x5d, 0xba, 0x74, 0xe8, 0xd1, 0xa2, 0x44, 0x88, 0x10, 0x21, 0x43,
        0x86, 0x0d, 0x1b, 0x36, 0x6c, 0xd8, 0xb1, 0x63, 0xc7, 0x8f, 0x1e, 0x3c, 0x79, 0xf3, 0xe7, 0xce,
        0x9c, 0x39, 0x73, 0xe6, 0xcc, 0x98, 0x31, 0x62, 0xc5, 0x8b, 0x16, 0x2d, 0x5a, 0xb4, 0x69, 0xd2,
        0xa4, 0x48, 0x91, 0x22, 0x45, 0x8a, 0x14, 0x29, 0x52, 0xa5, 0x4a, 0x95, 0x2a, 0x54, 0xa9, 0x53,
        0xa7, 0x4e, 0x9d, 0x3b, 0x77, 0xee, 0xdd, 0xbb, 0x76, 0xec, 0xd9, 0xb3, 0x67, 0xcf, 0x9e, 0x3d,
        0x7b, 0xf7, 0xef, 0xdf, 0xbf, 0x7e, 0xfd, 0xfa, 0xf4, 0xe9, 0xd3, 0xa6, 0x4c, 0x99, 0x33, 0x66,
        0xcd, 0x9a, 0x35, 0x6a, 0xd4, 0xa8, 0x51, 0xa3, 0x46, 0x8c, 0x18, 0x30, 0x60, 0xc1, 0x83, 0x07,
        0x0e, 0x1d, 0x3a, 0x75, 0xea, 0xd5, 0xaa, 0x55, 0xab, 0x57, 0xaf, 0x5f, 0xbe, 0x7c, 0xf9, 0xf2,
        0xe5, 0xca, 0x94, 0x28, 0x50, 0xa1, 0x42, 0x84, 0x09, 0x13, 0x27, 0x4f, 0x9f, 0x3f, 0x7f,
};

static uint8_t hamming_decode(uint8_t word, unsigned redundancy)
{
    if (redundancy >= 7) {
        unsigned const b1 = (word >> 0) & 1;
        unsigned const b2 = (word >> 1) & 1;
        unsigned const b3 = (word >> 2) & 1;
        unsigned const b4 = (word >> 3) & 1;
        unsigned const b5 = (word >> 4) & 1;
        unsigned const b6 = (word >> 5) & 1;
        unsigned const b7 = (word >> 6) & 1;
        unsigned const p2 = b7 ^ b4 ^ b2 ^ b1;
        unsigned const p3 = b5 ^ b3 ^ b2 ^ b1;
        unsigned const p5 = b6 ^ b4 ^ b3 ^ b2;
        unsigned const syndrome = p2 * 4 + p3 * 2 + p5;
        static uint8_t const corrections[8] = {0, 0, 0, 4, 0, 8, 1, 2};
        word ^= corrections[syndrome];
    }
    return word & 0x0f;
}

static void deinterleave(uint16_t const *symbols, unsigned symbol_count,
        unsigned ppm, uint8_t *codewords)
{
    for (unsigned out = 0; out < ppm; ++out) {
        unsigned const rotated_bit = ppm - 1 - out;
        uint8_t word = 0;
        for (unsigned row = 0; row < symbol_count; ++row) {
            unsigned const source_bit = (rotated_bit + row) % ppm;
            unsigned const value = symbols[row] >> (ppm - 1 - source_bit) & 1;
            word |= value << row;
        }
        codewords[out] = word;
    }
}

static void gray_code_symbols(uint16_t const *symbols, unsigned count,
        unsigned spreading_factor, unsigned low_data_rate, uint16_t *gray)
{
    unsigned const mask = (1U << spreading_factor) - 1;
    int bin_offset = 0;
    unsigned previous = 1;
    for (unsigned i = 0; i < count; ++i) {
        unsigned value = symbols[i];
        if (low_data_rate) {
            unsigned const delta = (value - previous) & 3;
            bin_offset -= delta < 2 ? (int)delta : (int)delta - 4;
            previous = value;
            value = (value + bin_offset) & mask;
        }
        value = i < 8 || low_data_rate ? value / 4 : (value - 1) & mask;
        gray[i] = (uint16_t)(value ^ (value >> 1));
    }
}

/// The PHY header at the start of a frame.
typedef struct {
    uint8_t payload_len;
    uint8_t coding_rate;
    unsigned symbol_count; ///< of the frame, header included
} lora_header_t;

/** Decode the header from the first eight Gray coded symbols.

    Returns 0 if the checksum is bad or if there is no payload or no payload
    CRC. The codewords after the header belong to the payload.
*/
static int decode_header(uint16_t const *gray, unsigned spreading_factor,
        unsigned low_data_rate, uint8_t *codewords, lora_header_t *header)
{
    /* The bits of the length, coding rate, and CRC flag in each checksum bit. */
    static uint16_t const masks[5] = {0xf00, 0x8e1, 0x49a, 0x257, 0x12f};

    deinterleave(gray, 8, spreading_factor - 2, codewords);
    unsigned value = 0;
    for (unsigned i = 0; i < 5; ++i) {
        value = value << 4 | hamming_decode(codewords[i], 8);
    }
    unsigned const fields = value >> 8;
    for (unsigned i = 0; i < 5; ++i) {
        unsigned const bits = fields & masks[i];
        if ((unsigned)parity8((uint8_t)(bits >> 8 ^ bits)) != (value >> (4 - i) & 1)) {
            return 0;
        }
    }
    header->payload_len = (uint8_t)(fields >> 4);
    header->coding_rate = fields >> 1 & 7;
    if (!header->payload_len || !(fields & 1)
            || header->coding_rate < 1 || header->coding_rate > 4) {
        return 0;
    }

    int const numerator = 2 * (int)header->payload_len - (int)spreading_factor + 11;
    unsigned const denominator = spreading_factor - 2 * low_data_rate;
    unsigned const blocks = numerator > 0
            ? ((unsigned)numerator + denominator - 1) / denominator : 0;
    header->symbol_count = 8 + (4 + header->coding_rate) * blocks;
    return 1;
}

static lora_symbols_result_t lora_decode_symbols_mode(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, uint32_t bandwidth,
        unsigned low_data_rate, lora_packet_t *packet,
        unsigned *expected_symbol_count)
{
    if (!symbols || !packet || spreading_factor < LORA_MIN_SF
            || spreading_factor > LORA_MAX_SF || !bandwidth) {
        return LORA_SYMBOLS_INVALID;
    }
    if (symbol_count < 8) {
        return LORA_SYMBOLS_INCOMPLETE;
    }

    uint16_t gray[LORA_MAX_SYMBOLS];
    if (symbol_count > LORA_MAX_SYMBOLS) {
        return LORA_SYMBOLS_INVALID;
    }
    gray_code_symbols(symbols, symbol_count, spreading_factor, low_data_rate, gray);

    uint8_t codewords[LORA_MAX_SF];
    lora_header_t header;
    if (!decode_header(gray, spreading_factor, low_data_rate, codewords, &header)) {
        return LORA_SYMBOLS_INVALID;
    }
    unsigned const payload_len = header.payload_len;
    unsigned const coding_rate = header.coding_rate;
    unsigned const expected_symbols = header.symbol_count;
    if (expected_symbol_count) {
        *expected_symbol_count = expected_symbols;
    }
    if (symbol_count < expected_symbols) {
        return LORA_SYMBOLS_INCOMPLETE;
    }

    /* Header leftovers plus whole interleaver blocks: the last block can
       hold up to LORA_MAX_SF - 1 nibbles past the payload and CRC. */
    uint8_t nibbles[2 * (LORA_MAX_PAYLOAD_LEN + 2) + 2 * LORA_MAX_SF];
    unsigned nibble_count = 0;
    for (unsigned i = 5; i < spreading_factor - 2; ++i) {
        nibbles[nibble_count++] = hamming_decode(codewords[i], 8);
    }
    unsigned const redundancy = coding_rate + 4;
    unsigned const payload_ppm = spreading_factor - 2 * low_data_rate;
    for (unsigned offset = 8; offset + redundancy <= expected_symbols; offset += redundancy) {
        if (nibble_count + payload_ppm > sizeof(nibbles)) {
            return LORA_SYMBOLS_INVALID;
        }
        deinterleave(&gray[offset], redundancy, payload_ppm, codewords);
        for (unsigned i = 0; i < payload_ppm; ++i) {
            nibbles[nibble_count++] = hamming_decode(codewords[i], redundancy);
        }
    }

    uint8_t bytes[LORA_MAX_PAYLOAD_LEN + 3];
    unsigned const byte_count = nibble_count / 2;
    if (byte_count < payload_len + 2) {
        return LORA_SYMBOLS_INVALID;
    }
    for (unsigned i = 0; i < byte_count && i < sizeof(bytes); ++i) {
        bytes[i] = nibbles[2 * i] | nibbles[2 * i + 1] << 4;
    }

    for (unsigned i = 0; i < payload_len; ++i) {
        packet->payload[i] = bytes[i] ^ whitening_bytes[i];
    }

    uint16_t crc;
    if (payload_len == 1) {
        crc = packet->payload[0];
    }
    else if (payload_len == 2) {
        crc = (uint16_t)packet->payload[1] | (uint16_t)packet->payload[0] << 8;
    }
    else {
        /* LoRa uses the unreflected 0x1021 CRC with an all-zero initial value,
           which is rtl_433's standard crc16() configuration below. Its two
           transmitted CRC bytes are folded into the final payload bytes by
           the PHY whitening/interleaving process, hence the reconstruction
           instead of a direct received-word comparison. */
        uint16_t const base = crc16(packet->payload, payload_len - 2,
                0x1021, 0x0000);
        uint8_t const low = (uint8_t)base ^ packet->payload[payload_len - 1];
        uint8_t const high = (uint8_t)(base >> 8) ^ packet->payload[payload_len - 2];
        crc = (uint16_t)low | (uint16_t)high << 8;
    }
    if (bytes[payload_len] != (uint8_t)crc || bytes[payload_len + 1] != (uint8_t)(crc >> 8)) {
        return LORA_SYMBOLS_INVALID;
    }

    packet->payload_len = payload_len;
    packet->spreading_factor = spreading_factor;
    packet->coding_rate = coding_rate;
    return LORA_SYMBOLS_VALID;
}

lora_symbols_result_t lora_decode_symbols_ex(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, uint32_t bandwidth,
        lora_packet_t *packet, unsigned *expected_symbol_count)
{
    unsigned const preferred_mode = spreading_factor >= LORA_MIN_SF
            && spreading_factor <= LORA_MAX_SF
            && bandwidth <= (((1U << spreading_factor) * 1000 - 1) / 16);
    unsigned incomplete_symbols = 0;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        lora_packet_t decoded = {0};
        unsigned expected = 0;
        lora_symbols_result_t const result = lora_decode_symbols_mode(symbols,
                symbol_count, spreading_factor, bandwidth,
                preferred_mode ^ attempt, &decoded, &expected);
        if (result == LORA_SYMBOLS_VALID) {
            *packet = decoded;
            if (expected_symbol_count) {
                *expected_symbol_count = expected;
            }
            return result;
        }
        if (result == LORA_SYMBOLS_INCOMPLETE
                && (!incomplete_symbols || expected < incomplete_symbols)) {
            incomplete_symbols = expected;
        }
    }
    if (incomplete_symbols) {
        if (expected_symbol_count) {
            *expected_symbol_count = incomplete_symbols;
        }
        return LORA_SYMBOLS_INCOMPLETE;
    }
    return symbol_count < 8 ? LORA_SYMBOLS_INCOMPLETE : LORA_SYMBOLS_INVALID;
}

int lora_decode_symbols(uint16_t const *symbols, unsigned symbol_count,
        unsigned spreading_factor, uint32_t bandwidth, lora_packet_t *packet)
{
    return lora_decode_symbols_ex(symbols, symbol_count, spreading_factor,
            bandwidth, packet, NULL) == LORA_SYMBOLS_VALID;
}

typedef struct {
    uint16_t index;
    int8_t delta;
} lora_symbol_alternative_t;

/** Count detectable parity failures in the payload FEC blocks. */
static unsigned payload_fec_errors(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor,
        unsigned low_data_rate)
{
    uint16_t gray[LORA_MAX_SYMBOLS];
    uint8_t codewords[LORA_MAX_SF];
    lora_header_t header;
    gray_code_symbols(symbols, symbol_count, spreading_factor,
            low_data_rate, gray);
    if (!decode_header(gray, spreading_factor, low_data_rate, codewords, &header)
            || header.coding_rate > 2 || symbol_count < header.symbol_count) {
        return UINT_MAX;
    }
    unsigned const coding_rate = header.coding_rate;
    unsigned const expected_symbols = header.symbol_count;

    unsigned errors = 0;
    unsigned const redundancy = coding_rate + 4;
    unsigned const payload_ppm = spreading_factor - 2 * low_data_rate;
    for (unsigned offset = 8; offset + redundancy <= expected_symbols;
            offset += redundancy) {
        deinterleave(&gray[offset], redundancy, payload_ppm, codewords);
        for (unsigned i = 0; i < payload_ppm; ++i) {
            uint8_t const word = codewords[i];
            if (coding_rate == 1) {
                errors += (unsigned)parity8(word & 0x1f);
            }
            else {
                unsigned const b1 = word >> 0 & 1;
                unsigned const b2 = word >> 1 & 1;
                unsigned const b3 = word >> 2 & 1;
                unsigned const b4 = word >> 3 & 1;
                unsigned const b5 = word >> 4 & 1;
                unsigned const b6 = word >> 5 & 1;
                errors += b5 ^ b3 ^ b2 ^ b1;
                errors += b6 ^ b4 ^ b3 ^ b2;
            }
        }
    }
    return errors;
}

typedef struct {
    uint16_t symbols[LORA_MAX_SYMBOLS];
    lora_symbol_alternative_t alternatives[2 * LORA_MAX_SYMBOLS];
    unsigned alternative_count;
    unsigned symbol_count;
    unsigned spreading_factor;
    uint32_t bandwidth;
    unsigned low_data_rate;
    unsigned trials;
    unsigned max_trials;
    unsigned nodes;
    unsigned max_nodes;
    lora_packet_t *packet;
} lora_repair_state_t;

static int repair_symbol_search(lora_repair_state_t *state, unsigned first,
        unsigned current_errors, unsigned depth)
{
    unsigned const mask = (1U << state->spreading_factor) - 1;
    for (unsigned i = first; i < state->alternative_count
            && state->trials < state->max_trials
            && state->nodes < state->max_nodes; ++i) {
        state->nodes += 1;
        lora_symbol_alternative_t const alternative =
                state->alternatives[i];
        uint16_t const original = state->symbols[alternative.index];
        state->symbols[alternative.index] = (uint16_t)((original + mask + 1
                    + alternative.delta) & mask);
        unsigned const errors = payload_fec_errors(state->symbols,
                state->symbol_count, state->spreading_factor,
                state->low_data_rate);
        if (errors < current_errors) {
            unsigned next = i + 1;
            while (next < state->alternative_count
                    && state->alternatives[next].index
                        == alternative.index) {
                next += 1;
            }
            if (!errors) {
                state->trials += 1;
                if (lora_decode_symbols_mode(state->symbols,
                            state->symbol_count, state->spreading_factor,
                            state->bandwidth, state->low_data_rate,
                            state->packet, NULL) == LORA_SYMBOLS_VALID) {
                    return 1;
                }
            }
            else if (depth < LORA_REPAIR_MAX_CHANGES
                    && repair_symbol_search(state, next, errors,
                        depth + 1)) {
                return 1;
            }
        }
        state->symbols[alternative.index] = original;
    }
    return 0;
}

static int repair_symbols_mode(uint16_t const *symbols, unsigned symbol_count,
        unsigned spreading_factor, uint32_t bandwidth,
        unsigned low_data_rate, lora_packet_t *packet, unsigned max_trials)
{
    unsigned const errors = payload_fec_errors(symbols, symbol_count,
            spreading_factor, low_data_rate);
    if (!errors || errors == UINT_MAX) {
        return 0;
    }
    lora_repair_state_t state = {
            .symbol_count = symbol_count,
            .spreading_factor = spreading_factor,
            .bandwidth = bandwidth,
            .low_data_rate = low_data_rate,
            .max_trials = max_trials,
            .max_nodes = max_trials > UINT_MAX / 8
                    ? UINT_MAX : max_trials * 8,
            .packet = packet,
    };
    memcpy(state.symbols, symbols, symbol_count * sizeof(*symbols));
    unsigned const mask = (1U << spreading_factor) - 1;
    for (unsigned i = 8; i < symbol_count; ++i) {
        uint16_t const original = state.symbols[i];
        for (int delta = -1; delta <= 1; delta += 2) {
            state.symbols[i] = (uint16_t)((original + mask + 1 + delta)
                    & mask);
            if (payload_fec_errors(state.symbols, symbol_count,
                        spreading_factor, low_data_rate) < errors) {
                lora_symbol_alternative_t const alternative = {(uint16_t)i, (int8_t)delta};
                state.alternatives[state.alternative_count++] = alternative;
            }
        }
        state.symbols[i] = original;
    }
    return repair_symbol_search(&state, 0, errors, 1);
}

int lora_decode_symbols_repaired(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, uint32_t bandwidth,
        lora_packet_t *packet, unsigned max_trials)
{
    if (!symbols || !packet || !max_trials || symbol_count < 8
            || symbol_count > LORA_MAX_SYMBOLS
            || spreading_factor < LORA_MIN_SF
            || spreading_factor > LORA_MAX_SF || !bandwidth) {
        return 0;
    }
    unsigned const preferred_mode = bandwidth
            <= (((1U << spreading_factor) * 1000 - 1) / 16);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        unsigned const low_data_rate = preferred_mode ^ attempt;
        if (lora_decode_symbols_mode(symbols, symbol_count,
                    spreading_factor, bandwidth, low_data_rate, packet,
                    NULL) == LORA_SYMBOLS_VALID
                || repair_symbols_mode(symbols, symbol_count,
                    spreading_factor, bandwidth, low_data_rate, packet,
                    max_trials)) {
            return 1;
        }
    }
    return 0;
}

#ifdef _TEST
#include <stdio.h>

static int check_symbols(char const *name, uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, unsigned coding_rate,
        uint8_t const *expected, unsigned expected_len)
{
    lora_packet_t packet = {0};
    if (!lora_decode_symbols(symbols, symbol_count,
                spreading_factor, 125000, &packet)) {
        fprintf(stderr, "lora: %s failed to decode\n", name);
        return 0;
    }
    if (packet.payload_len != expected_len || packet.coding_rate != coding_rate
            || memcmp(packet.payload, expected, expected_len)) {
        fprintf(stderr, "lora: %s payload mismatch\n", name);
        return 0;
    }
    return 1;
}

int main(void)
{
    uint16_t const cotech_symbols[] = {
            109, 9, 97, 61, 29, 109, 57, 121,
            50, 122, 9, 20, 24, 26, 101, 38, 109, 3, 56, 21,
            55, 96, 29, 52, 28, 5, 113, 103, 44, 51, 43, 72, 19,
    };
    uint8_t const cotech_expected[] = {
            0xd4, 0xce, 0xa0, 0x00, 0x00, 0x37, 0x00, 0x09,
            0x34, 0x61, 0x2f, 0xff, 0xfb, 0xfb, 0x45,
    };
    uint8_t const expected[] = {
            0x40, 0xda, 0x1b, 0x01, 0x26, 0x80, 0x34, 0x12,
            0x01, 0xaa, 0x55, 0x10, 0x20, 0x30, 0x40,
    };
    uint16_t const sf7[] = {
            109, 9, 97, 61, 29, 109, 57, 121, 99, 106, 55, 41, 94, 119, 82, 87,
            112, 65, 35, 93, 57, 76, 14, 31, 127, 94, 59, 44, 115, 38, 23, 50, 111,
    };
    uint16_t const sf8[] = {
            145, 121, 197, 97, 53, 37, 145, 69, 79, 181, 220, 53, 188, 222, 94, 108,
            118, 45, 54, 253, 28, 21, 216, 154, 247, 3, 111, 48, 50, 77, 145, 41,
            172, 171, 171, 150, 182, 166,
    };
    uint16_t const sf9[] = {
            273, 181, 473, 221, 141, 57, 281, 141, 296, 38, 211, 27, 163, 290, 487, 280,
            283, 318, 476, 259, 385, 41, 452, 510, 454, 396, 430, 134, 250, 327, 339,
            428, 425, 492, 246, 299,
    };
    uint16_t const sf10[] = {
            365, 185, 801, 545, 309, 153, 965, 485, 148, 750, 874, 1011, 882, 705,
            533, 763, 443, 698, 656, 874, 657, 224, 31, 399, 441, 192, 712, 562, 323,
            736, 827, 375, 684, 683, 683, 598, 726, 662, 683, 683,
    };
    uint16_t const sf11[] = {
            365, 885, 1825, 989, 433, 1753, 1125, 953, 293, 1497, 1325, 1049, 273,
            1769, 1305, 1473, 1625, 401, 573, 1533, 1477, 1653, 297, 1349, 1361,
            1705, 341, 257,
    };
    uint16_t const sf12[] = {
            3729, 1157, 3269, 2013, 841, 549, 2329, 1145, 2193, 2797, 1385, 2829,
            1165, 705, 441, 325, 653, 1429, 657, 221, 3653, 1213, 709, 1485, 2365, 669,
    };
    lora_packet_t packet = {0};

    if (!lora_decode_symbols(cotech_symbols,
                sizeof(cotech_symbols) / sizeof(*cotech_symbols),
                7, 500000, &packet)) {
        fprintf(stderr, "lora: failed to decode valid symbol stream\n");
        return 1;
    }
    if (packet.payload_len != sizeof(cotech_expected)
            || memcmp(packet.payload, cotech_expected, sizeof(cotech_expected))) {
        fprintf(stderr, "lora: decoded payload mismatch\n");
        return 1;
    }

    if (lora_decode_symbols(cotech_symbols,
                sizeof(cotech_symbols) / sizeof(*cotech_symbols) - 1,
                7, 500000, &packet)) {
        fprintf(stderr, "lora: accepted a truncated packet\n");
        return 1;
    }
    unsigned expected_symbols = 0;
    if (lora_decode_symbols_ex(cotech_symbols,
                sizeof(cotech_symbols) / sizeof(*cotech_symbols) - 1,
                7, 500000, &packet, &expected_symbols)
                    != LORA_SYMBOLS_INCOMPLETE
            || expected_symbols
                    != sizeof(cotech_symbols) / sizeof(*cotech_symbols)) {
        fprintf(stderr, "lora: truncated packet length was not recovered\n");
        return 1;
    }
    if (!check_symbols("SF7", sf7, sizeof(sf7) / sizeof(*sf7), 7, 1,
                expected, sizeof(expected))
            || !check_symbols("SF8", sf8, sizeof(sf8) / sizeof(*sf8), 8, 2,
                expected, sizeof(expected))
            || !check_symbols("SF9", sf9, sizeof(sf9) / sizeof(*sf9), 9, 3,
                expected, sizeof(expected))
            || !check_symbols("SF10", sf10, sizeof(sf10) / sizeof(*sf10), 10, 4,
                expected, sizeof(expected))
            || !check_symbols("SF11", sf11, sizeof(sf11) / sizeof(*sf11), 11, 1,
                expected, sizeof(expected))
            || !check_symbols("SF12", sf12, sizeof(sf12) / sizeof(*sf12), 12, 2,
                expected, sizeof(expected))) {
        return 1;
    }

    uint16_t damaged_sf7[sizeof(sf7) / sizeof(*sf7)];
    memcpy(damaged_sf7, sf7, sizeof(sf7));
    damaged_sf7[8] += 1;
    damaged_sf7[19] -= 1;
    damaged_sf7[27] += 1;
    if (lora_decode_symbols(damaged_sf7,
                sizeof(damaged_sf7) / sizeof(*damaged_sf7), 7, 125000,
                &packet)
            || !lora_decode_symbols_repaired(damaged_sf7,
                sizeof(damaged_sf7) / sizeof(*damaged_sf7), 7, 125000,
                &packet, 64)
            || packet.payload_len != sizeof(expected)
            || memcmp(packet.payload, expected, sizeof(expected))) {
        fprintf(stderr, "lora: bounded symbol repair failed\n");
        return 1;
    }

    fprintf(stderr, "lora: tests passed\n");
    return 0;
}
#endif
