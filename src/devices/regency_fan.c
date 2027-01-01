/** @file
    Decoder for Regency fan remotes.

    Copyright (C) 2020-2022 David E. Tiller

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Decoder for Regency fan remotes.

Regency fans use OOK_PULSE_PPM encoding.
The packet starts with 576 uS start pulse.
- 0 is defined as a 375 uS gap followed by a 970 uS pulse.
- 1 is defined as a 880 uS gap followed by a 450 uS pulse.

Transmissions consist of the start bit followed by bursts of 20 bits,
repeated about 11 times. The gap between the repeats is longer than 10 ms,
so each repeat is received as a message of its own.

As written, the PPM code always interprets a narrow gap as a 1 and a
long gap as a 0, however the actual data over the air is inverted,
i.e. a short gap is a 0 and a long gap is a 1. In addition, the data
is 5 nibbles long and is represented in Little-Endian format. In the
code I invert the bits and also reflect the bytes. Reflection introduces
an additional nibble at bit offsets 16-19, so the data is expressed a 3
complete bytes.

The examples below are _after_ inversion and reflection (MSB's are on
the left).

Packet layout:

     Bit number
     0  1  2  3  4  5  6  7  8  9  10 11 12 13 14 15 16 17 18 19 20 21 22 23
      CHANNEL  |  COMMAND  |            VALUE       | 0  0  0  0| 4 bit checksum

CHANNEL is determined by the bit switches in the battery compartment. All
switches in the 'off' position result in a channel of 15, implying that the
switches pull the address lines down when in the on position.

COMMAND is one of the following:

- 1 (0x01)
    value: (0xc0, unused).

- 2 (0x02)
    value: 0x01-0x07. On my remote, the speeds are shown as 8 - value.

- 4 (0x04)
    value: 0x00-0x63. The value is the intensity percentage.
           0x00 is off, 0x63 is 99% (full).

- 5 (0x05)
    value: 0x00 is 'off', 0x01 is on.

- 6 (0x06)
    value: 0x07 is one way, 0x83 is the other.

The CHECKSUM is calculated by adding the nibbles of the first two bytes
and ANDing the result with 0x0f.

*/

static int regency_fan_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    char const *const command_names[] = {
            /* 0  */ "invalid",
            /* 1  */ "fan_speed",
            /* 2  */ "fan_speed",
            /* 3  */ "invalid",
            /* 4  */ "light_intensity",
            /* 5  */ "light_delay",
            /* 6  */ "fan_direction",
            /* 7  */ "invalid",
            /* 8  */ "invalid",
            /* 9  */ "invalid",
            /* 10 */ "invalid",
            /* 11 */ "invalid",
            /* 12 */ "invalid",
            /* 13 */ "invalid",
            /* 14 */ "invalid",
            /* 15 */ "invalid",
    };

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }
    if (bitbuffer->bits_per_row[0] != 21) {
        return DECODE_ABORT_LENGTH;
    }

    bitbuffer_invert(bitbuffer);

    // The start bit is always 0
    if (bitbuffer->bb[0][0] & 0x80) {
        return DECODE_ABORT_EARLY;
    }

    // Row is 1 start bit + 20 data bits; bitbuffer_extract_bytes' own
    // end-of-length masking zero-pads the last 4 bits for reflect_bytes().
    uint8_t bytes[3];
    bitbuffer_extract_bytes(bitbuffer, 0, 1, bytes, 20);
    reflect_bytes(bytes, 3);

    // Calculate nibble sum and compare
    int checksum = add_nibbles(bytes, 2) & 0x0f;
    if (checksum != bytes[2]) { // Sum is in byte 2
        decoder_logf(decoder, 2, __func__, "Checksum failure: expected %x, got %x", bytes[2], checksum);
        return DECODE_FAIL_MIC;
    }

    // Now that message "envelope" has been validated, start parsing data.
    int command = bytes[0] >> 4;    // Command and Channel are in byte 0
    int channel = ~bytes[0] & 0x0f; // Command and Channel are in byte 0
    int value   = bytes[1];         // Value is in byte 1

    char value_string[64] = {0};

    switch (command) {
    case 1: // stop, only 0xc0 is documented
        if (value != 0xc0) {
            decoder_logf(decoder, 2, __func__, "Implausible stop value: %d", value);
            return DECODE_FAIL_SANITY;
        }
        snprintf(value_string, sizeof(value_string), "stop");
        break;

    case 2: // fan speed, documented range 0x01-0x07
        if (value < 0x01 || value > 0x07) {
            decoder_logf(decoder, 2, __func__, "Implausible fan speed value: %d", value);
            return DECODE_FAIL_SANITY;
        }
        snprintf(value_string, sizeof(value_string), "speed %d", value);
        break;

    case 4: // light intensity, documented range 0x00-0x63 (99% full)
        if (value > 0x63) {
            decoder_logf(decoder, 2, __func__, "Implausible light intensity value: %d", value);
            return DECODE_FAIL_SANITY;
        }
        snprintf(value_string, sizeof(value_string), "%d %%", value);
        break;

    case 5: // light delay, only 0x00 (off) and 0x01 (on) are documented
        if (value != 0x00 && value != 0x01) {
            decoder_logf(decoder, 2, __func__, "Implausible light delay value: %d", value);
            return DECODE_FAIL_SANITY;
        }
        snprintf(value_string, sizeof(value_string), "%s", value == 0 ? "off" : "on");
        break;

    case 6: // fan direction, only 0x07 and 0x83 are documented
        if (value != 0x07 && value != 0x83) {
            decoder_logf(decoder, 2, __func__, "Implausible fan direction value: %d", value);
            return DECODE_FAIL_SANITY;
        }
        snprintf(value_string, sizeof(value_string), "%s", value == 0x07 ? "clockwise" : "counter-clockwise");
        break;

    default:
        decoder_logf(decoder, 2, __func__, "Unknown command: %d", command);
        return DECODE_FAIL_SANITY;
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",     NULL,         "Regency-Remote");
    data_int(data, "id",               "",     NULL,         channel);
    data_int(data, "channel",          "",     NULL,         channel); // deprecated, use "id"
    data_str(data, "command",          "",     NULL,         command_names[command]);
    data_str(data, "value",            "",     NULL,         value_string);
    data_str(data, "mic",              "",     NULL,         "CHECKSUM");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "type",
        "channel",
        "command",
        "value",
        "mic",
        NULL,
};

r_device const regency_fan = {
        .name        = "Regency Ceiling Fan Remote (-f 303.75M to 303.96M)",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 580,
        .long_width  = 976,
        .gap_limit   = 8000,
        .reset_limit = 14000,
        .decode_fn   = &regency_fan_decode,
        .fields      = output_fields,
};
