/** @file
    The librtlsdr functions that sdr.c uses, on top of the esp_rtl_sdr driver for ESP-IDF.

    Only rtlsdr_read_async() works with the stream. The setters store what is wanted
    and the read loop applies it, so there is no locking against the driver.

    Messages go to the ESP-IDF log: the driver has its own tasks, and the log outputs
    of rtl_433 are only safe on its main thread.

    Copyright (C) 2026 David Coulson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "rtl-sdr.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_rtl_sdr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "rtl_433_esp.h"

#define ATTACH_WAIT_MS  15000 // the first dongle enumerates some time after the driver starts
#define READ_TIMEOUT_MS 500
#define MAX_GAINS       29 // sdr.c has room for this many

static char const *const TAG = "rtlsdr_esp";

typedef struct {
    uint32_t freq;
    uint32_t rate;
    int ppm;
    int gain; ///< tenths of a dB, or GAIN_AUTO
    int bias_tee;
    int agc;
} settings_t;

#define GAIN_AUTO (-1000)

struct rtlsdr_dev {
    pthread_mutex_t lock; ///< for want and cancel
    settings_t want;
    int cancel;
};

/* The driver */

// Installed once and kept: uninstalling with a dongle attached fails in the USB host library
static esp_rtl_sdr_handle_t driver;
static int driver_broken;                  // driver is the cleanup handle of a failed install
static volatile uint32_t driver_errors;    // stream died, or a retune failed

static void driver_event(esp_rtl_sdr_event_t event, void const *payload, void *ctx)
{
    (void)ctx;
    if (event == ESP_RTL_SDR_EVT_DISCONNECTED) {
        ESP_LOGW(TAG, "dongle disconnected");
    }
    else if (event == ESP_RTL_SDR_EVT_ERROR) {
        driver_errors++;
        esp_rtl_sdr_error_info_t const *err = payload;
        ESP_LOGW(TAG, "%s %s", err ? esp_rtl_sdr_err_to_name(err->code) : "error", err ? err->message : "");
    }
}

static int driver_install(void)
{
    if (driver_broken) {
        if (esp_rtl_sdr_uninstall(driver) != ESP_OK)
            return -1; // tried again with the next restart
        driver        = NULL;
        driver_broken = 0;
    }
    if (driver)
        return 0;

    rtl_433_esp_config_t const *app = rtl_433_esp_config();
    esp_rtl_sdr_config_t config;
    esp_rtl_sdr_config_default(&config);
    if (app->usb_ring_bytes)
        config.pull_ring_bytes = app->usb_ring_bytes;
    if (app->usb_task_priority)
        config.usb_task_priority = app->usb_task_priority;
    if (app->usb_task_core)
        config.usb_task_core_id = app->usb_task_core - 1;
    config.event_cb      = driver_event;
    config.delivery_mode = ESP_RTL_SDR_DELIVERY_READ;

    esp_err_t err = esp_rtl_sdr_install(&config, &driver);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver install failed: %s", esp_rtl_sdr_err_to_name(err));
        driver_broken = driver != NULL;
        return -1;
    }
    return 0;
}

int rtl_433_esp_get_stats(rtl_433_esp_stats_t *out)
{
    esp_rtl_sdr_metrics_t m;
    if (!driver || driver_broken || esp_rtl_sdr_get_metrics(driver, &m) != ESP_OK)
        return 0;
    *out = (rtl_433_esp_stats_t) {
            .effective_sps = m.effective_sps,
            .sample_rate   = m.sample_rate_sps,
            .frequency     = m.frequency_hz,
            .overruns      = m.overruns,
            .ring_overruns = m.ring_overrun_bytes,
            .bytes_total   = m.bytes_total,
    };
    return 1;
}

/* Devices */

uint32_t rtlsdr_get_device_count(void)
{
    static int waited; // only at the start, a restart must not block the main loop
    if (driver_install() < 0)
        return 0;

    size_t count = 0;
    for (int ms = 0;; ms += 100) {
        esp_rtl_sdr_refresh_device_list(driver);
        esp_rtl_sdr_get_device_count(driver, &count);
        if (count || waited || ms >= ATTACH_WAIT_MS)
            break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    waited = 1;
    return (uint32_t)count;
}

char const *rtlsdr_get_device_name(uint32_t index)
{
    (void)index;
    return esp_rtl_sdr_profile_to_name(esp_rtl_sdr_get_profile(driver));
}

int rtlsdr_get_device_usb_strings(uint32_t index, char *manufact, char *product, char *serial)
{
    esp_rtl_sdr_device_info_t info = {0};
    if (esp_rtl_sdr_get_device_at(driver, index, &info) != ESP_OK)
        return -1;
    strcpy(manufact, info.manufacturer); // NOLINT, 256 bytes as for librtlsdr
    strcpy(product, info.product);       // NOLINT
    strcpy(serial, info.serial);         // NOLINT
    return 0;
}

int rtlsdr_get_index_by_serial(char const *serial)
{
    uint32_t count = rtlsdr_get_device_count();
    for (uint32_t i = 0; i < count; ++i) {
        esp_rtl_sdr_device_info_t info = {0};
        if (esp_rtl_sdr_get_device_at(driver, i, &info) == ESP_OK && !strcmp(info.serial, serial))
            return (int)i;
    }
    return count ? -3 : -2;
}

int rtlsdr_open(rtlsdr_dev_t **out, uint32_t index)
{
    esp_err_t err = esp_rtl_sdr_select_device(driver, index);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "opening dongle %u failed: %s", (unsigned)index, esp_rtl_sdr_err_to_name(err));
        return -1;
    }
    rtlsdr_dev_t *dev = calloc(1, sizeof(*dev));
    if (!dev)
        return -1;
    pthread_mutex_init(&dev->lock, NULL);
    dev->want = (settings_t) {.freq = 433920000, .rate = 250000, .gain = GAIN_AUTO};
    *out      = dev;
    return 0;
}

int rtlsdr_close(rtlsdr_dev_t *dev)
{
    pthread_mutex_destroy(&dev->lock);
    free(dev);
    return 0;
}

/* Settings */

#define SET(dev, field, value)               \
    do {                                     \
        pthread_mutex_lock(&(dev)->lock);    \
        (dev)->want.field = (value);         \
        pthread_mutex_unlock(&(dev)->lock);  \
    } while (0)

static settings_t get_settings(rtlsdr_dev_t *dev)
{
    pthread_mutex_lock(&dev->lock);
    settings_t s = dev->want;
    pthread_mutex_unlock(&dev->lock);
    return s;
}

int rtlsdr_set_center_freq(rtlsdr_dev_t *dev, uint32_t freq)
{
    uint32_t hz;
    if (!esp_rtl_sdr_normalize_frequency(freq, &hz))
        return -1;
    SET(dev, freq, hz);
    return 0;
}

uint32_t rtlsdr_get_center_freq(rtlsdr_dev_t *dev)
{
    return get_settings(dev).freq;
}

int rtlsdr_set_freq_correction(rtlsdr_dev_t *dev, int ppm)
{
    if (ppm < ESP_RTL_SDR_PPM_MIN || ppm > ESP_RTL_SDR_PPM_MAX)
        return -1;
    SET(dev, ppm, ppm);
    return 0;
}

int rtlsdr_set_sample_rate(rtlsdr_dev_t *dev, uint32_t rate)
{
    if (!esp_rtl_sdr_is_rate_supported(rate)) // 225k to 300k and 900k to 3.2M, as librtlsdr
        return -1;
    SET(dev, rate, rate);
    return 0;
}

uint32_t rtlsdr_get_sample_rate(rtlsdr_dev_t *dev)
{
    uint32_t exact = 0;
    esp_rtl_sdr_quantize_sample_rate(get_settings(dev).rate, &exact);
    return exact;
}

enum rtlsdr_tuner rtlsdr_get_tuner_type(rtlsdr_dev_t *dev)
{
    (void)dev;
    return RTLSDR_TUNER_UNKNOWN; // sdr.c only checks for the FC0012, which the driver does not support
}

int rtlsdr_get_tuner_gains(rtlsdr_dev_t *dev, int *gains)
{
    (void)dev;
    size_t count  = 0;
    esp_err_t err = esp_rtl_sdr_get_tuner_gains(driver, gains, gains ? MAX_GAINS : 0, &count);
    return err == ESP_OK ? (int)count : -1;
}

int rtlsdr_set_tuner_gain_mode(rtlsdr_dev_t *dev, int manual)
{
    if (!manual)
        SET(dev, gain, GAIN_AUTO);
    return 0; // manual is set with the gain
}

int rtlsdr_set_tuner_gain(rtlsdr_dev_t *dev, int gain)
{
    SET(dev, gain, gain);
    return 0;
}

int rtlsdr_set_agc_mode(rtlsdr_dev_t *dev, int on)
{
    SET(dev, agc, on != 0);
    return 0;
}

int rtlsdr_set_bias_tee(rtlsdr_dev_t *dev, int on)
{
    SET(dev, bias_tee, on != 0);
    return 0;
}

int rtlsdr_set_direct_sampling(rtlsdr_dev_t *dev, int on)
{
    (void)dev;
    return on ? -1 : 0; // the driver selects it by frequency
}

int rtlsdr_set_offset_tuning(rtlsdr_dev_t *dev, int on)
{
    (void)dev;
    return on ? -1 : 0;
}

/* Stream */

// Failed starts in a row back off (1 s, 2 s, 4 s ... 30 s): rtl_433 restarts the input about every 1.5 s,
// and a dongle that keeps failing is not sent the whole init sequence each time. Kept over rtlsdr_open().
static unsigned start_failures;
static TickType_t start_not_before;

static void check(char const *what, esp_err_t err)
{
    if (err != ESP_OK)
        ESP_LOGW(TAG, "setting the %s failed: %s", what, esp_rtl_sdr_err_to_name(err));
}

/// The tuner does not have the frequency in @p want: go on at the one in @p have, as librtlsdr does.
/// Ending the stream would restart it at this frequency for ever, rtl_433 only hops on when it gets samples.
static void keep_frequency(rtlsdr_dev_t *dev, settings_t const *have, settings_t *want)
{
    ESP_LOGE(TAG, "this tuner can not tune to %u Hz, staying at %u Hz", (unsigned)want->freq, (unsigned)have->freq);
    pthread_mutex_lock(&dev->lock);
    if (dev->want.freq == want->freq)
        dev->want.freq = have->freq; // so that nothing tries it again
    pthread_mutex_unlock(&dev->lock);
    want->freq = have->freq;
}

/// Bring the stream from the settings in @p have to @p want, @p have is NULL if there is no stream yet.
/// A frequency that the tuner does not have is taken back, in @p want and in @p dev.
/// @return 1 if the samples in the driver's buffer are outdated, 0 if not, -1 if the stream failed
static int stream_apply(rtlsdr_dev_t *dev, settings_t const *have, settings_t *want)
{
    int restart = !have || have->rate != want->rate;
    int retune  = 0;

    if (have ? have->ppm != want->ppm : 1) {
        check("frequency correction", esp_rtl_sdr_set_freq_correction(driver, want->ppm));
        retune = 1;
    }

    if (restart) {
        // The driver refuses another rate while it streams
        if (have)
            esp_rtl_sdr_stop(driver, 0);
        esp_err_t err = esp_rtl_sdr_start_hz(driver, want->freq, want->rate);
        if (err == ESP_RTL_SDR_ERR_FAULT) {
            esp_rtl_sdr_stop(driver, 0);
            esp_rtl_sdr_reset(driver);
            err = esp_rtl_sdr_start_hz(driver, want->freq, want->rate);
        }
        if (err == ESP_RTL_SDR_ERR_BAD_FREQ && have && have->freq != want->freq) {
            keep_frequency(dev, have, want);
            err = esp_rtl_sdr_start_hz(driver, want->freq, want->rate);
        }
        if (err != ESP_OK) {
            unsigned wait_s  = start_failures < 5 ? 1u << start_failures : 30;
            start_not_before = xTaskGetTickCount() + pdMS_TO_TICKS(wait_s * 1000);
            start_failures++;
            ESP_LOGE(TAG, "starting at %u Hz, %u S/s failed: %s (attempt %u, next in %u s)",
                    (unsigned)want->freq, (unsigned)want->rate, esp_rtl_sdr_err_to_name(err), start_failures, wait_s);
            return -1;
        }
        start_failures = 0;
    }
    else if (have->freq != want->freq) {
        esp_err_t err = esp_rtl_sdr_set_center_freq(driver, want->freq);
        if (err == ESP_RTL_SDR_ERR_BAD_FREQ) {
            keep_frequency(dev, have, want);
        }
        else if (err != ESP_OK) {
            // The driver is still on the old frequency, and sdr.c labels the blocks with the new one
            ESP_LOGE(TAG, "tuning to %u Hz failed: %s", (unsigned)want->freq, esp_rtl_sdr_err_to_name(err));
            return -1;
        }
        else {
            retune = 1;
        }
    }

    // These need a running stream, and start from the driver's defaults
    if (restart || have->gain != want->gain) {
        check("gain", want->gain == GAIN_AUTO
                        ? esp_rtl_sdr_set_tuner_gain_mode(driver, ESP_RTL_SDR_GAIN_MODE_AUTO)
                        : esp_rtl_sdr_set_tuner_gain(driver, want->gain));
    }
    if (have ? restart || have->bias_tee != want->bias_tee : want->bias_tee)
        check("bias tee", esp_rtl_sdr_set_bias_tee(driver, want->bias_tee));
    if (have ? restart || have->agc != want->agc : want->agc)
        check("digital AGC", esp_rtl_sdr_set_rtl_agc(driver, want->agc));

    return restart || retune;
}

static int is_cancelled(rtlsdr_dev_t *dev)
{
    pthread_mutex_lock(&dev->lock);
    int cancel = dev->cancel;
    pthread_mutex_unlock(&dev->lock);
    return cancel;
}

int rtlsdr_reset_buffer(rtlsdr_dev_t *dev)
{
    (void)dev;
    return 0; // the stream starts with an empty buffer
}

int rtlsdr_read_async(rtlsdr_dev_t *dev, rtlsdr_read_async_cb_t cb, void *ctx, uint32_t buf_num, uint32_t buf_len)
{
    (void)buf_num;
    if (start_failures && (int32_t)(xTaskGetTickCount() - start_not_before) < 0)
        return -1; // backing off, a later restart tries again
    uint8_t *buf = malloc(buf_len);
    if (!buf)
        return -1;

    settings_t have = {0};
    int streaming   = 0;
    int r           = 0;
    size_t len      = 0;
    uint32_t errors = 0;

    while (!is_cancelled(dev)) {
        settings_t want = get_settings(dev);
        if (!streaming || memcmp(&want, &have, sizeof(want))) {
            r = stream_apply(dev, streaming ? &have : NULL, &want);
            if (r < 0)
                break;
            if (r > 0) {
                // drop what was received with the old settings
                size_t got = 0;
                for (int i = 0; i < 64 && esp_rtl_sdr_read(driver, buf, buf_len, 0, &got) == ESP_OK; ++i) {
                }
                len = 0;
                r   = 0;
            }
            if (!streaming)
                errors = driver_errors; // a fault of the start is handled there
            streaming = 1;
            have      = want;
        }

        size_t got    = 0;
        esp_err_t err = esp_rtl_sdr_read(driver, &buf[len], buf_len - len, READ_TIMEOUT_MS, &got);
        if ((err != ESP_OK && err != ESP_RTL_SDR_ERR_TIMEOUT) || errors != driver_errors) {
            ESP_LOGE(TAG, "stream ended: %s", esp_rtl_sdr_err_to_name(err));
            r = -1;
            break;
        }
        len += got;
        if (len < buf_len)
            continue;
        len  = 0;
        want = get_settings(dev);
        if (want.freq == have.freq && want.rate == have.rate) // sdr.c labels the block with the new settings
            cb(buf, buf_len, ctx);
    }

    esp_rtl_sdr_stop(driver, 0);
    free(buf);
    return r;
}

int rtlsdr_cancel_async(rtlsdr_dev_t *dev)
{
    pthread_mutex_lock(&dev->lock);
    dev->cancel = 1;
    pthread_mutex_unlock(&dev->lock);
    return 0;
}
