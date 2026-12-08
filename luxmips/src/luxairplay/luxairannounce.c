/* SPDX-License-Identifier: MIT */
/* Foreground publisher owned by the lifecycle of a ready video listener. */
#define _GNU_SOURCE
#include "announcement.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static unsigned wlan_address(int fd, struct in_addr expected)
{
    struct ifreq req = {.ifr_name = "wlan0"};
    if (ioctl(fd, SIOCGIFFLAGS, &req) < 0 || !(req.ifr_flags & IFF_UP) ||
        ioctl(fd, SIOCGIFADDR, &req) < 0 ||
        ((struct sockaddr_in *)&req.ifr_addr)->sin_addr.s_addr != expected.s_addr)
        return 0;
    return if_nametoindex(req.ifr_name);
}

int main(int argc, char **argv)
{
    struct in_addr ip;
    char deviceid[] = "deviceid=00:00:00:00:00:00";
    char hostname[] = "lux-video-000000000000";
    if (argc != 4 || inet_pton(AF_INET, argv[1], &ip) != 1 || strlen(argv[2]) != 17 ||
        !argv[3][0] || strspn(argv[3], "0123456789") != strlen(argv[3]))
        goto usage;
    long port = strtol(argv[3], NULL, 10);
    if (port < 1 || port > 65535)
        goto usage;
    size_t digit = strlen("lux-video-");
    for (int i = 0; i < 17; i++) {
        unsigned char c = argv[2][i];
        if (i % 3 == 2) {
            if (c != ':') goto usage;
        } else {
            if (!isxdigit(c)) goto usage;
            deviceid[9 + i] = toupper(c);
            hostname[digit++] = tolower(c);
        }
    }

    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0)
        return 1;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    unsigned iface = wlan_address(fd, ip);
    if (!iface) {
        fprintf(stderr, "luxairannounce: IPv4 address is not active on wlan0\n");
        return 1;
    }
    const char *txt[] = {deviceid, "features=0x1", "model=LuxMIPS1,1", "srcvers=130.14",
                         "flags=0x80", "pw=true", NULL};
    if (announce_start("LuxMIPS Video", "_airplay._tcp", hostname, port, txt, argv[1], iface) < 0)
        return 1;
    int rc = 0;
    struct timespec interval = {.tv_sec = 1};
    while (sigtimedwait(&signals, NULL, &interval) < 0) {
        if ((errno != EAGAIN && errno != EINTR) || wlan_address(fd, ip) != iface) {
            rc = 1;
            break;
        }
    }
    announce_stop();
    close(fd);
    return rc;
usage:
    fprintf(stderr, "usage: luxairannounce WIFI_IPV4 DEVICE_MAC PORT\n");
    return 2;
}
