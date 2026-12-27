/** @file
    Atlantic HP 270 CH heat pump water heater and remote.

    Copyright (C) 2026 WaterPAC contributors

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Atlantic HP 270 CH heat pump water heater, 868.26 MHz, 2-FSK, 9600 symbols/s.

Manchester 10 = 1, 01 = 0, MSB first. The remote polls about every 10 minutes.
Requests and replies are independent events with the heater ID as the common key.

    46 4c LL 00 60 SS SS [payload] DD DD XX 77

- LL: number of bytes following LL. Requests are 24 bytes, replies 44 or 48.
- SS, DD: big-endian source and destination IDs, reversed in the reply.
- XX: XOR of bytes from offset 3 through the destination ID inclusive.
- Request: 07 46 mode target, then 70 and 74 records. The 74 record carries
  the service test selector and level at offsets 17 and 19.
- Reply: 08 45 equipment flags, then four-byte records from offset 12.
  Sensor records contain a tag, two seven-bit bytes and their respective
  high bits in bits 0 and 1 of the last byte. Values are signed tenths of C.
*/
static int atlantic_hp270_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    // Two preamble bytes followed by Manchester "FL".
    static uint8_t const sync[] = {0x99, 0x99, 0x65, 0x69, 0x65, 0xa5};
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    unsigned bits = bitbuffer->bits_per_row[0];
    unsigned pos  = bitbuffer_search(bitbuffer, 0, 0, sync, 48);
    if (pos == bits) {
        return DECODE_ABORT_EARLY;
    }
    pos += 16;
    if (pos + 24 * 16 > bits) {
        return DECODE_ABORT_LENGTH;
    }

    bitbuffer_t packet = {0};
    unsigned available = (bits - pos) / 2;
    bitbuffer_manchester_decode(bitbuffer, 0, pos, &packet, available < 384 ? available : 384);
    bitbuffer_invert(&packet);
    if (packet.bits_per_row[0] < 24 * 8) {
        return DECODE_ABORT_LENGTH;
    }
    uint8_t const *b = packet.bb[0];
    int len          = b[2] + 3;
    if ((len != 24 && len != 44 && len != 48) || packet.bits_per_row[0] < len * 8) {
        return DECODE_ABORT_LENGTH;
    }
    if (b[3] != 0 || b[4] != 0x60 || b[len - 1] != 0x77) {
        return DECODE_FAIL_SANITY;
    }
    if (xor_bytes(b + 3, len - 4) != 0) {
        return DECODE_FAIL_MIC;
    }

    int src = (b[5] << 8) | b[6];
    int dst = (b[len - 4] << 8) | b[len - 3];
    if (!src || !dst || src == dst) {
        return DECODE_FAIL_SANITY;
    }

    if (len == 24) {
        int heater = dst;
        int remote = src;
        if (b[7] != 7 || b[8] != 0x46 || b[12] != 0x70 || b[16] != 0x74) {
            return DECODE_FAIL_SANITY;
        }

        int target       = b[10];
        int selector     = b[17];
        int level        = b[19];
        char const *mode = "Unknown";
        int valid_target = 0;
        switch (b[9]) {
        case 0x30:
            mode         = "Auto";
            valid_target = target >= 50 && target <= 62;
            break;
        case 0x38:
            mode         = "Boost";
            valid_target = target == 62;
            break;
        case 0x48:
            mode         = "Eco";
            valid_target = target >= 40 && target <= 55;
            break;
        }

        // Auto 0x0c was observed during scheduled off periods, not a 12 C target.
        char const *tests[] = {"", "P1", "P2", "P3", "Unknown", "P4"};
        char const *test    = selector <= 5 ? tests[selector] : "Unknown";
        char const *setting = "Unknown";
        if (selector <= 5 && selector != 4) {
            if (level == 0) {
                setting = "OFF";
            }
            else if (level == 100) {
                setting = selector == 2 ? "HI" : "ON";
            }
            else if (selector == 2 && level == 50) {
                setting = "LO";
            }
        }

        /* clang-format off */
        data_t *data = data_new();
        data_str(data, "model",                "",                 NULL,         "Atlantic-HP270CH");
        data_int(data, "id",                   "Heater ID",        NULL,         heater);
        data_int(data, "remote_id",            "Remote ID",        NULL,         remote);
        data_str(data, "type",                 "Message",          NULL,         "Request");
        data_str(data, "mode",                 "Mode",             NULL,         mode);
        data_int(data, "setpoint_raw",         "Raw setpoint",     NULL,         target);
        if (valid_target) {
            data_dbl(data, "setpoint_C",           "Setpoint",         "%.1f C",     (float)target);
        }
        if (selector) {
            data_str(data, "test",                 "Service test",     NULL,         test);
        }
        if (selector) {
            data_str(data, "setting",              "Test setting",     NULL,         setting);
        }
        data_str(data, "mic",                  "Integrity",        NULL,         "CHECKSUM");
        /* clang-format on */
        decoder_output_data(decoder, data);
        return 1;
    }

    int heater = src;
    int remote = dst;
    if (b[7] != 8 || b[8] != 0x45) {
        return DECODE_FAIL_SANITY;
    }

    // Tags in T01..T05 display order. The wire order differs.
    static uint8_t const tags[] = {0x61, 0x64, 0x6f, 0x73, 0x65};
    float temp[5]  = {0};
    unsigned found = 0;
    for (int i = 12; i < len - 4; i += 4) {
        for (int j = 0; j < 5; ++j) {
            if (b[i] != tags[j]) {
                continue;
            }
            int hi    = b[i + 1];
            int lo    = b[i + 2];
            int flags = b[i + 3];
            if (hi > 127 || lo > 127 || flags > 3 || (found & (1u << j))) {
                return DECODE_FAIL_SANITY;
            }
            hi |= (flags & 1) << 7;
            lo |= (flags & 2) << 6;
            temp[j] = (int16_t)((hi << 8) | lo) * 0.1f;
            found |= 1u << j;
        }
    }
    if (found != 0x1f) {
        return DECODE_FAIL_SANITY;
    }

    int state = b[9];
    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",                    "",                   NULL,         "Atlantic-HP270CH");
    data_int(data, "id",                       "Heater ID",          NULL,         heater);
    data_int(data, "remote_id",                "Remote ID",          NULL,         remote);
    data_str(data, "type",                     "Message",            NULL,         "Reply");
    data_dbl(data, "temperature_C",            "Tank water",         "%.1f C",     temp[2]);
    data_dbl(data, "inlet_temperature_C",      "Inlet air",          "%.1f C",     temp[0]);
    data_dbl(data, "lower_temperature_C",      "Lower evaporator",   "%.1f C",     temp[1]);
    data_dbl(data, "upper_temperature_C",      "Upper evaporator",   "%.1f C",     temp[3]);
    data_dbl(data, "outlet_temperature_C",     "Compressor outlet",  "%.1f C",     temp[4]);
    data_int(data, "equipment",                "Equipment flags",    NULL,         state);
    data_int(data, "compressor",               "Compressor",         NULL,         !!(state & 0x01));
    data_int(data, "electric",                 "Electric heater",    NULL,         !!(state & 0x04));
    data_int(data, "fan",                      "Fan",                NULL,         !!(state & 0x08));
    data_int(data, "external",                 "External request",   NULL,         !!(state & 0x10));
    data_str(data, "mic",                      "Integrity",          NULL,         "CHECKSUM");
    /* clang-format on */
    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "remote_id",
        "type",
        "mode",
        "setpoint_raw",
        "setpoint_C",
        "test",
        "setting",
        "temperature_C",
        "inlet_temperature_C",
        "lower_temperature_C",
        "upper_temperature_C",
        "outlet_temperature_C",
        "equipment",
        "compressor",
        "electric",
        "fan",
        "external",
        "mic",
        NULL,
};

r_device const atlantic_hp270 = {
        .name        = "Atlantic HP 270 CH heat pump water heater and remote",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 104,
        .long_width  = 104,
        .reset_limit = 2000,
        .decode_fn   = &atlantic_hp270_decode,
        .fields      = output_fields,
};
