/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LUXNET_H
#define LUXNET_H
/* Header-only network helper for the programs that tell a phone where to connect (luxcast,
 * luxremote). */
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <string.h>

/* the address phones reach us at: wlan0 first, else any non-loopback IPv4 */
static inline void lux_lan_ipv4(char *out, size_t cap)
{
	struct ifaddrs *ifa, *i;

	out[0] = 0;
	if (getifaddrs(&ifa))
		return;
	for (int pass = 0; pass < 2 && !out[0]; pass++)
		for (i = ifa; i; i = i->ifa_next) {
			if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK))
				continue;
			if (!pass && strcmp(i->ifa_name, "wlan0"))
				continue;
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, (socklen_t)cap);
			break;
		}
	freeifaddrs(ifa);
}

#endif
