/** @file
    First Alert / BRK OneLink Smoke/CO Detector.

    Copyright (C) 2026 William Reading

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"
#include "abuf.h"

/**
The captures come from the SCO500 and SMCO500V.

The Si4420 transmits near 913.32 MHz. The two FSK tones are about 150 kHz
apart, and each NRZ bit lasts about 113 us (8840 bit/s).
Receive with -f 913.32M; the original IQ captures decode using
-s 1000k -Y classic -Y filter=50000 -Y minlevel=-30 -Y minsnr=6.
Use -vv -F log to see the seven data bytes of each CRC-verified frame.

Recovered frame (MSB first):

    alternating preamble | 2d d4 | HH HH HH EE LL SS UU | CC CC | trailing bits

- H: shared household ID. These three bytes match the id read back from
  a Smoke Bridge paired to the detector.
- E: observed event values: 00 inactive, 10 low battery, 20 button-test
  or silence, 40 carbon monoxide, 80 smoke.
- L: configured location: 00 No Location, 0e Basement, 0f Child's Bedroom,
  10 Dining Room, 11 Family Room, 12 Guest Bedroom, 13 Hallway, 14 Kitchen,
  15 Living Room, 16 Master Bedroom, 17 Office, 18 Utility Room.
- S: during the CO bump-gas test the detector announced 500 ppm and sent
  02 here. It sent 00 during the smoke and button tests.
- U: seventh data byte, meaning unknown.
- C: CRC-16/UMTS over the seven data bytes, MSB first, polynomial 0x8005,
  initial value and final XOR zero, big-endian. Sync and tail are excluded.
  Example: 31 52 cd 40 17 02 10 gives ef 4f.

The preamble is approximately six bytes, but startup and slicing can alter
the recovered length. Typical sync-aligned rows contain 93 bits: 16 sync,
56 data, 16 CRC and 5 trailing bits. The CRC covers only the data bytes.
*/

enum {
    PREAMBLE_BITS = 24,       // Require three alternating bytes immediately before sync.
    SYNC_BYTES = 2,
    HOUSE_BYTES = 3,
    PAYLOAD_BYTES = 7,
    CODEWORD_BYTES = PAYLOAD_BYTES + 2, // The big-endian CRC follows the payload.
    CRC16_UMTS_POLY = 0x8005, // x^16 + x^15 + x^2 + 1; leading term implicit.
    CRC_FRAME_BITS = 8 * (SYNC_BYTES + CODEWORD_BYTES),
};

// Read the flags from high to low so a combination like 0xc0 becomes
// "smoke|co". Any bits in the low nibble share the label "unknown".
static void format_event(unsigned code, char *event, size_t size)
{
    static const struct {
        unsigned mask;
        char const *name;
    } flags[] = {
        {0x80, "smoke"},
        {0x40, "co"},
        {0x20, "test"},
        {0x10, "low_battery"},
        {0x0f, "unknown"},
    };
    abuf_t buf;
    abuf_init(&buf, event, size);
    if (!code)
        abuf_cat(&buf, "inactive");
    for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        if (code & flags[i].mask) {
            if (buf.tail != buf.head)
                abuf_cat(&buf, "|");
            abuf_cat(&buf, flags[i].name);
        }
    }
}

static int firstalert_onelink_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static uint8_t const sync[SYNC_BYTES] = {0x2d, 0xd4};
    int events = 0;
    int saw_bad_crc = 0;

    for (unsigned row = 0; row < bitbuffer->num_rows; ++row) {
        unsigned row_bits = bitbuffer->bits_per_row[row];
        if (row_bits < PREAMBLE_BITS + CRC_FRAME_BITS || row_bits > BITBUF_COLS * 8)
            continue;
        unsigned pos = PREAMBLE_BITS;
        while (pos + CRC_FRAME_BITS <= row_bits) {
            pos = bitbuffer_search(bitbuffer, row, pos, sync, 8 * SYNC_BYTES);
            if (pos > row_bits - CRC_FRAME_BITS)
                break;

            // Look just before sync: the alternating preamble can start
            // with either a one (aa) or a zero (55).
            uint8_t preamble[PREAMBLE_BITS / 8];
            bitbuffer_extract_bytes(bitbuffer, row, pos - PREAMBLE_BITS,
                    preamble, PREAMBLE_BITS);
            if ((preamble[0] != 0xaa && preamble[0] != 0x55)
                    || preamble[1] != preamble[0] || preamble[2] != preamble[0]) {
                ++pos;
                continue;
            }

            // Only the seven data bytes and their CRC are needed here.
            uint8_t body[CODEWORD_BYTES];
            bitbuffer_extract_bytes(bitbuffer, row, pos + 8 * SYNC_BYTES,
                    body, 8 * CODEWORD_BYTES);

            // Including the two transmitted CRC bytes gives a zero remainder.
            if (crc16(body, CODEWORD_BYTES, CRC16_UMTS_POLY, 0) != 0) {
                // A later sync in this row may still lead to a valid frame.
                saw_bad_crc = 1;
                ++pos;
                continue;
            }

            decoder_log_bitrow(decoder, 1, __func__, body, 8 * PAYLOAD_BYTES, "OneLink payload");

            char house[2 * HOUSE_BYTES + 1];
            bitrow_snprint(body, 8 * HOUSE_BYTES, house, sizeof(house));

            // The event flags and location follow the three-byte household ID.
            unsigned event_code = body[3];
            unsigned location = body[4];

            char event[sizeof("smoke|co|test|low_battery|unknown")];
            format_event(event_code, event, sizeof(event));

            data_t *data = data_make(
                    "model",                 "",                         DATA_STRING, "FirstAlert-OneLink",
                    "id",                    "Household ID",             DATA_STRING, house,
                    "event",                 "Observed event",           DATA_STRING, event,
                    "house_code",            "House code",               DATA_STRING, house,
                    "location",              "Location code",            DATA_INT, location,
                    "mic",                   "Integrity",                DATA_STRING, "CRC",
                    NULL);
            if (!data)
                return events;
            decoder_output_data(decoder, data);
            ++events;
            pos += CRC_FRAME_BITS;
        }
    }
    if (events)
        return events;
    if (saw_bad_crc)
        return DECODE_FAIL_MIC;
    return DECODE_ABORT_EARLY;
}

static char const *const output_fields[] = {
        "model", "id", "event", "house_code", "location", "mic", NULL,
};

r_device const firstalert_onelink = {
        .name        = "First Alert / BRK OneLink Smoke/CO Detector",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 113.122,
        .long_width  = 113.122,
        .reset_limit = 5000,
        .decode_fn   = &firstalert_onelink_decode,
        .fields      = output_fields,
};
