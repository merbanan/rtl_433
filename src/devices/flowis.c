/** @file
    Flowis water meter.

    Copyright (C) 2023 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    Heavily based on marlec_solar.c
    Copyright (C) 2021 Christian W. Zuckschwerdt <zany@triq.net>
*/

/**
Flowis water meter.

There are several different message types with different message lengths.
All signals are transmitted with a preamble (0xA or 0x5) and then the
syncword d391 d391. This is a popular syncword used by the CC110x transceiver
family.


Message layout type 1 (0x15 bytes of length), 4-bit nibble:

               0  1  2 3 4 5  6  7 8 9 A  B  C  ....... 0x15
    SSSS SSSS LL YY IIIIIIII ?? TTTTTTTT AA BB ???????? CC

- S 32b: 2 x 16 bit sync words d391 d391 (32 bits)
- L  8b: message length, different message types have different lengths
- Y  8b: message type (1 and 2 has been observed)
- I 32b: meter id, visible on the actual meter
- ?  8b: unknown
- T 32b: timestamp, bitpacked
- V 32b: Volume in m3
- A  8b: Alarm
- B  8b: Backflow
- ?  xb: unknown
- C 16b: CRC-16 with poly=0x8005 and init=0xFFFF over data after sync

Newer meters send a longer type 1 message (0x19 bytes of length), which has the
volume in litres at the end of the previous month as a 32 bit little-endian value
at byte offset 22. It matches the volume minus the current month of type 2.

Message type 2 uses the same length, type, meter ID and checksum fields.
The payload is seven little-endian uint16 values in litres at byte offsets
6, 8, 10, 12, 14, 16 and 18 (offset 0 is the length byte). These are monthly
consumption values: the current calendar month followed by the six preceding
months, newest first. The minimum payload length is 19 bytes, excluding the
length byte and CRC. Output values are converted to m3.

This layout was reverse engineered from FLOWIS+ meters. The monthly rotation
was observed across October/November: October consumption moved from index 0
to index 1. No timestamp, total counter or alarm fields are inferred for type 2.

Type 2 messages usually contain long runs of zeros that might cause bitstream desyncs.

*/

#include "decoder.h"

static int flowis_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const preamble[] = {
            /*0xaa, 0xaa, */ 0xaa, 0xaa, // preamble
            0xd3, 0x91, 0xd3, 0x91       // sync word
    };

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    int row = 0;
    // Validate message and reject it as fast as possible : check for preamble
    unsigned start_pos = bitbuffer_search(bitbuffer, row, 0, preamble, sizeof (preamble) * 8);

    if (start_pos == bitbuffer->bits_per_row[row]) {
        return DECODE_ABORT_EARLY; // no preamble detected
    }

    if (start_pos + (sizeof(preamble) + 1) * 8 > bitbuffer->bits_per_row[row]) {
        return DECODE_ABORT_LENGTH; // missing length byte
    }

    uint8_t len;
    bitbuffer_extract_bytes(bitbuffer, row, start_pos + sizeof (preamble) * 8, &len, 8);

    if (start_pos + sizeof(preamble) * 8 + (len + 3) * 8 > bitbuffer->bits_per_row[row]) {
        return DECODE_ABORT_LENGTH; // truncated message
    }

    uint8_t frame[256+2+1] = {0}; // uint8_t max bytes + 2 bytes crc + 1 length byte
    frame[0] = len;
    // Get frame (len don't include the length byte and the crc16 bytes)
    bitbuffer_extract_bytes(bitbuffer, row,
            start_pos + (sizeof (preamble) + 1) * 8,
            &frame[1], (len + 2) * 8);

    decoder_log_bitrow(decoder, 2, __func__, frame, (len + 1) * 8, "frame data");

    uint16_t crc = crc16(frame, len + 1, 0x8005, 0xffff);

    if ((frame[len + 1] << 8 | frame[len + 2]) != crc) {
        decoder_logf(decoder, 1, __func__, "CRC invalid %04x != %04x",
                frame[len + 1] << 8 | frame[len + 2], crc);
        return DECODE_FAIL_MIC;
    }
    uint8_t* b = frame;
    int type = b[1];

    if (type != 1 && type != 2) {
        return DECODE_ABORT_EARLY;
    }
    if ((type == 1 && len < 15) || (type == 2 && len < 19)) {
        return DECODE_ABORT_LENGTH;
    }

    int id = (uint32_t)b[5] << 24 | b[4] << 16 | b[3] << 8 | b[2];
    if (type == 2) {
        double consumption[7];
        for (int month = 0; month < 7; ++month) {
            int offset = 6 + month * 2;
            consumption[month] = (b[offset] | b[offset + 1] << 8) / 1000.0;
        }

        /* clang-format off */
        data_t *data = data_make(
                "model",                    "",                    DATA_STRING, "Flowis",
                "id",                       "Meter id",            DATA_INT,    id,
                "msg_type",                 "Message Type",        DATA_INT,    type,
                "consumption_month_0_m3",   "Current month",       DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[0],
                "consumption_month_1_m3",   "1 month ago",         DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[1],
                "consumption_month_2_m3",   "2 months ago",        DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[2],
                "consumption_month_3_m3",   "3 months ago",        DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[3],
                "consumption_month_4_m3",   "4 months ago",        DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[4],
                "consumption_month_5_m3",   "5 months ago",        DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[5],
                "consumption_month_6_m3",   "6 months ago",        DATA_FORMAT, "%.3f m3", DATA_DOUBLE, consumption[6],
                "mic",                      "Integrity",           DATA_STRING, "CRC",
                NULL);
        /* clang-format on */

        decoder_output_data(decoder, data);
        return 1;
    }
    int volume = b[13] << 16 | b[12] << 8 | b[11];

    int has_last_month = len >= 25;
    uint32_t last_month = (uint32_t)b[25] << 24 | b[24] << 16 | b[23] << 8 | b[22];

    int fts_year = b[10] >> 2;
    int fts_mth  = ((b[9]>>6) | (b[10]&3)<<2);
    int fts_day  = (b[9]&0x3E) >> 1;
    int fts_hour = (b[8]>>4) | ((b[9]&1)<<4);
    int fts_min  = ((b[8]&0xF)<<2) | ((b[7]&0xC0)>>6);
    int fts_sec  = b[7]&0x3F;
    char fts_str[20];
    snprintf(fts_str, sizeof(fts_str), "%4d-%02d-%02dT%02d:%02d:%02d", fts_year + 2000, fts_mth, fts_day, fts_hour, fts_min, fts_sec);

    /* clang-format off */
    data_t *data = data_make(
            "model",        "",             DATA_STRING, "Flowis",
            "id",           "Meter id",     DATA_INT,    id,
            "msg_type",     "Message Type", DATA_INT,    type,
            "volume_m3",    "Volume",       DATA_FORMAT, "%.3f m3", DATA_DOUBLE, volume/1000.0,
            "volume_last_month_m3", "Volume last month", DATA_COND, has_last_month, DATA_FORMAT, "%.3f m3", DATA_DOUBLE, last_month / 1000.0,
            "device_time",  "Device time",  DATA_STRING, fts_str,
            "alarm",        "Alarm",        DATA_INT,    b[15],
            "backflow",     "Backflow",     DATA_INT,    b[14],
            "mic",          "Integrity",    DATA_STRING, "CRC",
            NULL);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "msg_type",
        "volume_m3",
        "volume_last_month_m3",
        "device_time",
        "alarm",
        "backflow",
        "consumption_month_0_m3",
        "consumption_month_1_m3",
        "consumption_month_2_m3",
        "consumption_month_3_m3",
        "consumption_month_4_m3",
        "consumption_month_5_m3",
        "consumption_month_6_m3",
        "mic",
        NULL,
};

r_device const flowis = {
        .name        = "Flowis flow meters",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 10,
        .long_width  = 10,
        .reset_limit = 5000,
        .decode_fn   = &flowis_decode,
        .fields      = output_fields,
};
