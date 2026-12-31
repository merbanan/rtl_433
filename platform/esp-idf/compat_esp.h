/** @file
    ESP-IDF (newlib and lwIP) compatibility.

    topic: POSIX and netdb functions and definitions
    issue: newlib and lwIP do not have all that rtl_433 uses, and exit() restarts the chip
    solution: component.cmake includes this header in front of every source file, see compat_esp.c
*/

#ifndef PLATFORM_ESP_IDF_COMPAT_ESP_H_
#define PLATFORM_ESP_IDF_COMPAT_ESP_H_

// No lwIP header here: they include unistd.h, and its names (sync) are also used in the decoders
#include <limits.h>
#include <stdlib.h>
#include <time.h>

#ifndef NI_NUMERICHOST
#define NI_NUMERICHOST 1
#endif
#ifndef NI_NUMERICSERV
#define NI_NUMERICSERV 0x00000008 // spelled as in ESP-IDF's net/if.h, which is included later
#endif
#ifndef INET6_ADDRSTRLEN
#define INET6_ADDRSTRLEN 46 // only defined with IPv6 enabled
#endif
#ifndef _POSIX_HOST_NAME_MAX
#define _POSIX_HOST_NAME_MAX 128
#endif

char const *gai_strerror(int ecode);
time_t timegm(struct tm *tm);

void rtl_433_esp_exit(int code) __attribute__((noreturn));
#define exit(code) rtl_433_esp_exit(code)

#endif /* PLATFORM_ESP_IDF_COMPAT_ESP_H_ */
