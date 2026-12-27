/** @file
    Elster/Honeywell R2S/REXU family power meters.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "decoder.h"

/**
Elster/Honeywell R2S/REXU family power meters.

These are frequency-hopping spread-spectrum (FHSS) meters, hopping across
25 channels 902.4-927.6 MHz, 400 kHz apart, FSK modulated with Manchester
coding. Since rtl_433 tunes a single frequency it will only ever catch a
fraction of the transmitted hops, but individual packets can still be
decoded when caught.

After the preamble and sync a Manchester-encoded frame follows, whitened
with a repeating 0x55 (i.e. every decoded byte is XORed with 0x55):

    LEN:8h FLAG:8h SRC:32h DST:32h ?:8h?:8h?:8h DATA:8h* CHK:16h

- LEN: number of bytes covered by the CRC, including this length byte
  itself but excluding the trailing CRC16
- FLAG: flags byte
- SRC: sending device address; top bit set marks a mesh-routing packet
  between meters/collectors rather than a plain meter->collector report
  (that whole sub-protocol, and the separate dst==0 flood-broadcast
  format, are not decoded here, only the common meter-report case)
- DST: destination (collector) address, may be 0. Matches the meter's
  printed "LAN ID", decimal (issue #1196, \@greyltc) -- id/dst are
  reported as decimal strings for this reason and to avoid a negative
  JSON int for addresses with the high bit set
- DATA: mostly unknown; a sub-command (length byte 0x33) at a fixed
  offset carries hourly usage data (command id 0xce), see below. Also
  reported in full as data_raw
- CHK: CRC-16/X-25 (poly 0x8408, init 0xffff, byte-reflected, complemented),
  transmitted low byte first, covering LEN through the last DATA byte

The hourly-usage (cmd 0xce) sub-payload layout, per decode_pcap.py:

    ?:8h CMD:8h CTR:8h ?:8h FLAG2:8h CUR_HOUR:16h LAST_HOUR:16h N:8h READING:16h*N

- CTR: a per-message counter/sequence number
- CUR_HOUR, LAST_HOUR: rolling hour counters bounding the readings below
- N: number of 16-bit hourly readings that follow (capped at 17)
- READING: hourly usage, scaled by 0.01

Since real captures show the preamble/sync region collapsing to a variable
number of bits depending on signal quality, this decoder does not rely on
a fixed sync offset: it Manchester-decodes the whole row (already done by
rtl_433's demod) and then brute-force searches every bit position for one
where the (whitened) first byte, taken as LEN, yields a valid CRC-16/X-25 --
false positive risk is negligible given the 16-bit check.

Findings from issue #1196 (\@ther3zz), live across ~15 meters:

- Type-1 splits into "beacon" (LEN=40, FLAG=0x08, DST=0, detected below
  as frame_type) and "unicast" (LEN=28, FLAG=0x00, nonzero DST, not
  distinguished here).
- A second message type ("type-2") exists, see elster_power_meter2 below.
  LEN=189/171 frames were being silently rejected by the old
  ELSTER_MAX_LEN=64 bound; raised to 200.
- Preamble measured at ~67 ms (~2400 chips), not ~21.8 ms as assumed;
  not applied to short_width/long_width, which already produce confirmed
  real decodes and may be for a different meter variant.

## Type-2 frames (elster_power_meter2, issue #3618, \@ther3zz)

Type-2 is a completely different physical framing from type-1 above: not
Manchester coded, whitened with a repeating 0xaa (not 0x55), a 16 bit
length field (not 8 bit), and a data rate 4x faster than type-1's ~28us
chips -- confirmed against real captures at 7 us/bit. Both types otherwise
share the same CRC-16/X-25 algorithm and a similar address layout. The sync
word is f00ff0f0 f00ff00f f0f00ff0 0f0f0ff0, followed by:

    LEN:16h ?:8h SRC:32h DST:32h NET:8h DATA:8h* CHK:16h

- LEN: number of bytes from this field's own first byte through the last
  DATA byte, i.e. total on-wire bytes = LEN + 2 (the trailing CHK is not
  counted, unlike type-1's self-inclusive LEN)
- SRC, DST: same meaning as type-1, top bit set marks a collector
- NET: network prefix. id and dst are reported as NET-ADDRESS, the "LAN ID"
  format printed on the meter (issue #3650, \@greyltc, \@rpwjanzen)
- DATA byte 4 (i.e. absolute offset 16) selects a message class in plain
  meter reports (SRC top bit clear): 0x56 = AES-ECB encrypted body (a
  per-meter key, not recoverable here -- reported as data_raw) or, on
  networks without encryption, cleartext like the meter reading, 0x57 and
  0x7f = cleartext neighbour tables (issue #3618). Mesh/collector frames
  (SRC top bit set) don't use this byte the same way and are not further
  decoded, same as type-1
- Cleartext neighbour-table frames carry a record count N at a fixed
  offset followed by N 20-byte neighbour records; only the first 4 bytes
  of each record (the neighbour's own address) are confidently decoded
  here as nbr_ids, the remaining 16 bytes per record are of unconfirmed
  meaning and folded into data_raw instead of guessed at. 0x57 (seen at
  LEN=189) and 0x7f differ by one byte in where the records start
  relative to the count -- confirmed against real captures of both, not
  yet explained. A few other header bytes also differ between the two
  and are of unconfirmed meaning; treat 0x57 vs 0x7f as two distinct,
  independently-verified layouts rather than one
- Other cleartext frames (e.g. a LEN=38 status/heartbeat report) are
  reported via data_raw only -- little of their content varies between
  real captures beyond the sending meter's own address, and what does vary
  isn't confidently attributable
- CHK: same CRC-16/X-25 as type-1, but covering LEN through the last DATA
  byte using the *16 bit* LEN value (i.e. bytes[0:LEN], not LEN+2)

Cleartext meter reading (command 0x23), starting at offset 22:

    LEN:8h ?:8h CMD:8h CTR:8h ?:24h TLEN:8h TYPE:8h YMDHMS:48h ?:8h IMPORT:32h EXPORT:32h IMPORT:32h EXPORT:32h ...

- LEN, TLEN: number of bytes that follow, both run to the end of the frame
- TYPE: 0x12 for meter readings, 0xff if empty
- YMDHMS: meter clock, one byte each, seems to ignore daylight saving time
- IMPORT, EXPORT: energy in Wh, little-endian. Both are sent twice, the
  copies were equal in all of ~1000 messages

LEN=187 frames have the same block without the command in front (TLEN is at
offset 22). These are stored readings, some of them years old, and are only
reported as data_raw.

Some networks encrypt all usage data, no reading was seen in ~900 captures
from ~30 meters in issue #3618.
*/

#define ELSTER_MIN_LEN 9   // at least LEN FLAG SRC(4) DST(4)
#define ELSTER_MAX_LEN 200 // sanity bound; longest confirmed real frame is a
                           // 189-byte mesh neighbour table (issue #1196)

static int elster_power_meter_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    int row_bits = bitbuffer->bits_per_row[0];
    if (row_bits < (ELSTER_MIN_LEN + 2) * 8) {
        return DECODE_ABORT_LENGTH;
    }

    uint8_t const *row = bitbuffer->bb[0];
    uint8_t buf[ELSTER_MAX_LEN + 2];
    int found_pos = -1;
    int len       = 0;

    for (int pos = 0; pos + (ELSTER_MIN_LEN + 2) * 8 <= row_bits; ++pos) {
        int cand_len = bitrow_get_byte(row, pos) ^ 0x55;
        if (cand_len < ELSTER_MIN_LEN || cand_len > ELSTER_MAX_LEN) {
            continue;
        }
        if (pos + (cand_len + 2) * 8 > row_bits) {
            continue;
        }

        for (int i = 0; i < cand_len + 2; ++i) {
            buf[i] = bitrow_get_byte(row, pos + i * 8) ^ 0x55;
        }

        uint16_t chk      = crc16lsb(buf, cand_len, 0x8408, 0xffff) ^ 0xffff;
        uint16_t chk_recv = buf[cand_len] | (buf[cand_len + 1] << 8);
        if (chk == chk_recv) {
            found_pos = pos;
            len       = cand_len;
            break;
        }
    }

    if (found_pos < 0) {
        decoder_log(decoder, 2, __func__, "CRC fail");
        return DECODE_FAIL_MIC;
    }

    int flags   = buf[1];
    uint32_t src = ((uint32_t)buf[2] << 24) | (buf[3] << 16) | (buf[4] << 8) | buf[5];
    uint32_t dst = ((uint32_t)buf[6] << 24) | (buf[7] << 16) | (buf[8] << 8) | buf[9];

    // Decimal strings: matches the meter's printed LAN ID and avoids a
    // negative JSON int for addresses with the high bit set.
    char src_str[11];
    char dst_str[11];
    snprintf(src_str, sizeof(src_str), "%u", src);
    snprintf(dst_str, sizeof(dst_str), "%u", dst);

    // "Beacon" template, see file doc comment.
    int is_beacon = (len == 40 && flags == 0x08 && dst == 0);

    // Raw DATA region (after LEN/FLAG/SRC/DST, before the CRC).
    char data_raw[2 * (ELSTER_MAX_LEN - 10) + 1];
    data_raw[0]  = '\0';
    int data_len = len - 10;
    for (int i = 0; i < data_len; ++i) {
        snprintf(&data_raw[i * 2], 3, "%02x", buf[10 + i]);
    }

    int has_reading = 0;
    float meter_kwh = 0.0f;
    int has_hourly  = 0;
    int ctr         = 0;
    int cur_hour    = 0;
    int last_hour   = 0;
    char hourly_str[160];
    hourly_str[0] = '\0';

    // optional hourly-usage sub-command, s.a. reference decode_pcap.py;
    // only sent by plain meter reports, not mesh-routing packets
    if (!(src & 0x80000000) && len - 1 > 15) {
        int cmd_start = 15;
        int cmd_len   = buf[1 + cmd_start];
        if (cmd_len == 0x33 && len - 1 >= cmd_start + 1 + cmd_len) {
            uint8_t const *cmd = &buf[1 + cmd_start + 1];
            int cmd_id         = cmd[1];
            if (cmd_id == 0xce && cmd_len >= 10) {
                ctr         = cmd[2];
                cur_hour    = (cmd[5] << 8) | cmd[6];
                last_hour   = (cmd[7] << 8) | cmd[8];
                int n_hours = cmd[9];
                if (n_hours > 17) {
                    n_hours = 17;
                }
                has_hourly = 1;

                char *p = hourly_str;
                for (int h = 0; h < n_hours && cmd_len >= 10 + 2 * (h + 1); ++h) {
                    int raw = (cmd[10 + 2 * h] << 8) | cmd[10 + 2 * h + 1];
                    p += sprintf(p, "%s%.2f", h ? "," : "", raw * 0.01f);
                }
            }
            // unconfirmed even by decode_pcap.py, the more careful reference dissector
            if (cmd_id == 0xce && cmd_len >= 47) {
                uint32_t reading_raw = ((uint32_t)cmd[44] << 16) | (cmd[45] << 8) | cmd[46];
                meter_kwh            = (float)reading_raw;
                has_reading          = 1;
            }
        }
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",        "",             NULL,         "Elster-PowerMeter");
    data_str(data, "id",           "Meter ID",     NULL,         src_str);
    data_str(data, "dst",          "Collector ID (LAN ID)", NULL,         dst_str);
    data_int(data, "flags",        "Flags",        "%02x",       flags);
    if (is_beacon) {
        data_str(data, "frame_type",   "Frame Type",   NULL,         "beacon");
    }
    if (has_hourly) {
        data_int(data, "ctr",          "Counter",      NULL,         ctr);
    }
    if (has_hourly) {
        data_int(data, "cur_hour",     "Current Hour", NULL,         cur_hour);
    }
    if (has_hourly) {
        data_int(data, "last_hour",    "Last Hour",    NULL,         last_hour);
    }
    if (has_hourly) {
        data_str(data, "hourly_kWh",   "Hourly",       NULL,         hourly_str);
    }
    if (has_reading) {
        data_dbl(data, "reading_kWh",  "Reading",      "%.0f kWh",   (double)meter_kwh);
    }
    data_str(data, "data_raw",     "Undecoded data", NULL,         data_raw);
    data_str(data, "mic",          "Integrity",    NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "dst",
        "flags",
        "frame_type",
        "ctr",
        "cur_hour",
        "last_hour",
        "hourly_kWh",
        "reading_kWh",
        "data_raw",
        "mic",
        NULL,
};

r_device const elster_power_meter = {
        .name        = "Elster/Honeywell R2S/REXU power meter",
        .modulation  = FSK_PULSE_MANCHESTER_ZEROBIT,
        .short_width = 28,
        .long_width  = 28,
        .reset_limit = 3000,
        .decode_fn   = &elster_power_meter_decode,
        .fields      = output_fields,
};

#define ELSTER2_MIN_LEN 12  // at least LEN(2) ?(1) SRC(4) DST(4) NET(1)
#define ELSTER2_MAX_LEN 200 // sanity bound; longest confirmed real frame is a
                            // 189-byte neighbour table (issue #3618)
#define ELSTER2_NBR_MAX 8   // sanity bound on the neighbour-table record count

/** @fn static int elster_power_meter2_decode(r_device *decoder, bitbuffer_t *bitbuffer)
Elster/Honeywell R2S/REXU power meter, type-2 frames, see issue #3618.
*/
static int elster_power_meter2_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    int row_bits = bitbuffer->bits_per_row[0];
    if (row_bits < (ELSTER2_MIN_LEN + 2) * 8) {
        return DECODE_ABORT_LENGTH;
    }

    // Second half of the sync word, the last 32 bits also occur in the preamble
    uint8_t const sync[] = {0xf0, 0xf0, 0x0f, 0xf0, 0x0f, 0x0f, 0x0f, 0xf0};

    unsigned pos = bitbuffer_search(bitbuffer, 0, 0, sync, sizeof(sync) * 8) + sizeof(sync) * 8;
    if (pos + (ELSTER2_MIN_LEN + 2) * 8 > (unsigned)row_bits) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t buf[ELSTER2_MAX_LEN + 2] = {0};
    bitbuffer_extract_bytes(bitbuffer, 0, pos, buf, 16);

    int len = ((buf[0] << 8) | buf[1]) ^ 0xaaaa;
    if (len < ELSTER2_MIN_LEN || len > ELSTER2_MAX_LEN || pos + (len + 2) * 8 > (unsigned)row_bits) {
        return DECODE_ABORT_LENGTH;
    }

    bitbuffer_extract_bytes(bitbuffer, 0, pos, buf, (len + 2) * 8);
    for (int i = 0; i < len + 2; ++i) {
        buf[i] ^= 0xaa;
    }

    // CRC covers the 16 bit LEN value itself (bytes[0:len]), not len+2
    uint16_t chk      = crc16lsb(buf, len, 0x8408, 0xffff) ^ 0xffff;
    uint16_t chk_recv = buf[len] | (buf[len + 1] << 8);
    if (chk != chk_recv) {
        decoder_log(decoder, 2, __func__, "CRC fail");
        return DECODE_FAIL_MIC;
    }

    // buf[0:2]=LEN, buf[2]=const, buf[3:7]=SRC, buf[7:11]=DST, buf[11]=NET
    uint32_t src = ((uint32_t)buf[3] << 24) | (buf[4] << 16) | (buf[5] << 8) | buf[6];
    uint32_t dst = ((uint32_t)buf[7] << 24) | (buf[8] << 16) | (buf[9] << 8) | buf[10];

    // Same format as the LAN ID printed on the meter, without the collector bit
    char src_str[15];
    char dst_str[15];
    snprintf(src_str, sizeof(src_str), "%u-%010u", buf[11], src & 0x7fffffff);
    snprintf(dst_str, sizeof(dst_str), "%u-%010u", buf[11], dst & 0x7fffffff);

    int is_mesh = (src & 0x80000000) != 0;
    int msg     = -1;
    if (!is_mesh && len > 16) {
        msg = buf[16];
    }

    // Neighbour table: msg 0x57 or 0x7f, a record count at a fixed offset
    // followed by that many 20 byte records (only the leading 4-byte
    // neighbour address of each is confidently decoded, see file doc
    // comment). The two message classes start their records one byte
    // apart, confirmed against real captures of both.
    char nbr_ids[ELSTER2_NBR_MAX * 9] = "";
    if ((msg == 0x57 || msg == 0x7f) && len > 30) {
        int n         = buf[28];
        int rec_start = (msg == 0x57) ? 30 : 29;
        if (n > 0 && n <= ELSTER2_NBR_MAX && rec_start + n * 20 <= len) {
            char *p = nbr_ids;
            for (int i = 0; i < n; ++i) {
                uint8_t const *nbr = &buf[rec_start + i * 20];
                p += sprintf(p, "%s%02x%02x%02x%02x", i ? "," : "",
                        nbr[0], nbr[1], nbr[2], nbr[3]);
            }
        }
    }

    // Meter reading, both lengths have to match the frame length
    int has_reading  = 0;
    float import_kwh = 0.0f;
    float export_kwh = 0.0f;
    char timestamp[25] = "";
    if (!is_mesh && len >= 54 && buf[22] + 23 == len && buf[24] == 0x23
            && buf[29] + 30 == len && buf[30] == 0x12) {
        has_reading = 1;
        snprintf(timestamp, sizeof(timestamp), "%04d-%02d-%02dT%02d:%02d:%02d",
                2000 + buf[31], buf[32], buf[33], buf[34], buf[35], buf[36]);
        import_kwh = (((uint32_t)buf[41] << 24) | (buf[40] << 16) | (buf[39] << 8) | buf[38]) * 0.001;
        export_kwh = (((uint32_t)buf[45] << 24) | (buf[44] << 16) | (buf[43] << 8) | buf[42]) * 0.001;
    }

    // The whole message without the CRC
    char data_raw[2 * ELSTER2_MAX_LEN + 1];
    bitrow_snprint(buf, len * 8, data_raw, sizeof(data_raw));

    char msg_str[3] = "";
    if (msg >= 0) {
        snprintf(msg_str, sizeof(msg_str), "%02x", msg);
    }

    /* clang-format off */
    data_t *data = data_new();
    data_str(data, "model",    "",                      NULL,         "Elster-PowerMeter2");
    data_str(data, "id",       "Meter ID",              NULL,         src_str);
    data_str(data, "dst",      "Destination ID",        NULL,         dst_str);
    data_int(data, "mesh",     "Mesh Frame",            NULL,         is_mesh);
    if (msg >= 0) {
        data_str(data, "msg",      "Message Class",         NULL,         msg_str);
    }
    if (nbr_ids[0] != '\0') {
        data_str(data, "nbr_ids",  "Neighbour IDs",         NULL,         nbr_ids);
    }
    if (has_reading) {
        data_str(data, "timestamp", "Timestamp",            NULL,         timestamp);
    }
    if (has_reading) {
        data_dbl(data, "energy_import_kWh", "Import Energy", "%.3f kWh",   (double)import_kwh);
    }
    if (has_reading) {
        data_dbl(data, "energy_export_kWh", "Export Energy", "%.3f kWh",   (double)export_kwh);
    }
    data_str(data, "data_raw", "Raw data",              NULL,         data_raw);
    data_str(data, "mic",      "Integrity",             NULL,         "CRC");
    /* clang-format on */

    decoder_output_data(decoder, data);
    return 1;
}

static char const *const output_fields2[] = {
        "model",
        "id",
        "dst",
        "mesh",
        "msg",
        "nbr_ids",
        "timestamp",
        "energy_import_kWh",
        "energy_export_kWh",
        "data_raw",
        "mic",
        NULL,
};

r_device const elster_power_meter2 = {
        .name        = "Elster/Honeywell R2S/REXU power meter, type-2 frames",
        .modulation  = FSK_PULSE_PCM,
        .short_width = 7,
        .long_width  = 7,
        .reset_limit = 4000,
        .decode_fn   = &elster_power_meter2_decode,
        .fields      = output_fields2,
};
