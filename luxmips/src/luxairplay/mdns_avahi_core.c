/* SPDX-License-Identifier: MIT */
/* Shairport Sync classic audio backend for LuxMIPS. */
#include "common.h"
#include "mdns.h"
#include "announcement.h"
#include <stdio.h>

static int publish_audio(char *ap1, char *ap2, int port, char **txt, char **secondary)
{
    (void)ap2;
    (void)secondary;
    char hostname[32];
    snprintf(hostname, sizeof(hostname), "lux-audio-%.12s", ap1);
    return announce_start(ap1, config.regtype, hostname, port, (const char **)txt, NULL, 0);
}

mdns_backend mdns_avahi_core = {
    .name = "avahi-core",
    .mdns_register = publish_audio,
    .mdns_unregister = announce_stop
};
