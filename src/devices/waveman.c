/** @file
    Example of a generic remote using PT2260/PT2262 SC2260/SC2262 EV1527 protocol.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

*/

/**
Example of a generic remote using PT2260/PT2262 SC2260/SC2262 EV1527 protocol.

fixed bit width of 1445 us
short pulse is 357 us (1/4th)
long pulse is 1064 (3/4th)
a packet is 15 pulses, the last pulse (short) is sync pulse
packet gap is 11.5 ms

note that this decoder uses:
short-short (1 1 by the demod) as 0 (per protocol),
short-long (1 0 by the demod) as 1 (F per protocol),
long-long (0 0 by the demod) not used (1 per protocol).
*/

#include "decoder.h"

static int waveman_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t *b    = bitbuffer->bb[0];
    uint8_t nb[3] = {0}; // maps a pair of bits to two states, 1 0 -> 1 and 1 1 -> 0
    char id_str[2];
    int i;

    /* TODO: iterate through all rows */

    /* Reject codes of wrong length */
    if (25 != bitbuffer->bits_per_row[0])
        return DECODE_ABORT_LENGTH;

    /*
     * Catch the case triggering false positive for other transmitters.
     * example: Brennstuhl RCS 2044SN
     * TODO: is this message valid at all??? if not then put more validation below
     *       instead of this special case
     */
    if (0xFF == b[0] &&
            0xFF == b[1] &&
            0xFF == b[2])
        return DECODE_ABORT_EARLY;

    /* Test if the bit stream has every even bit set to one */
    if (((b[0] & 0xaa) != 0xaa) || ((b[1] & 0xaa) != 0xaa) || ((b[2] & 0xaa) != 0xaa))
        return DECODE_FAIL_SANITY;

    /* Extract data from the bit stream */
    for (i = 0; i < 3; ++i) {
        nb[i] = ((b[i] & 0x40) ? 0x00 : 0x01)
                | ((b[i] & 0x10) ? 0x00 : 0x02)
                | ((b[i] & 0x04) ? 0x00 : 0x04)
                | ((b[i] & 0x01) ? 0x00 : 0x08);
    }

    // Only 0xe (ON) and 0x6 (OFF) are valid states in real captures; any other
    // value was previously still accepted and reported as "OFF", silently
    // letting 14 of 16 possible nibble values through as a false decode.
    if (nb[2] != 0xe && nb[2] != 0x6) {
        decoder_logf(decoder, 2, __func__, "implausible state nibble: %x", nb[2]);
        return DECODE_FAIL_SANITY;
    }

    id_str[0] = 'A' + nb[0];
    id_str[1] = '\0';

    /* clang-format off */
    data = data_new();
    data_str(data, "model",    "",     NULL,         "Waveman-Switch");
    data_str(data, "id",       "",     NULL,         id_str);
    data_int(data, "channel",  "",     NULL,         (nb[1] >> 2) + 1);
    data_int(data, "button",   "",     NULL,         (nb[1] & 3) + 1);
    data_str(data, "state",    "",     NULL,         (nb[2] == 0xe) ? "ON" : "OFF");
    /* clang-format on */
    decoder_output_data(decoder, data);

    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "channel",
        "button",
        "state",
        NULL,
};

r_device const waveman = {
        .name        = "Waveman Switch Transmitter",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 357,
        .long_width  = 1064,
        .gap_limit   = 1400,
        .reset_limit = 12000,
        .sync_width  = 0,   // No sync bit used
        .tolerance   = 200,
        .decode_fn   = &waveman_callback,
        .fields      = output_fields,
};
