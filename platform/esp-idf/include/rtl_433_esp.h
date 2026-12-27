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
    void (*on_exit)(int code);  ///< called on the ending thread when rtl_433 ends, also with an error
} rtl_433_esp_config_t;

/// Start rtl_433 on its own thread, with the options in @p argv as on the command line.
/// @p argv and @p config must stay valid, @p config can be NULL.
/// @return 0 if the thread was started
int rtl_433_esp_start(int argc, char **argv, rtl_433_esp_config_t const *config);

/// The config from the start, never NULL.
rtl_433_esp_config_t const *rtl_433_esp_config(void);

#ifdef __cplusplus
}
#endif

#endif /* RTL_433_ESP_H_ */
