/* SPDX-License-Identifier: MIT */
/* DNS-SD publication through the static Avahi core, shared by the audio backend
 * (mdns_avahi_core.c) and the Classic Video publisher (luxairannounce.c). */
#ifndef LUXAIR_ANNOUNCEMENT_H
#define LUXAIR_ANNOUNCEMENT_H
#include <stdint.h>

/* One publication per foreground process. address == NULL follows wlan0 DHCP.
 * A fixed address belongs to the caller's listener and is the only advertised A. */
int announce_start(const char *instance, const char *type, const char *host,
                   uint16_t port, const char **txt, const char *address, unsigned ifindex);
void announce_stop(void);
#endif
