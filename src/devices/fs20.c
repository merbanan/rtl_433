/** @file
    Simple FS20 remote decoder.

    Copyright (C) 2019 Christian W. Zuckschwerdt <zany@triq.net>
    original implementation 2019 Dominik Pusch <dominik.pusch@koeln.de>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

enum {
    FS20_PREAMBLE_BITS    = 12, // The searched tail of the 13-bit preamble.
    FS20_PARITY_BYTE_BITS = 9,
    FS20_BASE_BYTES       = 5,
    FS20_EXT_BYTES        = 6,
    FS20_BASE_FRAME_BITS  = FS20_BASE_BYTES * FS20_PARITY_BYTE_BITS,
    FS20_EXT_FRAME_BITS   = FS20_EXT_BYTES * FS20_PARITY_BYTE_BITS,
    FS20_EXT_FLAG         = 0x20,
    FS20_CMD_MASK         = 0x1f,
    FS20_CMD_RESERVED_MIN = 0x1c, // 0x1c-0x1f ("frei"/unused) never sent by real devices
    FHT_CMD_MASK          = 0x0f,
    FHT_CMD_END_OF_SYNC   = 0x00,
};

/** @fn int fs20_decode(r_device *decoder, bitbuffer_t *bitbuffer)
Simple FS20 remote decoder.

Frequency: use rtl_433 -f 868.35M

fs20 protocol frame info from http://www.fhz4linux.info/tiki-index.php?page=FS20+Protocol

    preamble  hc1    parity  hc2    parity  address  parity  cmd    parity  chksum  parity  eot
    13 bit    8 bit  1 bit   8 bit  1 bit   8 bit    1 bit   8 bit  1 bit   8 bit   1 bit   1 bit

with extended commands

    preamble  hc1    parity  hc2    parity  address  parity  cmd    parity  ext    parity  chksum  parity  eot
    13 bit    8 bit  1 bit   8 bit  1 bit   8 bit    1 bit   8 bit  1 bit   8 bit  1 bit   8 bit   1 bit   1 bit

Per-byte parity and the trailing checksum byte (a Type+Hopcount residual,
restricted to the two documented Type values 6/FS20 and 0xC/FHT with a
small hopcount margin) are both checked, and command extensions are
decoded into the `ext` field.
*/

static int fs20_find_preamble(bitbuffer_t *bitbuffer, int bitpos)
{
    // Preamble is 12 x '0' | '1', but we ignore the first preamble bit
    // Last bit ('1') is at position (pattern[1] >> 4 & 1)
    uint8_t const preamble_pattern[2] = {0x00, 0x10};
    int const row_bits = bitbuffer->bits_per_row[0];

    // fast scan for 8 consecutive '0' bits
    uint8_t *bits = bitbuffer->bb[0];
    while ((bitpos + FS20_PREAMBLE_BITS + FS20_BASE_FRAME_BITS <= row_bits)
        && ((bits[(bitpos / 8) + 1] == 0) || (bits[(bitpos / 8)] != 0))) {
        bitpos += 8;
    }
    if (bitpos) {
        bitpos--;
        bitpos &= ~0x3;
    }

    while ((bitpos = bitbuffer_search(bitbuffer, 0, bitpos, preamble_pattern, FS20_PREAMBLE_BITS)) < row_bits) {
        int data_pos = bitpos + FS20_PREAMBLE_BITS;
        if (data_pos + FS20_BASE_FRAME_BITS > row_bits) {
            return DECODE_ABORT_LENGTH;
        }

        return data_pos;
    }

    // preamble not found
    return DECODE_FAIL_SANITY;
}

static int fs20_frame_fits(bitbuffer_t *bitbuffer, int bitpos, int frame_bits)
{
    return bitpos + frame_bits <= bitbuffer->bits_per_row[0];
}

struct parity_byte {
    uint8_t data;
    uint8_t err;
};

static struct parity_byte get_byte(uint8_t *bits, unsigned pos)
{
    uint16_t word = (bits[pos / 8] << 8) | bits[(pos / 8) + 1];
    struct parity_byte res;

    word <<= pos & 7;
    res.data = word >> 8;
    // parity8 returns odd parity, bit 9 is even parity
    res.err = parity8(res.data) != (word >> 7 & 1);

    return res;
}

static int fs20_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    static char const *const cmd_tab[] = {
            "off",
            "on, 6.25%",
            "on, 12.5%",
            "on, 18.75%",
            "on, 25%",
            "on, 31.25%",
            "on, 37.5%",
            "on, 43.75%",
            "on, 50%",
            "on, 56.25%",
            "on, 62.5%",
            "on, 68.75%",
            "on, 75%",
            "on, 81.25%",
            "on, 87.5%",
            "on, 93.75%",
            "on, 100%",
            "on, last value",
            "toggle on/off",
            "dim up",
            "dim down",
            "dim up/down",
            "set timer",
            "status request",
            "off, timer",
            "on, timer",
            "last value, timer",
            "reset to default",
            "unused",
            "unused",
            "unused",
            "unused",
    };
    static char const *const flags_tab[8] = {
            "(none)",
            "Extended",
            "BiDir",
            "Extended | BiDir",
            "Response",
            "Response | Extended",
            "Response | BiDir",
            "Response | Extended | BiDir",
    };
    static char const *const fht_cmd_tab[16] = {
            "end-of-sync",
            "valve open",
            "valve close",
            "? (0x3)",
            "? (0x4)",
            "? (0x5)",
            "valve open <ext>%",
            "? (0x7)",
            "offset adjust",
            "? (0x9)",
            "valve de-scale",
            "? (0x11)",
            "sync countdown",
            "? (0x13)",
            "beep",
            "pairing?",
    };
    static char const *const fht_flags_tab[8] = {
            "(none)",
            "Extended",
            "BS?",
            "Extended | BS?",
            "Repeat",
            "Repeat | Extended",
            "Repeat | BS?",
            "Repeat | Extended | BS?",
    };

    bitbuffer_invert(bitbuffer);

    uint8_t *bits = bitbuffer->bb[0];
    uint8_t cmd;
    uint16_t hc;
    uint8_t address;
    uint8_t ext = 0;
    uint8_t sum;

    data_t *data;
    uint16_t ad_b4 = 0;
    uint32_t hc_b4 = 0;

    int rc     = DECODE_FAIL_MIC;
    int bitpos = 0;

    while ((bitpos = fs20_find_preamble(bitbuffer, bitpos)) >= 0) {
        decoder_logf(decoder, 2, __func__, "Found preamble at %d", bitpos);

        struct parity_byte res;
        ext = 0;

        if (!fs20_frame_fits(bitbuffer, bitpos, FS20_BASE_FRAME_BITS)) {
            rc = DECODE_ABORT_LENGTH;
            break;
        }

        res = get_byte(bits, bitpos);
        if (res.err)
            continue;
        hc = res.data << 8;

        res = get_byte(bits, bitpos + 9);
        if (res.err)
            continue;
        hc |= res.data;

        res = get_byte(bits, bitpos + 18);
        if (res.err)
            continue;
        address = res.data;

        res = get_byte(bits, bitpos + 27);
        if (res.err)
            continue;
        cmd = res.data;

        res = get_byte(bits, bitpos + 36);
        if (res.err)
            continue;

        if (cmd & FS20_EXT_FLAG) {
            ext = res.data;
            if (!fs20_frame_fits(bitbuffer, bitpos, FS20_EXT_FRAME_BITS)) {
                rc = DECODE_ABORT_LENGTH;
                break;
            }

            res = get_byte(bits, bitpos + 45);
            if (res.err)
                continue;
        }
        sum = res.data;

        rc = 1;
        break;
    }

    // propagate MIC
    if (rc <= 0) {
        return rc;
    }

    if (bitpos < 0) {
        return bitpos;
    }

    // Sum is (HC1 + HC2 + Addr + Cmd [+ Ext] + Type + Repeater-Hopcount
    // Type is either 6 for regular FS20 devices (switches, dimmers, ...)
    // or 0xC for FHT (radiator valves)
    sum -= hc >> 8;
    sum -= hc & 0xff;
    sum -= address;
    sum -= cmd;
    sum -= ext;

    // Accept only the two documented Type+Hopcount bands (a small hopcount
    // margin around each fixed Type value); the gap between them (9-11)
    // matches neither protocol and was previously accepted as one
    // contiguous [6,14] range, weakening this check.
    int is_fs20 = sum >= 6 && sum <= 6 + 2;
    int is_fht  = sum >= 0xC && sum <= 0xC + 2;
    if (!is_fs20 && !is_fht) {
        return DECODE_FAIL_SANITY;
    }

    // FHT command 0 ends the sync sequence by sending the final valve value in
    // the extension byte. A no-extension command 0 is therefore malformed but
    // otherwise easy for foreign bitstreams to satisfy with parity alone.
    if (is_fht && (cmd & FHT_CMD_MASK) == FHT_CMD_END_OF_SYNC && !(cmd & FS20_EXT_FLAG)) {
        return DECODE_FAIL_SANITY;
    }

    // FS20 command codes 0x1c-0x1f are documented as unused/reserved and
    // never sent by real devices; a foreign bitstream is the likelier source.
    if (is_fs20 && (cmd & FS20_CMD_MASK) >= FS20_CMD_RESERVED_MIN) {
        return DECODE_FAIL_SANITY;
    }

    // A real FS20 housecode is a user-set DIP-switch code, effectively
    // uniform over the whole address space; an all-zero housecode and
    // address is a degenerate pattern that mainly shows up when foreign
    // data (that happens to satisfy the parity and checksum-band checks
    // above) gets misinterpreted as FS20 - reject it as implausible.
    if (hc == 0 && address == 0) {
        return DECODE_FAIL_SANITY;
    }

    // convert address to fs20 format (base4+1)
    for (uint8_t i = 0; i < 4; i++) {
        ad_b4 += (address % 4 + 1) << i * 4;
        address /= 4;
    }

    // convert housecode to fs20 format (base4+1)
    for (uint8_t i = 0; i < 8; i++) {
        hc_b4 += ((hc % 4) + 1) << i * 4;
        hc /= 4;
    }

    /* clang-format off */
    data = data_new();
    if (is_fs20) {
        data_str(data, "model",        "", NULL,         "FS20");
    }
    if (is_fht) {
        data_str(data, "model",        "", NULL,         "FHT");
    }
    data_int(data, "id",           "", "%x",         hc_b4);
    data_int(data, "channel",      "", "%x",         ad_b4);
    data_int(data, "housecode",    "", "%x",         hc_b4); // deprecated, use "id"
    data_int(data, "address",      "", "%x",         ad_b4); // deprecated, use "channel"
    data_str(data, "command",      "", NULL,         is_fs20 ? cmd_tab[cmd & 0x1f] : fht_cmd_tab[cmd & 0xf]);
    data_str(data, "flags",        "", NULL,         is_fs20 ? flags_tab[cmd >> 5] : fht_flags_tab[cmd >> 5]);
    data_int(data, "ext",          "", "%x",         ext);
    data_str(data, "mic",          "Integrity",    NULL,         "PARITY");
    /* clang-format on */
    decoder_output_data(decoder, data);

    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "channel",
        "housecode",
        "address",
        "command",
        "flags",
        "ext",
        "mic",
        NULL,
};

r_device const fs20 = {
        .name        = "FS20 / FHT",
        .modulation  = OOK_PULSE_PWM,
        .short_width = 400,
        .long_width  = 600,
        .reset_limit = 9000,
        .decode_fn   = &fs20_decode,
        .fields      = output_fields,
        .disabled    = 1, // false decodes from foreign bitstreams, see issue #3611
};
