/** @file
    RFM69 decoder as used on LowPowerLabs Moteino boards.

    Copyright (C) 2025 Ian Cockett <cockettian@gmail.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

#define LENGTH_POS     5
#define DST_ID_POS     6
#define SRC_ID_POS     7
#define DATA_START_POS 9

#define HEADER_LENGTH  6
#define MAX_LENGTH     65
#define BUF_LENGTH     72

/**
Generic decoder for RFM69 radio modules as used on LowPowerLab.com Moteino boards.

    rtl_433 -s 1000k

Test data captured with sample sketch https://github.com/LowPowerLab/RFM69/blob/master/Examples/Node/Node.ino

Encryption must be disabled in the sketch (comment out `#define ENCRYPTKEY`)
Data captures from 433MHz RFM69HW_HCW board, but 868MHz models should be similar

Protocol description:

- Preamble    aaaaaa
- Sync word   2d64
- Header byte 1 - Length Byte
- Header byte 2 - Dest Address
- Header byte 3 - Src Address
- Header byte 4 - Control byte    (not sure what this does)
- n bytes variable length message.
- CRC16 checksum

*/

static int rfm69_fsk_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble_pattern[1] = {0x2d}; // 8 bits

    uint8_t message[BUF_LENGTH]; // sync word, header, payload and CRC
    uint8_t payload[MAX_LENGTH]; // length byte and payload

    unsigned posn = bitbuffer_search(bitbuffer, 0, 0, preamble_pattern, 8);

    if ((posn < 24) || (posn > 28)) {
        return DECODE_ABORT_EARLY; // Can't find bit position of sync word
    }

    bitbuffer_extract_bytes(bitbuffer, 0, posn - 24, message, BUF_LENGTH * 8); // Extract out full into our aligned buffer. Include 3x8 bits of sync word before the preamble

    unsigned payload_len = message[LENGTH_POS];

    // The length byte and payload must fit the payload buffer, the CRC must fit the message buffer
    if (payload_len + 1 > MAX_LENGTH || HEADER_LENGTH + payload_len + 2 > BUF_LENGTH) {
        return DECODE_ABORT_LENGTH; // message junk
    }
    if (posn - 24 + (HEADER_LENGTH + payload_len + 2) * 8 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH; // message truncated
    }

    bitbuffer_extract_bytes(bitbuffer, 0, posn + 16, payload, (payload_len + 1) * 8); // we need to include length byte in CRC calc

    // found the polynomial values in an old Semtech application note.
    uint16_t crc = ~crc16(payload, (payload_len + 1), 0x1021, 0x1d0f) & 0xffff;

    if (((crc >> 8) != message[HEADER_LENGTH + payload_len + 0]) ||
            ((crc & 0x00ff) != message[HEADER_LENGTH + payload_len + 1])) {
        decoder_log(decoder, 2, __func__, "CRC check failed");
        return DECODE_FAIL_MIC;
    }

    if (message[SRC_ID_POS] == 0x02) {
        message[HEADER_LENGTH + payload_len] = 0x00; // remove the checksum which is still at the end of the message buffer

        int node_id    = message[DST_ID_POS];
        int gateway_id = message[SRC_ID_POS];

        char message_str[32];
        sprintf(message_str, "%.30s", &message[DATA_START_POS]);

        /* clang-format off */
        data_t *data = data_new();
        data_str(data, "model",        "Model",           NULL,         "Moteino-RFM69");
        data_int(data, "id",           "Node Id",         NULL,         node_id);
        data_int(data, "gateway_id",   "Gateway Id",      NULL,         gateway_id);
        data_str(data, "msg",          "Message",         NULL,         message_str);
        data_str(data, "mic",          "Integrity",       NULL,         "CRC");
        /* clang-format on */

        decoder_output_data(decoder, data);
        return 1;
    }

    if (message[SRC_ID_POS] == 0xff) // your node id
    {
        // Add your own stuff
    }

    return 0;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "gateway_id",
        "msg",
        "mic",
        NULL,
};

r_device const rfm69_lowpowerlab_moteino = {
        .name        = "RFM69 LowPowerLab Moteino board (-s 1000k)",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 18,
        .long_width  = 18,
        .reset_limit = 400,
        .decode_fn   = &rfm69_fsk_decode,
        .fields      = output_fields,
};
