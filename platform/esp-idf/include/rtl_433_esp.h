/** @file
    Run rtl_433 in an ESP-IDF application.

    Copyright (C) 2026 David Coulson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#ifndef RTL_433_ESP_H_
#define RTL_433_ESP_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// All zero is the default for each setting.
typedef struct rtl_433_esp_config {
    size_t stack_size;          ///< stack of the main thread, default 64 KB
    size_t input_stack_size;    ///< stack of the input thread, default 8 KB
    int priority;               ///< priority of both threads, default from the pthread config
    size_t usb_ring_bytes;      ///< sample buffer of the USB driver
    uint8_t usb_task_priority;  ///< priority of the USB driver's task
    uint8_t usb_task_core;      ///< core of the USB driver's task plus 1, so 1 or 2
    void (*on_exit)(int code);  ///< called on the ending thread when rtl_433 ends, also with an error
} rtl_433_esp_config_t;

/// Start rtl_433 on its own thread, with the options in @p argv as on the command line.
/// @p argv and @p config must stay valid, @p config can be NULL.
/// @return 0 if the thread was started
int rtl_433_esp_start(int argc, char **argv, rtl_433_esp_config_t const *config);

/// The config from the start, never NULL.
rtl_433_esp_config_t const *rtl_433_esp_config(void);

/// Counters of the USB stream.
typedef struct rtl_433_esp_stats {
    uint32_t effective_sps; ///< samples per second that were delivered
    uint32_t sample_rate;   ///< sample rate that is set
    uint32_t frequency;     ///< center frequency that is tuned
    uint32_t overruns;      ///< USB transfers that could not be delivered
    uint64_t ring_overruns; ///< bytes that were overwritten, because rtl_433 did not read them in time
    uint64_t bytes_total;   ///< bytes received since the stream started
} rtl_433_esp_stats_t;

/// Read the counters, from any task. Only with the esp_rtl_sdr driver in the build.
/// @return 1 with @p out filled, 0 if the USB driver is not started
int rtl_433_esp_get_stats(rtl_433_esp_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* RTL_433_ESP_H_ */
