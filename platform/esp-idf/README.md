# rtl_433 as an ESP-IDF component

Everything for ESP-IDF is in this directory, the sources in `src/` are built without changes:

- `component.cmake`: the component, included by the top-level `CMakeLists.txt`
- `rtl_433_esp.c`, `include/rtl_433_esp.h`: start rtl_433 from an application
- `rtlsdr_esp.c`, `rtl-sdr.h`: the librtlsdr functions that `sdr.c` uses, on top of the esp_rtl_sdr driver
- `compat_esp.c`, `compat_esp.h`: functions that newlib and lwIP do not have

Put the source tree in the `components/` directory of your project, as `components/rtl_433`:

```c
#include "rtl_433_esp.h"

static char *argv[] = {"rtl_433", "-D", "restart", "-F", "http", NULL};
rtl_433_esp_start(5, argv, NULL);
```

Start the network first if you use a network output. The options are the same as on the command line.
rtl_433 starts lwIP itself (`esp_netif_init()`), its threads talk over the loopback interface (`CONFIG_LWIP_NETIF_LOOPBACK`, on by default).
An error that ends rtl_433 does not restart the chip, use `on_exit` in the config to get the exit code.
rtl_433 also ends, with code 2, if the input does not start, for example with no dongle after 15 seconds.

The hostname in the MQTT, syslog and InfluxDB outputs is the one of the default network interface.
If that is still the ESP-IDF default, it is `rtl433-` and the last three bytes of the MAC address.

## Input

With the [esp_rtl_sdr](https://github.com/hardcoreerik/esp-rtl-sdr) driver as `components/esp_rtl_sdr`, the RTL-SDR
dongle on the USB host port of an ESP32-P4 is the default input. Select it with `-d 0` or `-d :<serial>` as usual, and use
`-D restart` to go on after the dongle was unplugged. Without the driver use `-d rtl_tcp:host:port`.
A stream that does not start is tried again after 1, 2, 4 and up to 30 seconds.
`rtl_433_esp_get_stats()` reads the sample rate that is delivered and the overruns of the stream.

esp_rtl_sdr is licensed AGPL-3.0-only. A firmware that links it is licensed AGPL-3.0 as a whole,
rtl_433 itself stays GPL-2.0-or-later.

## Settings

The sample buffers need about 6 MB of PSRAM and come from `malloc()`:

```
CONFIG_SPIRAM=y
CONFIG_SPIRAM_USE_MALLOC=y
```

The application is about 1.3 MB, more than the default partition has room for:

```
CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y
```
