/** @file
    LoRa PHY decoding, from the symbols of a frame to a packet.

    Copyright (C) 2026 Benjamin Larsson <banan@ludd.ltu.se>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#ifndef INCLUDE_LORA_H_
#define INCLUDE_LORA_H_

#include <stdint.h>

#define LORA_MAX_PAYLOAD_LEN 255

typedef struct {
    uint8_t payload[LORA_MAX_PAYLOAD_LEN];
    unsigned payload_len;
    unsigned spreading_factor;
    unsigned coding_rate;
    unsigned sync_word;
    uint32_t bandwidth;
    uint64_t start_offset;
    uint64_t end_offset;
} lora_packet_t;

typedef enum {
    LORA_SYMBOLS_INVALID = -1,
    LORA_SYMBOLS_INCOMPLETE = 0,
    LORA_SYMBOLS_VALID = 1,
} lora_symbols_result_t;

/** Decode an explicit-header LoRa symbol stream.

    This entry point is primarily useful for PHY tests. The payload is returned
    only when both the PHY header checksum and payload CRC are valid.
*/
int lora_decode_symbols(uint16_t const *symbols, unsigned symbol_count,
        unsigned spreading_factor, uint32_t bandwidth, lora_packet_t *packet);

/** Inspect or decode an explicit-header LoRa symbol stream.

    Unlike lora_decode_symbols(), this reports a valid PHY header whose
    declared payload has not arrived yet. On INCOMPLETE or VALID,
    @p expected_symbol_count receives the exact frame length in symbols.
    Both standard and nonstandard low-data-rate optimization settings are
    tried so callers can use the PHY header and CRC to select the mode.
*/
lora_symbols_result_t lora_decode_symbols_ex(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, uint32_t bandwidth,
        lora_packet_t *packet, unsigned *expected_symbol_count);

/** Retry a failed CR 4/5 or 4/6 stream using FEC-guided adjacent bins.

    Only symbol changes that reduce the payload Hamming parity syndrome are
    combined. The payload CRC selects a result, and @p max_trials bounds the
    number of parity-clean candidates tested.
*/
int lora_decode_symbols_repaired(uint16_t const *symbols,
        unsigned symbol_count, unsigned spreading_factor, uint32_t bandwidth,
        lora_packet_t *packet, unsigned max_trials);

#endif /* INCLUDE_LORA_H_ */
