/** @file
    Forever Young RTH11 "RF433 Temp & Humidity Sensor".

    Copyright (C) 2026 dktzde

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

#define RTH11_BITS          80
#define RTH11_PREAMBLE_BITS 31
#define RTH11_ROW_MIN       161 // 80 x "01" and the leading pulse
#define RTH11_ROW_MAX       260 // 80 x "001", the leading pulse and the next sync pulse
#define RTH11_SYMBOL_ZERO   (0x40000000 | 2) // "01"
#define RTH11_SYMBOL_ONE    (0x20000000 | 3) // "001"

/**
Forever Young RTH11 "RF433 Temp & Humidity Sensor".

Sold by Shenzhen Forever Young Technology Co., Ltd as a sub device of the Tuya Wi-Fi weather station
(gateway WS06, "P80-FLY RTH11", also sold as eMylo RTH11). The label reads
"RF433 Temp & Humidity Sensor, Model: RTH11, Batch Number A2604", 2 x AAA, IP65.
The sensor sends every hour, or immediately when the temperature changes by 0.5 K or more
or the humidity by 5 % or more.

Flex decoder equivalent (without the CRC check, which flex cannot do):

    rtl_433 -f 433.92M -X "n=RTH11,m=FSK_PCM,s=416,l=416,r=4000,preamble={31}a5294a52,symbol_zero={2}4,symbol_one={3}2,unique"

Modulation:

- FSK, 433.92 MHz, the pulse (F1) is always about 416 us long,
  the gap (F2) is 416 us for a 0 bit and 832 us for a 1 bit (PPM on the gap).
- There is no FSK_PULSE_PPM, so the signal is sliced as FSK_PULSE_PCM with a clock of 416 us
  and the PPM symbols (01 = 0, 001 = 1) are decoded with extract_bits_symbols().
- A burst starts with a sync pulse of 3.2 ms + 3.2 ms gap, then the 80 bit packet is repeated up to 9 times,
  each repeat preceded by a sync pulse of 1.3 to 1.5 ms + 3.2 ms gap. The sync gap splits the repeats into rows.

Packet layout, 80 bits, each byte is sent LSB first (shown here after reversing each byte):

    PP HH LL II II TT FT HH CC KK

- P: preamble, 0xaa (bits 0101 0101 0101 as sent), the 12 bits are 0x555
- H: 0x0a 0x00, constant in all packets seen so far (probably packet type / length)
- I: 16 bit sensor ID, stays the same after a battery change
- T: temperature low byte, F: flags (high nibble), temperature high nibble (low nibble)
  The temperature is a 12 bit signed value in 0.1 C. For negative temperatures the flags nibble is 0xf.
- H: humidity in % (bits 0..6), bit 7 is set for a packet or two after the reset button is pressed
- C: packet counter, +1 for each new measurement, 1 after (re)start
- K: CRC-8, poly 0x59, init 0x00, over bytes 2..8, XOR 0xe4

The long gap of the very last bit is sometimes lost at the end of a transmission.
If the last bit reads 0 (or is missing) and the CRC only matches with a 1, the packet is accepted.

Flags (high nibble of byte 6) as observed:

- 0x4: normal operation
- 0x6: the first packets after power up (battery inserted or restart after under-voltage)
- 0x8: battery low (seen with nearly empty batteries shortly before the sensor stops sending)
- 0x0: seen from time to time on one sensor, meaning unknown
- 0xf: temperature is negative, the flags are not visible then
*/

static int forever_young_rth11_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static uint8_t const preamble[] = {0xa5, 0x29, 0x4a, 0x52}; // 12 x "01" / "001" symbols, 0x555 as sent

    // The sync gap splits the repeats into rows.
    int row = bitbuffer_find_repeated_row(bitbuffer, 2, RTH11_ROW_MIN);
    if (row < 0) {
        return DECODE_ABORT_EARLY;
    }
    unsigned len = bitbuffer->bits_per_row[row];
    if (len > RTH11_ROW_MAX) {
        return DECODE_ABORT_LENGTH;
    }
    unsigned pos = bitbuffer_search(bitbuffer, row, 0, preamble, RTH11_PREAMBLE_BITS);
    if (pos + RTH11_PREAMBLE_BITS + 68 > len) {
        return DECODE_ABORT_LENGTH;
    }

    // Decode the PPM symbols "01" = 0 and "001" = 1, starting with the 12 preamble bits 0x555.
    uint8_t b[RTH11_ROW_MAX / 16 + 1] = {0};
    unsigned n = extract_bits_symbols(bitbuffer->bb[row], pos + 1, len - pos - 1, RTH11_SYMBOL_ZERO, RTH11_SYMBOL_ONE, 0, b);
    // The gap of the very last bit is sometimes not seen at the end of a row,
    // accept a missing last bit here (it stays 0) and let the CRC decide below.
    if (n < RTH11_BITS - 1) {
        return DECODE_ABORT_LENGTH;
    }
    reflect_bytes(b, RTH11_BITS / 8);

    if (b[0] != 0xaa) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t crc = crc8(&b[2], 7, 0x59, 0x00) ^ 0xe4;
    // A long last gap (1 bit) can be lost or read as a short one at the end of the packet:
    // if the last bit (MSB of the CRC byte after reflecting) is 0 and the CRC matches with 1, accept it.
    if (crc != b[9] && !(b[9] & 0x80) && crc == (b[9] | 0x80)) {
        decoder_log(decoder, 2, __func__, "Last bit restored by CRC");
        b[9] |= 0x80;
    }
    if (crc != b[9]) {
        decoder_logf(decoder, 2, __func__, "CRC mismatch, calculated %02x, received %02x", crc, b[9]);
        return DECODE_FAIL_MIC;
    }

    int id       = (b[3] << 8) | b[4];
    int temp_raw = ((b[6] & 0x0f) << 8) | b[5];
    int flags    = b[6] >> 4;
    int humidity = b[7] & 0x7f;
    int button   = b[7] >> 7;
    int counter  = b[8];
    if (temp_raw > 2047) {
        temp_raw -= 4096;
    }
    float temp_c = temp_raw * 0.1f;

    // Sanity: specified -20 to 60 C, 0 to 99 %
    if (temp_c < -40.0f || temp_c > 80.0f || humidity > 100) {
        decoder_logf(decoder, 2, __func__, "Implausible values %.1f C, %d %%", temp_c, humidity);
        return DECODE_FAIL_SANITY;
    }

    // The flags are not visible for negative temperatures.
    int battery_known = temp_raw >= 0;
    int battery_low   = flags & 0x8;

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",            "",                 NULL,         "ForeverYoung-RTH11");
    data_int(data, "id",               "ID",               NULL,         id);
    if (battery_known) {
        data_int(data, "battery_ok",       "Battery",          NULL,         !battery_low);
    }
    data_dbl(data, "temperature_C",    "Temperature",      "%.1f C",     temp_c);
    data_int(data, "humidity",         "Humidity",         "%u %%",      humidity);
    if (button) {
        data_int(data, "button",           "Button",           NULL,         button);
    }
    data_int(data, "counter",          "Counter",          NULL,         counter);
    data_int(data, "flags",            "Flags",            "%x",         flags);
    data_str(data, "mic",              "Integrity",        NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "battery_ok",
        "temperature_C",
        "humidity",
        "button",
        "counter",
        "flags",
        "mic",
        NULL,
};

r_device const forever_young_rth11 = {
        .name        = "Forever Young RTH11 temperature and humidity sensor",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 416,
        .long_width  = 416,
        .gap_limit   = 2000, // the sync gap is 3.2 ms
        .reset_limit = 4000,
        .decode_fn   = &forever_young_rth11_decode,
        .fields      = output_fields,
};
