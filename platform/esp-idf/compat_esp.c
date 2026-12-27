/** @file
    ESP-IDF (newlib and lwIP) compatibility.

    topic: POSIX and netdb functions
    issue: newlib and lwIP lack a few that rtl_433 calls; it does not link without them
    solution: provide minimal versions on ESP-IDF. There are no signals, no processes and usually no
    filesystem; the network outputs only need a name for themselves and numeric addresses.

    Copyright (C) 2026 David Coulson

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.
*/

#include "compat_esp.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>

#include "esp_mac.h"
#include "esp_netif.h"
#include "sdkconfig.h"

char const *gai_strerror(int ecode)
{
    static char buf[32];
    snprintf(buf, sizeof(buf), "getaddrinfo error %d", ecode);
    return buf;
}

// newlib has none, picolibc (the default from ESP-IDF 6) has one that wins over this weak one.
// Does not normalize or complete @p tm, r_util.c only needs the result.
__attribute__((weak)) time_t timegm(struct tm *tm)
{
    // days from 1970-01-01, see https://howardhinnant.github.io/date_algorithms.html#days_from_civil
    int y = tm->tm_year + 1900;
    int m = tm->tm_mon + 1;
    y -= m <= 2;
    int era      = (y >= 0 ? y : y - 399) / 400;
    int yoe      = y - era * 400;
    int doy      = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + tm->tm_mday - 1;
    int doe      = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}

// rtl_433 sets up SIGINT/SIGTERM handlers; there are no signals here
int sigaction(int sig, struct sigaction const *act, struct sigaction *old)
{
    (void)sig;
    (void)act;
    if (old)
        memset(old, 0, sizeof(*old));
    return 0;
}

#ifndef CONFIG_VFS_SUPPORT_DIR // ESP-IDF has access() with this option
// Used to probe for config files
int access(char const *path, int mode)
{
    (void)mode;
    struct stat st;
    return stat(path, &st);
}
#endif

// Names this receiver in MQTT, syslog and InfluxDB output
int gethostname(char *name, size_t len)
{
    if (len == 0)
        return -1;
    char const *hostname = NULL;
    esp_netif_t *netif   = esp_netif_get_default_netif();
    if (netif && esp_netif_get_hostname(netif, &hostname) == ESP_OK && hostname
            && strcmp(hostname, CONFIG_LWIP_LOCAL_HOSTNAME)) {
        snprintf(name, len, "%s", hostname);
        return 0;
    }
    // The default name is the same on every chip: two receivers would share an MQTT client id and topic
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    snprintf(name, len, "rtl433-%02x%02x%02x", mac[3], mac[4], mac[5]);
    return 0;
}

// Numeric addresses only, which is all rtl_433 asks for (NI_NUMERICHOST | NI_NUMERICSERV)
int getnameinfo(struct sockaddr const *addr, socklen_t addrlen, char *host, socklen_t hostlen,
        char *serv, socklen_t servlen, int flags)
{
    (void)addrlen;
    (void)flags;
    void const *src;
    unsigned port;
    if (addr->sa_family == AF_INET) {
        src  = &((struct sockaddr_in const *)addr)->sin_addr;
        port = ntohs(((struct sockaddr_in const *)addr)->sin_port);
    }
#if LWIP_IPV6
    else if (addr->sa_family == AF_INET6) {
        src  = &((struct sockaddr_in6 const *)addr)->sin6_addr;
        port = ntohs(((struct sockaddr_in6 const *)addr)->sin6_port);
    }
#endif
    else {
        return -1;
    }
    if (host && hostlen > 0 && inet_ntop(addr->sa_family, src, host, hostlen) == NULL)
        return -1;
    if (serv && servlen > 0)
        snprintf(serv, servlen, "%u", port);
    return 0;
}

// write_sigrok.c starts sigrok-cli or PulseView; there are no processes to start
int execvp(char const *file, char *const argv[])
{
    (void)file;
    (void)argv;
    errno = ENOSYS;
    return -1;
}
