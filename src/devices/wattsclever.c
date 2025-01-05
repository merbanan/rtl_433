/** @file
    Watts Clever EW4500 (Hideki WAC22) optical energy meter reader decoder.

    Copyright (C) 2026 Shaun Voigt <26222217+smvoigt@users.noreply.github.com>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
 */

#include "decoder.h"

#define WATTSCLEVER_SYNC_BYTE  0xFA
#define WATTSCLEVER_SHORT_BITS 56
#define WATTSCLEVER_LONG_BITS  72

#define WC_MAX_CANDS  64
#define WC_MAX_TRACKS 64

// Universal nibble whitening tables (indices 0..22 and 0..21 cover off=0..15, i=0..6)
static uint8_t const wc_table_a[23] = {
        0x1, 0x8, 0xd, 0x3, 0xb, 0xc, 0x4, 0x9, 0xc, 0x9, 0x5, 0x2,
        0x1, 0x3, 0xd, 0x0, 0x9, 0xc, 0xe, 0xc, 0x7, 0xe, 0x6,
};

static uint8_t const wc_table_y[22] = {
        0x6, 0x4, 0x2, 0x3, 0x9, 0x9, 0x8, 0xd, 0x2, 0xb, 0xb, 0xe,
        0x9, 0x4, 0x5, 0xc, 0x3, 0xd, 0x1, 0x6, 0x7, 0x8,
};

typedef struct {
    uint16_t id_bcd;
    uint8_t channel;
    uint8_t msub;
    uint8_t offc;
    uint8_t p2_lo;
    uint8_t is_long;
    uint8_t low_battery;
    uint32_t gap;
    uint64_t impulses;
} wc_cand_t;

typedef struct {
    uint8_t in_use;
    uint16_t id_bcd;
    uint8_t channel;
    uint8_t msub;
    uint16_t offc_mask;
    uint16_t seen_56;
    uint16_t seen_72;
    uint32_t rk56_bits[8];
    uint32_t rk72_bits[8];
    uint32_t last_seen;
    uint8_t last_was_56_seq1;
    uint32_t last_56_seq1_gap;
} wc_track_t;

typedef struct {
    uint32_t seq;
    wc_track_t tracks[WC_MAX_TRACKS];
    uint8_t pending_valid;
    int pending_ncands;
    wc_cand_t pending_cands[WC_MAX_CANDS];
} wc_state_t;

static int wc_is_bcd16(uint16_t x)
{
    return (x & 0x000F) <= 9 &&
           ((x >> 4) & 0x000F) <= 9 &&
           ((x >> 8) & 0x000F) <= 9 &&
           ((x >> 12) & 0x000F) <= 9;
}

static int wc_bcd16_to_int(uint16_t x)
{
    return (int)(((x >> 12) & 0x000F) * 1000 +
                 ((x >> 8) & 0x000F) * 100 +
                 ((x >> 4) & 0x000F) * 10 +
                 (x & 0x000F));
}

/// Check if all set bits are at most two adjacent values, modulo 16.
static int wc_offc_fits_pair(uint16_t mask16)
{
    for (int c = 0; c < 16; ++c) {
        uint16_t allowed = (uint16_t)((1u << c) | (1u << ((c + 1) & 0x0F)));
        if ((mask16 & ~allowed) == 0) {
            return 1;
        }
    }
    return 0;
}

static int wc_track_score(wc_track_t const *t)
{
    int both = (t->seen_56 > 0 && t->seen_72 > 0) ? 1 : 0;
    return both * 1000 + (int)(t->seen_56 + t->seen_72) * 10;
}

static int wc_same_sender(wc_cand_t const *a, wc_cand_t const *b)
{
    return a->id_bcd == b->id_bcd && a->channel == b->channel && a->msub == b->msub;
}

/// Find all descrambling states that give a valid message.
static int wc_find_candidates(uint8_t const *rv, int plen, wc_cand_t *cands, int max_cands)
{
    int count     = 0;
    uint8_t rk    = rv[plen];
    uint8_t a     = rk >> 4;
    uint8_t b_lo  = rk & 0x0F;
    uint16_t w16  = (uint16_t)(((rv[2] & 0x0F) << 12) | (rv[1] << 4) | (rv[0] >> 4));
    int want_long = (plen == 7) ? 1 : 0;

    for (int off = 0; off < 16; ++off) {
        for (int mprev = 0; mprev < 16; ++mprev) {
            uint8_t s = (uint8_t)((mprev - wc_table_a[off]) & 0x0F);
            uint8_t mask[7];
            uint8_t prev_hi = (uint8_t)mprev;
            for (int i = 0; i < plen; ++i) {
                uint8_t lo = (uint8_t)(prev_hi ^ wc_table_y[off + i]);
                if (i == 0) {
                    lo &= 0x0E; // bit 0 is the unscrambled frame-length bit
                }
                uint8_t hi = (uint8_t)((wc_table_a[off + 1 + i] + s) & 0x0F);
                mask[i]    = (uint8_t)((hi << 4) | lo);
                prev_hi    = hi;
            }

            uint8_t p0_lo = (uint8_t)((rv[0] ^ mask[0]) & 0x0F);
            if ((p0_lo & 0x01) != want_long) {
                continue;
            }
            int channel = ((p0_lo & 0x0E) >> 1) + 1;
            if (channel < 1 || channel > 5) {
                continue;
            }

            uint8_t p2_hi = (uint8_t)((rv[2] ^ mask[2]) >> 4);
            uint8_t p3    = (uint8_t)(rv[3] ^ mask[3]);
            uint8_t p4    = (uint8_t)(rv[4] ^ mask[4]);
            uint8_t p5    = want_long ? (uint8_t)(rv[5] ^ mask[5]) : 0;
            uint8_t p6    = want_long ? (uint8_t)(rv[6] ^ mask[6]) : 0;

            if (!want_long && (p4 >> 4) != 0) {
                continue;
            }
            if (want_long && (p6 & 0x80) != 0) {
                continue;
            }

            int max_seq  = want_long ? 1 : 2;
            uint8_t msub = (uint8_t)((b_lo - mprev) & 0x0F);
            uint8_t offc = (uint8_t)((off - (a - b_lo)) & 0x0F);

            for (int p2_lo = 1; p2_lo <= max_seq; ++p2_lo) {
                uint8_t p1_lo = (uint8_t)((b_lo ^ p0_lo ^ p2_lo ^ (p3 & 0x0F) ^ (p4 & 0x0F) ^ (p5 & 0x0F) ^ (p6 & 0x0F)) & 0x0F);
                if (p1_lo > 9) {
                    continue;
                }
                for (int p1_hi = 0; p1_hi <= 9; ++p1_hi) {
                    uint8_t p1      = (uint8_t)((p1_hi << 4) | p1_lo);
                    uint8_t p0_hi   = (uint8_t)((a ^ p1_hi ^ p2_hi ^ (p3 >> 4) ^ (p4 >> 4) ^ (p5 >> 4) ^ (p6 >> 4)) & 0x0F);
                    uint16_t u16    = (uint16_t)((((p2_lo ^ (mask[2] & 0x0F)) & 0x0F) << 12) |
                                                 (((p1 ^ mask[1]) & 0xFF) << 4) |
                                                 ((p0_hi ^ (mask[0] >> 4)) & 0x0F));
                    uint16_t id_bcd = (uint16_t)(w16 - u16);

                    if (((id_bcd >> 4) & 0xFF) == p1 && wc_is_bcd16(id_bcd)) {
                        if (count < max_cands) {
                            wc_cand_t *c   = &cands[count++];
                            c->id_bcd      = id_bcd;
                            c->channel     = (uint8_t)channel;
                            c->msub        = msub;
                            c->offc        = offc;
                            c->p2_lo       = (uint8_t)p2_lo;
                            c->is_long     = want_long;
                            c->low_battery = want_long ? (uint8_t)((p6 >> 6) & 0x01) : 0;
                            c->gap         = !want_long ? ((uint32_t)p2_hi | ((uint32_t)p3 << 4) | ((uint32_t)(p4 & 0x0F) << 12)) : 0;
                            c->impulses    = want_long ? ((uint64_t)p2_hi |
                                                          ((uint64_t)p3 << 4) |
                                                          ((uint64_t)p4 << 12) |
                                                          ((uint64_t)p5 << 20) |
                                                          (((uint64_t)p6 & 0x3F) << 28))
                                                       : 0;
                        }
                    }
                }
            }
        }
    }

    return count;
}

/// Get the entry of a possible transmitter, or replace the least likely one.
static wc_track_t *wc_find_or_alloc_track(wc_state_t *st, uint16_t id_bcd, uint8_t channel, uint8_t msub)
{
    int free_idx = -1;
    for (int i = 0; i < WC_MAX_TRACKS; ++i) {
        if (st->tracks[i].in_use) {
            if (st->tracks[i].id_bcd == id_bcd &&
                    st->tracks[i].channel == channel &&
                    st->tracks[i].msub == msub) {
                return &st->tracks[i];
            }
        }
        else if (free_idx < 0) {
            free_idx = i;
        }
    }

    if (free_idx < 0) {
        // Evict the lowest-scoring, least-recently-seen track
        int victim       = 0;
        int victim_score = wc_track_score(&st->tracks[0]);
        for (int i = 1; i < WC_MAX_TRACKS; ++i) {
            int sc = wc_track_score(&st->tracks[i]);
            if (sc < victim_score ||
                    (sc == victim_score && st->tracks[i].last_seen < st->tracks[victim].last_seen)) {
                victim       = i;
                victim_score = sc;
            }
        }
        free_idx = victim;
    }

    wc_track_t *t = &st->tracks[free_idx];
    memset(t, 0, sizeof(*t));
    t->in_use  = 1;
    t->id_bcd  = id_bcd;
    t->channel = channel;
    t->msub    = msub;
    return t;
}

/// Check for the second of two equal gap messages in a burst.
static int wc_is_repeat(wc_track_t *track, wc_cand_t const *cand)
{
    int is_seq1   = !cand->is_long && cand->p2_lo == 1;
    int is_repeat = !cand->is_long && cand->p2_lo == 2 && track->last_was_56_seq1 && cand->gap == track->last_56_seq1_gap;

    track->last_was_56_seq1 = is_seq1;
    if (is_seq1) {
        track->last_56_seq1_gap = cand->gap;
    }
    return is_repeat;
}

/**
Watts Clever EW4500 (Hideki WAC22) optical energy meter reader.

The message is like the Norgo NGE101 (norgo.c), with an added transmitter ID
and scrambling. Tested with 21 transmitter IDs, channels 1 to 5, 0 W to 69.55 kW,
and 2.43 V to 3.01 V.

- 433.92 MHz, OOK, inverted differential Manchester, 488 us half bit, 976 us bit
- A burst of two frames, about 90 ms apart, every (31 - 2 * channel) seconds.
  The bursts alternate: a 72-bit and a 56-bit frame, then two 56-bit frames.
- Sync byte 0xfa, then 56 or 72 bits, the last byte is a CRC-8, poly 0x07.
  The end of a last 1 bit has no carrier, the row is then one bit short.

Data layout, after reflecting the bytes and descrambling:

56-bit frame, time between impulses:

    NNNNCCCF DDDDDDDD GGGGSSSS GGGGGGGG 0000GGGG XXXXXXXX CCCCCCCC

72-bit frame, impulse counter and battery:

    NNNNCCCF DDDDDDDD KKKKSSSS KKKKKKKK KKKKKKKK KKKKKKKK 0BKKKKKK XXXXXXXX CCCCCCCC

- N: {4} nonce, copied from the previous frame
- C: {3} channel - 1
- F: {1} frame type, 1 for the 72-bit frame
- D: {8} the middle two digits of the ID
- S: {4} number of the frame in the burst, 1 or 2
- G: {16} gap between two impulses in 1/1024 s, 0 is no load, low nibble first
- K: {34} impulse counter, low nibble first
- B: {1} low battery, set at 2.46 V, not set at 2.48 V
- X: {8} XOR of the bytes before, not scrambled
- C: {8} CRC-8, not scrambled

Power is 3686400 / (impulses per kWh * gap) in kW, energy is impulses / (impulses per kWh) in kWh.

Scrambling:

- A mask is made from two tables with an offset and a start value (off, mprev), 16 * 16 states.
- mprev = X_lo - msub and off = X_hi - X_lo + offc, modulo 16. msub is constant for a
  transmitter, offc has one of two adjacent values.
- The ID, 4 BCD digits, is added to the 16 bits from the high nibble of the first byte on.

It is not known how msub and offc are made. The decoder tries all 256 states and keeps
those with a valid XOR, ID, channel, and frame type. More than one can fit, so it keeps the
possible transmitters and outputs a message once two different frames agree on one of them.
Usually that is the first burst.
*/
static int wattsclever_decode(r_device *decoder, bitbuffer_t *bitbuffer)
{
    wc_state_t *st = decoder_user_data(decoder);

    if (bitbuffer->num_rows != 1) {
        return DECODE_ABORT_EARLY;
    }

    // Allow the missing last bit and up to 2 extra bits
    int bits = bitbuffer->bits_per_row[0];
    int nbytes;
    if (bits >= 8 + WATTSCLEVER_LONG_BITS - 1 && bits <= 8 + WATTSCLEVER_LONG_BITS + 2) {
        nbytes = WATTSCLEVER_LONG_BITS / 8;
    }
    else if (bits >= 8 + WATTSCLEVER_SHORT_BITS - 1 && bits <= 8 + WATTSCLEVER_SHORT_BITS + 2) {
        nbytes = WATTSCLEVER_SHORT_BITS / 8;
    }
    else {
        return DECODE_ABORT_LENGTH;
    }

    bitbuffer_invert(bitbuffer);

    if (bitbuffer->bb[0][0] != WATTSCLEVER_SYNC_BYTE) {
        return DECODE_ABORT_EARLY;
    }

    uint8_t b[9];
    bitbuffer_extract_bytes(bitbuffer, 0, 8, b, nbytes * 8);
    if (bits == 8 + nbytes * 8 - 1) {
        b[nbytes - 1] |= 0x01; // the missing last bit is always a 1
    }

    if (crc8(b, nbytes, 0x07, 0x00) != 0) {
        decoder_log(decoder, 1, __func__, "CRC error");
        return DECODE_FAIL_MIC;
    }
    reflect_bytes(b, nbytes);

    int plen    = nbytes - 2; // without XOR and CRC
    int is_long = plen == 7;
    uint8_t rk  = b[plen];

    wc_cand_t cands[WC_MAX_CANDS];
    int ncands = wc_find_candidates(b, plen, cands, WC_MAX_CANDS);
    if (ncands == 0) {
        // the transmitter also sends other frames after a reset
        decoder_log_bitrow(decoder, 1, __func__, b, nbytes * 8, "No matching descrambling");
        return DECODE_FAIL_SANITY;
    }

    st->seq++;

    // Update tracks for each distinct (id_bcd, channel, msub) in this frame
    for (int i = 0; i < ncands; ++i) {
        int dup = 0;
        for (int j = 0; j < i; ++j) {
            if (wc_same_sender(&cands[j], &cands[i])) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            continue;
        }

        wc_track_t *t = wc_find_or_alloc_track(st, cands[i].id_bcd, cands[i].channel, cands[i].msub);
        t->last_seen  = st->seq;

        // Update offc_mask if any matching candidate keeps offc within a 2-value cyclic pair
        int offc_ok = 0;
        for (int j = i; j < ncands; ++j) {
            if (wc_same_sender(&cands[j], &cands[i])) {
                uint16_t nm = (uint16_t)(t->offc_mask | (1u << cands[j].offc));
                if (wc_offc_fits_pair(nm)) {
                    t->offc_mask = nm;
                    offc_ok      = 1;
                    break;
                }
            }
        }

        if (offc_ok) {
            uint32_t *rk_bits = is_long ? t->rk72_bits : t->rk56_bits;
            uint32_t bitmask  = 1u << (rk & 31);
            if ((rk_bits[rk >> 5] & bitmask) == 0) {
                rk_bits[rk >> 5] |= bitmask;
                if (is_long) {
                    t->seen_72++;
                }
                else {
                    t->seen_56++;
                }
            }
        }
    }

    // Select the highest-scoring consistent candidate(s)
    int best_score       = -1;
    int best_idx         = -1;
    int payload_conflict = 0;
    for (int i = 0; i < ncands; ++i) {
        wc_track_t *t = wc_find_or_alloc_track(st, cands[i].id_bcd, cands[i].channel, cands[i].msub);
        if (!wc_offc_fits_pair((uint16_t)(t->offc_mask | (1u << cands[i].offc)))) {
            continue;
        }
        int sc = wc_track_score(t);
        if (sc > best_score) {
            best_score       = sc;
            best_idx         = i;
            payload_conflict = 0;
        }
        else if (sc == best_score && best_idx >= 0) {
            wc_cand_t const *b0 = &cands[best_idx];
            wc_cand_t const *bi = &cands[i];
            if (b0->id_bcd != bi->id_bcd || b0->channel != bi->channel ||
                    (!is_long && b0->gap != bi->gap) ||
                    (is_long && (b0->impulses != bi->impulses || b0->low_battery != bi->low_battery))) {
                payload_conflict = 1;
            }
        }
    }

    // Two different frames need to agree. Keep the first one until then.
    if (best_idx < 0 || best_score < 20) {
        st->pending_valid  = 1;
        st->pending_ncands = ncands;
        memcpy(st->pending_cands, cands, ncands * sizeof(*cands));
        decoder_log(decoder, 1, __func__, "Need another frame");
        return DECODE_FAIL_SANITY;
    }
    if (payload_conflict) {
        decoder_log(decoder, 1, __func__, "More than one ID is possible");
        return DECODE_FAIL_SANITY;
    }

    wc_cand_t const *sel    = &cands[best_idx];
    wc_track_t *track       = wc_find_or_alloc_track(st, sel->id_bcd, sel->channel, sel->msub);
    wc_cand_t const *out[2] = {NULL, sel}; // the kept first frame and this one
    int events              = 0;

    if (st->pending_valid) {
        for (int i = 0; i < st->pending_ncands && !out[0]; ++i) {
            wc_cand_t const *pc = &st->pending_cands[i];
            if (wc_same_sender(pc, sel) && wc_offc_fits_pair(track->offc_mask | (1u << pc->offc))) {
                out[0] = pc;
            }
        }
        st->pending_valid = 0;
    }

    for (int i = 0; i < 2; ++i) {
        wc_cand_t const *msg = out[i];
        if (!msg || wc_is_repeat(track, msg)) {
            continue;
        }

        /* clang-format off */
        data_t *data = data_new();
        data_str(data, "model",      "",             NULL,         "WattsClever-EW4500");
        data_int(data, "id",         "Device ID",    NULL,         wc_bcd16_to_int(msg->id_bcd));
        data_int(data, "channel",    "Channel",      NULL,         msg->channel);
        if (msg->is_long) {
            data_int(data, "battery_ok", "Battery",      NULL,         !msg->low_battery);
        }
        if (msg->is_long) {
            data_int(data, "impulses",   "Impulses",     NULL,         (uint32_t)msg->impulses); // lower 32 of 34 bits, like norgo.c
        }
        if (!msg->is_long) {
            data_int(data, "gap",        "Impulse gap",  NULL,         msg->gap);
        }
        data_str(data, "mic",        "Integrity",    NULL,         "CRC");
        /* clang-format on */
        decoder_output_data(decoder, data);
        events++;
    }

    return events;
}

static char const *const output_fields[] = {
        "model",
        "id",
        "channel",
        "gap",
        "impulses",
        "battery_ok",
        "mic",
        NULL,
};

r_device const wattsclever;

static r_device *wattsclever_create(char const *arg)
{
    (void)arg;
    return decoder_create(&wattsclever, sizeof(wc_state_t)); // NOTE: returns NULL on alloc failure.
}

r_device const wattsclever = {
        .name        = "Watts Clever EW4500 (Hideki WAC22) optical energy meter",
        .modulation  = OOK_PULSE_DMC,
        .short_width = 488,
        .long_width  = 976,
        .reset_limit = 2500,
        .tolerance   = 200,
        .decode_fn   = &wattsclever_decode,
        .create_fn   = &wattsclever_create,
        .fields      = output_fields,
};
