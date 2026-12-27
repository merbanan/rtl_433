/** @file
    ERT Standard Consumption Message (SCM) sensors.

    Copyright (C) 2020 Benjamin Larsson.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
ERT Standard Consumption Message (SCM) sensors.

Random information:

https://github.com/bemasher/rtlamr

https://en.wikipedia.org/wiki/Encoder_receiver_transmitter

https://patentimages.storage.googleapis.com/df/23/d3/f0c33d9b2543ff/WO2007030826A2.pdf

96-bit Itron® Standard Consumption Message protocol
https://www.smartmetereducationnetwork.com/uploads/how-to-tell-if-I-have-a-ami-dte-smart-advanced-meter/Itron%20Centron%20Meter%20Technical%20Guide1482163-201106090057150.pdf (page 28)

Data layout:

    SAAA AAAA  AAAA AAAA  AAAA A
    iiR PPTT TTEE CCCC CCCC CCCC  CCCC CCCC  CCCC IIII  IIII IIII  IIII IIII  IIII XXXX XXXX XXXX  XXXX

- S - Sync bit
- A - Preamble
- i - ERT ID Most Significant bits
- R - Reserved
- P - Physical tamper
- T - ERT Type (4 and 7 are mentioned in the pdf)
- E - Encoder Tamper
- C - Consumption data
- I - ERT ID Least Significant bits
- X - CRC (polynomial 0x6F63)

https://web.archive.org/web/20090828043201/http://www.openamr.org/wiki/ItronERTModel45

*/

static int ert_scm_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    uint8_t const sync[] = {0x2a, 0x60}; // the last 16 bits of the sync bit and preamble

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    // The first bits can be missing. A long last pulse, if the last bit is a 0, adds an extra bit.
    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, sync, 16);
    if (pos >= bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_EARLY;
    }
    pos += 11; // start with the last 5 bits of the preamble, all 0, to have full bytes
    if (pos + 80 > bitbuffer->bits_per_row[0]) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t b[10];
    bitbuffer_extract_bytes(bitbuffer, 0, pos, b, 80);

    if (crc16(b, 10, 0x6F63, 0)) {
        return DECODE_FAIL_MIC;
    }

    int ert_id           = ((b[0] & 0x06) << 23) | (b[5] << 16) | (b[6] << 8) | b[7];
    int physical_tamper  = (b[1] & 0xC0) >> 6;
    int ert_type         = (b[1] >> 2) & 0x0F;
    int encoder_tamper   = b[1] & 0x03;
    int consumption_data = (b[2] << 16) | (b[3] << 8) | b[4];

    // All zeros has a valid CRC
    if (ert_id == 0) {
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",           "",                 NULL,         "ERT-SCM");
    data_int(data, "id",              "Id",               NULL,         ert_id);
    data_int(data, "physical_tamper", "Physical Tamper",  NULL,         physical_tamper);
    data_int(data, "ert_type",        "ERT Type",         NULL,         ert_type);
    data_int(data, "encoder_tamper",  "Encoder Tamper",   NULL,         encoder_tamper);
    data_int(data, "consumption_data","Consumption Data", NULL,         consumption_data);
    data_str(data, "mic",             "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "physical_tamper",
        "ert_type",
        "encoder_tamper",
        "consumption_data",
        "mic",
        NULL,
};

r_device const ert_scm = {
        .name        = "ERT Standard Consumption Message (SCM)",
        .modulation  = OOK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = 30,
        .long_width  = 0, // not used
        .gap_limit   = 0,
        .reset_limit = 64,
        .decode_fn   = &ert_scm_decode,
        .fields      = output_fields,
};
