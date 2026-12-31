/** @file
    Pulse data loader unit tests.

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "pulse_data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_OOK_FILE "pulse-data-test.ook"

static unsigned passed = 0;
static unsigned failed = 0;

#define ASSERT(expr) \
    do { \
        if (expr) { \
            ++passed; \
        } \
        else { \
            ++failed; \
            fprintf(stderr, "FAIL: line %d: %s\n", __LINE__, #expr); \
        } \
    } while (0)

static int load_ook_bytes(char const *buf, size_t len, pulse_data_t *data)
{
    FILE *fp = fopen(TEST_OOK_FILE, "wb+");
    if (!fp) {
        fprintf(stderr, "FAIL: could not open %s\n", TEST_OOK_FILE);
        ++failed;
        return -1;
    }
    if (len > 0 && fwrite(buf, 1, len, fp) != len) {
        fprintf(stderr, "FAIL: could not write %s\n", TEST_OOK_FILE);
        fclose(fp);
        remove(TEST_OOK_FILE);
        ++failed;
        return -1;
    }
    rewind(fp);
    struct timeval now = {0};
    pulse_data_load(fp, &now, data, 1000000);
    fclose(fp);
    remove(TEST_OOK_FILE);
    return 0;
}

static void test_valid_ook(void)
{
    static char const input[] =
            ";pulse data\n"
            ";freq1 433920000\n"
            "500 1000\n"
            "300,400\n"
            "700\n"
            "250 750";
    pulse_data_t data;
    if (load_ook_bytes(input, sizeof(input) - 1, &data) != 0) {
        return;
    }
    ASSERT(data.freq1_hz == 433920000.0f);
    ASSERT(data.num_pulses == 4);
    ASSERT(data.pulse[0] == 500 && data.gap[0] == 1000);
    ASSERT(data.pulse[1] == 300 && data.gap[1] == 400);
    ASSERT(data.pulse[2] == 700 && data.gap[2] == 0);
    ASSERT(data.pulse[3] == 250 && data.gap[3] == 750);
}

static void test_eof_without_newline_no_stale_read(void)
{
    // Second line has no trailing newline; must not read past NUL into "5000" from line 1.
    static char const input[] = "200 5000\n100";
    pulse_data_t data;
    if (load_ook_bytes(input, sizeof(input) - 1, &data) != 0) {
        return;
    }
    ASSERT(data.num_pulses == 2);
    ASSERT(data.pulse[0] == 200 && data.gap[0] == 5000);
    ASSERT(data.pulse[1] == 100 && data.gap[1] == 0);
}

static void test_blank_nul_and_non_numeric_lines(void)
{
    static char const input[] = "\n   \n\0"
                                "300 400\nfoo\n500 600\n";
    pulse_data_t data;
    if (load_ook_bytes(input, sizeof(input) - 1, &data) != 0) {
        return;
    }
    ASSERT(data.num_pulses == 1);
    ASSERT(data.pulse[0] == 500 && data.gap[0] == 600);
}

static void test_full_line_buffer_no_oob_read(void)
{
    // 1023 digits fill char s[1024] in pulse_data_load(), placing NUL at s[1023].
    char input[1023];
    memset(input, '1', sizeof(input));
    pulse_data_t data;
    if (load_ook_bytes(input, sizeof(input), &data) != 0) {
        return;
    }
    ASSERT(data.num_pulses == 0);
}

int main(void)
{
    test_valid_ook();
    test_eof_without_newline_no_stale_read();
    test_blank_nul_and_non_numeric_lines();
    test_full_line_buffer_no_oob_read();

    fprintf(stderr, "pulse-data-test:: (%u/%u) passed, (%u) failed.\n",
            passed, passed + failed, failed);
    return failed > 0 ? 1 : 0;
}
