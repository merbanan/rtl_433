/** @file
    Run all decoders with valid, changed, and random messages.

    Finds crashes, and with a Debug build also memory errors and undefined behavior.

    Copyright (C) 2026 Benjamin Larsson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "bitbuffer.h"
#include "data.h"
#include "list.h"
#include "r_api.h"
#include "r_device.h"
#include "r_private.h"
#include "rtl_433.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rng_state;
static unsigned messages;

static uint32_t rnd(uint32_t limit)
{
    // xorshift32, the same numbers on all platforms
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return (rng_state >> 4) % limit;
}

static void output_handler(r_device *decoder, data_t *data)
{
    (void)decoder;
    static char json[65536];
    data_print_jsons(data, json, sizeof(json));
    data_free(data);
    messages += 1;
}

static void log_handler(r_device *decoder, int level, data_t *data)
{
    (void)decoder;
    (void)level;
    data_free(data);
}

/// Copy a message with random changes.
static void mutate(bitbuffer_t *out, bitbuffer_t const *in)
{
    unsigned const mode   = rnd(8);
    unsigned const repeat = rnd(4) ? 1 : 1 + rnd(12);
    unsigned const flips  = rnd(4) ? rnd(4) : rnd(40);
    unsigned const start  = mode == 1 ? rnd(24) : 0;
    unsigned const extra  = mode == 2 ? rnd(300) : 0;
    unsigned const fill   = rnd(3);

    bitbuffer_clear(out);
    for (unsigned n = 0; n < repeat; ++n) {
        for (unsigned row = 0; row < in->num_rows && out->num_rows < BITBUF_ROWS; ++row) {
            if (out->num_rows && (n || row)) {
                bitbuffer_add_row(out);
            }
            unsigned const len = in->bits_per_row[row];
            unsigned const end = mode == 3 && len ? rnd(len) : len;
            for (unsigned i = start; i < end; ++i) {
                bitbuffer_add_bit(out, bitrow_get_bit(in->bb[row], i));
            }
            for (unsigned i = 0; i < extra; ++i) {
                bitbuffer_add_bit(out, fill == 2 ? rnd(2) : fill);
            }
        }
    }
    for (unsigned n = 0; n < flips && out->num_rows; ++n) {
        unsigned const row = rnd(out->num_rows);
        if (out->bits_per_row[row]) {
            unsigned const bit = rnd(out->bits_per_row[row]);
            uint8_t *b         = out->bb[row]; // long rows continue in the next one
            b[bit / 8] ^= 0x80 >> (bit % 8);
        }
    }
    if (mode == 4) {
        // random data after a valid start
        unsigned const row = rnd(out->num_rows ? out->num_rows : 1);
        uint8_t *b         = out->bb[row];
        for (unsigned i = rnd(100); i < out->bits_per_row[row]; ++i) {
            b[i / 8] ^= rnd(2) << (7 - i % 8);
        }
    }
}

/// Create rows with random bits, all 0, or all 1.
static void randomize(bitbuffer_t *out)
{
    unsigned const rows = 1 + rnd(rnd(2) ? 3 : BITBUF_ROWS);
    unsigned const len  = rnd(rnd(4) ? 300 : 1500);
    unsigned const fill = rnd(4);

    bitbuffer_clear(out);
    for (unsigned row = 0; row < rows; ++row) {
        if (row) {
            bitbuffer_add_row(out);
        }
        for (unsigned i = 0; i < len; ++i) {
            bitbuffer_add_bit(out, fill > 1 ? rnd(2) : fill);
        }
    }
}

static void run_decoders(list_t *r_devs, bitbuffer_t const *bits, int verbose)
{
    static bitbuffer_t work;

    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev = *iter;
        r_dev->verbose  = verbose;
        memcpy(&work, bits, sizeof(work));
        int const ret = r_dev->decode_fn(r_dev, &work);
        if (ret < DECODE_FAIL_SANITY) {
            fprintf(stderr, "Decoder \"%s\" gave invalid return value %d\n", r_dev->name, ret);
            exit(1);
        }
    }
}

int main(int argc, char *argv[])
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <file with codes> <changed messages for each code> [<seed>]\n", argv[0]);
        return 1;
    }
    unsigned const count = atoi(argv[2]);
    rng_state            = argc > 3 ? strtoul(argv[3], NULL, 10) * 2 + 1 : 1;

    FILE *file = fopen(argv[1], "r");
    if (!file) {
        fprintf(stderr, "Can't open \"%s\"\n", argv[1]);
        return 1;
    }

    r_cfg_t *cfg = r_create_cfg();
    register_all_protocols(cfg, 2);
    list_t *r_devs = &cfg->demod->r_devs;
    for (void **iter = r_devs->elems; iter && *iter; ++iter) {
        r_device *r_dev  = *iter;
        r_dev->output_fn = output_handler;
        r_dev->log_fn    = log_handler;
    }

    static char line[65536];
    static bitbuffer_t code;
    static bitbuffer_t bits;
    unsigned codes = 0;
    unsigned valid = 0;
    while (fgets(line, sizeof(line), file)) {
        if (*line != '{') {
            continue;
        }
        line[strcspn(line, "\r\n")] = '\0';
        bitbuffer_clear(&code);
        bitbuffer_parse(&code, line);
        codes += 1;

        unsigned const before = messages;
        run_decoders(r_devs, &code, 0);
        valid += messages > before;
        run_decoders(r_devs, &code, 3);

        for (unsigned n = 0; n < count; ++n) {
            if (n % 8 == 7) {
                randomize(&bits);
            }
            else {
                mutate(&bits, &code);
            }
            run_decoders(r_devs, &bits, rnd(8) ? 0 : 3);
        }
    }
    fclose(file);

    printf("%u decoders, %u codes, %u of them valid, %u messages\n", (unsigned)r_devs->len, codes, valid, messages);
    r_free_cfg(cfg);
    free(cfg);

    // some decoders need more than one message, but most codes have to work
    return codes == 0 || valid < codes * 9 / 10;
}
