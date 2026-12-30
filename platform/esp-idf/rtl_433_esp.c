/** @file
    Run rtl_433 in an ESP-IDF application.

    rtl_433 runs on a pthread, because pthread_self() aborts on any other task.

    Copyright (C) 2026 David Coulson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "rtl_433_esp.h"

#include <pthread.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_pthread.h"

int rtl_433_main(int argc, char **argv); // main() in rtl_433.c

static struct {
    int argc;
    char **argv;
    rtl_433_esp_config_t config;
    pthread_t thread;
    int started;
} app;

rtl_433_esp_config_t const *rtl_433_esp_config(void)
{
    return &app.config;
}

static void set_thread_config(char const *name, size_t stack_size)
{
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name       = name;
    cfg.stack_size        = stack_size;
    if (app.config.priority)
        cfg.prio = app.config.priority;
    esp_pthread_set_cfg(&cfg); // for the threads that the calling thread creates
}

static void ended(int code)
{
    ESP_LOGW("rtl_433", "ended with code %d", code);
    if (app.config.on_exit)
        app.config.on_exit(code);
}

static void *main_thread(void *arg)
{
    (void)arg;
    app.thread = pthread_self();
    set_thread_config("rtl_433_input", app.config.input_stack_size ? app.config.input_stack_size : 8 * 1024);
    ended(rtl_433_main(app.argc, app.argv));
    return NULL;
}

/// In place of exit(), which restarts the chip. See compat_esp.h.
void rtl_433_esp_exit(int code)
{
    if (pthread_equal(app.thread, pthread_self()))
        ended(code);
    pthread_exit(NULL);
}

int rtl_433_esp_start(int argc, char **argv, rtl_433_esp_config_t const *config)
{
    if (app.started) // the state of rtl_433 is not cleaned up after an exit()
        return -1;
    app.argc = argc;
    app.argv = argv;
    if (config)
        app.config = *config;

    // rtl_433 always has a mongoose manager, and that opens lwIP sockets, also with no network output
    if (esp_netif_init() != ESP_OK)
        return -1;

    size_t stack_size = app.config.stack_size ? app.config.stack_size : 64 * 1024;
    esp_pthread_cfg_t caller;
    if (esp_pthread_get_cfg(&caller) != ESP_OK) // the caller has none, and that call zeroed ours
        caller = esp_pthread_get_default_config();
    set_thread_config("rtl_433", stack_size);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size); // with an attr ESP-IDF takes the size from it, not from the config
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    int r       = pthread_create(&thread, &attr, main_thread, NULL);
    app.started = !r;
    pthread_attr_destroy(&attr);
    esp_pthread_set_cfg(&caller);
    return r;
}
