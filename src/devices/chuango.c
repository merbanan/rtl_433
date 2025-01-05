/** @file
    Chuango Security Technology.

    Copyright (C) 2015 Tommy Vestermark

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

*/
/**
Chuango Security Technology.

Likely based on HS1527 or compatible

Tested devices:
- G5 GSM/SMS/RFID Touch Alarm System (Alarm, Disarm, ...)
- DWC-100 Door sensor (Default: Normal Zone)
- DWC-102 Door sensor (Default: Normal Zone)
- KP-700 Wireless Keypad (Arm, Disarm, Home Mode, Alarm!)
- PIR-900 PIR sensor (Default: Home Mode Zone)
- RC-80 Remote Control (Arm, Disarm, Home Mode, Alarm!)
- SMK-500 Smoke sensor (Default: 24H Zone)
- WI-200 Water sensor (Default: 24H Zone)
- newer DWC-102 additionally generates a cmd=12 signal on door/windows being closed
- Compustar 700R Car Remote
- Compustar 900R Car Remote

Note: simple 24 bit fixed ID protocol (x1527 style) and should be handled by the flex decoder.

*/

#include "decoder.h"

static int chuango_callback(r_device *decoder, bitbuffer_t *bitbuffer)
{
    data_t *data;
    uint8_t *b;
    int id;
    int cmd;
    char const *cmd_str;

    if (bitbuffer->bits_per_row[0] != 25)
        return DECODE_ABORT_LENGTH;
    b = bitbuffer->bb[0];

    b[0] = ~b[0];
    b[1] = ~b[1];
    b[2] = ~b[2];

    // Validate package
    if (!(b[3] & 0x80)                           // Last bit (MSB here) is always 1
            || (!b[0] && !b[1] && !(b[2] & 0xF0))) // Reduce false positives. ID 0x00000 not supported
        return DECODE_ABORT_EARLY;

    id  = (b[0] << 12) | (b[1] << 4) | (b[2] >> 4); // ID is 20 bits (Ad: "1 Million combinations" :-)
    cmd = b[2] & 0x0F;

    switch (cmd) {
    case 0xF: cmd_str = "?"; break;
    case 0xE: cmd_str = "?"; break;
    case 0xD: cmd_str = "Low Battery"; break;
    case 0xC: cmd_str = "Closing"; break;
    case 0xB: cmd_str = "24H Zone"; break;
    case 0xA: cmd_str = "Single Delay Zone"; break;
    case 0x9: cmd_str = "?"; break;
    case 0x8: cmd_str = "Arm"; break;
    case 0x7: cmd_str = "Normal Zone"; break;
    case 0x6: cmd_str = "Home Mode Zone"; break;
    case 0x5: cmd_str = "On"; break;
    case 0x4: cmd_str = "Home Mode"; break;
    case 0x3: cmd_str = "Tamper"; break;
    case 0x2: cmd_str = "Alarm"; break;
    case 0x1: cmd_str = "Disarm"; break;
    case 0x0: cmd_str = "Test"; break;
    default: cmd_str = ""; break;
    }

    /* clang-format off */
    data = data_new();
    data_str(data, "model",    "",             NULL,         "Chuango-Security");
    data_int(data, "id",       "ID",           NULL,         id);
    data_str(data, "cmd",      "CMD",          NULL,         cmd_str);
    data_int(data, "cmd_id",   "CMD_ID",       NULL,         cmd);
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "cmd",
        "cmd_id",
        NULL,
};

r_device const chuango = {
        .name        = "Chuango Security Technology",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 568,  // Pulse: Short 568 us, Long 1704 us
        .long_width  = 1704, // Gaps:  Short 568 us, Long 1696 us
        .reset_limit = 1800, // Intermessage Gap 17200 us (individually for now)
        .sync_width  = 0,    // No sync bit used
        .tolerance   = 160,
        .decode_fn   = &chuango_callback,
        .disabled    = 1, // fixed code with no checksum, see issue #3611
        .fields      = output_fields,
};
