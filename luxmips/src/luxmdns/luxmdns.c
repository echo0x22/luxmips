// SPDX-License-Identifier: GPL-2.0-only
/* luxmdns: minimal mDNS responder for LuxMIPS — answers "<hostname>.local" (A record) with the
 * current IPv4 address of wlan0, so `ssh root@luxmips.local` works whatever DHCP hands out.
 * Announces twice at start and whenever the address or interface changes. */
#include <arpa/inet.h>
#include <ctype.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <arpa/nameser.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char host[64] = "luxmips";
static const char *ifname = "wlan0";

static uint32_t if_addr(int s)
{
	struct ifreq r;

	memset(&r, 0, sizeof(r));
	snprintf(r.ifr_name, sizeof(r.ifr_name), "%s", ifname);
	if (ioctl(s, SIOCGIFADDR, &r) < 0)
		return 0;
	return ((struct sockaddr_in *)&r.ifr_addr)->sin_addr.s_addr;
}

static int refresh_membership(int s, struct ip_mreqn *joined)
{
	struct ip_mreqn next = { .imr_multiaddr.s_addr = inet_addr("224.0.0.251") };

	next.imr_ifindex = if_nametoindex(ifname);
	if (next.imr_ifindex)
		next.imr_address.s_addr = if_addr(s);
	if (!next.imr_address.s_addr)
		next.imr_ifindex = 0;
	if (next.imr_ifindex == joined->imr_ifindex &&
	    next.imr_address.s_addr == joined->imr_address.s_addr)
		return 0;

	/* Linux keys membership by group and ifindex. A replaced wlan0 may
	 * have the same DHCP address as the interface that disappeared. */
	if (joined->imr_ifindex) {
		setsockopt(s, IPPROTO_IP, IP_DROP_MEMBERSHIP, joined, sizeof(*joined));
		*joined = (struct ip_mreqn){0};
	}
	if (!next.imr_ifindex || if_nametoindex(ifname) != (unsigned int)next.imr_ifindex)
		return 0;
	/* Set the egress interface first. If either operation fails there
	 * is no new membership to record; retry at the next poll. */
	if (setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &next, sizeof(next)) < 0 ||
	    setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &next, sizeof(next)) < 0)
		return 0;
	*joined = next;
	return 1;
}

/* name "<host>.local" in DNS label form */
static int put_name(uint8_t *p)
{
	size_t n = strlen(host);

	p[0] = (uint8_t)n; memcpy(p + 1, host, n);
	memcpy(p + 1 + n, "\5local\0", 7);
	return (int)(n + 8);
}

static void logq(const struct sockaddr_in *f, uint16_t type, uint16_t cls)
{
	struct stat st;
	FILE *l;

	/* /run is a small tmpfs and anyone on the LAN can ask: start over at 64 KiB */
	l = fopen("/run/luxmdns.log", !stat("/run/luxmdns.log", &st) && st.st_size > 64 * 1024 ? "w" : "a");
	if (!l)
		return;
	fprintf(l, "%ld query from %s:%u type %u%s\n", (long)time(NULL), inet_ntoa(f->sin_addr),
		ntohs(f->sin_port), type, (cls & 0x8000) ? " (QU)" : "");
	fclose(l);
}

static void answer(int s, uint32_t ip, uint16_t id, int unicast, const struct sockaddr_in *to, const uint8_t *query, size_t questions_end)
{
	uint8_t b[640];
	int legacy = query != NULL;
	int k = 12;
	struct sockaddr_in m = { .sin_family = AF_INET, .sin_port = htons(5353) };

	memset(b, 0, 12);
	b[0] = id >> 8; b[1] = id & 0xff;
	b[2] = 0x84;			/* response, authoritative */
	if (legacy) {                     /* RFC 6762 §6.7: repeat the legacy Question Section */
		b[4] = query[4]; b[5] = query[5];
		memcpy(b + 12, query + 12, questions_end - 12);
		k = (int)questions_end;
	}
	b[7] = 1;			/* one answer */
	k += put_name(b + k);
	b[k++] = 0; b[k++] = 1;		/* A */
	b[k++] = legacy ? 0 : 0x80; b[k++] = 1;	/* cache-flush, IN */
	b[k++] = 0; b[k++] = 0; b[k++] = 0; b[k++] = legacy ? 10 : 120;	/* TTL 120 s */
	b[k++] = 0; b[k++] = 4;
	memcpy(b + k, &ip, 4); k += 4;
	m.sin_addr.s_addr = inet_addr("224.0.0.251");
	sendto(s, b, (size_t)k, 0, (const struct sockaddr *)(unicast ? to : &m), sizeof(m));
}

int main(int argc, char **argv)
{
	int s = socket(AF_INET, SOCK_DGRAM, 0), one = 1, ttl = 255;
	char fullname[sizeof(host) + sizeof(".local")];
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(5353), .sin_addr.s_addr = htonl(INADDR_ANY) };
	struct ip_mreqn joined = {0};
	time_t next_check = 0;

	if (argc > 1)
		snprintf(host, sizeof(host), "%s", argv[1]);
	else
		gethostname(host, sizeof(host) - 1);
	snprintf(fullname, sizeof(fullname), "%s.local", host);
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	setsockopt(s, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl));
	setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
	if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0)
		return perror("luxmdns: bind"), 1;
	for (;;) {
		struct pollfd pf = { s, POLLIN, 0 };
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		time_t now = ts.tv_sec;

		if (now >= next_check) {		/* the address may come later or change */
			next_check = now + 5;
			if (refresh_membership(s, &joined)) {
				answer(s, joined.imr_address.s_addr, 0, 0, NULL, NULL, 0);
				sleep(1);
				answer(s, joined.imr_address.s_addr, 0, 0, NULL, NULL, 0);
			}
		}
		if (poll(&pf, 1, 2000) > 0) {
			uint8_t q[512];
			struct sockaddr_in from;
			socklen_t fl = sizeof(from);
			ssize_t n = recvfrom(s, q, sizeof(q), 0, (struct sockaddr *)&from, &fl);
			int qd, i, off = 12, reply = 0, unicast = 0;

			if (n < 12 || (q[2] & 0x80) || !joined.imr_ifindex)
				continue;
			qd = q[4] << 8 | q[5];
			for (i = 0; i < qd && off < n; i++) {
				char name[NS_MAXDNAME];
				int used = dn_expand(q, q + n, q + off, name, sizeof(name));
				if (used < 0 || off + used + 4 > n)
					break;
				off += used;
				unsigned type = q[off] << 8 | q[off + 1], cls = q[off + 2] << 8 | q[off + 3];
				off += 4;
				if (strcasecmp(name, fullname) || ((cls & 0x7fff) != 1 && (cls & 0x7fff) != 255))
					continue;
				logq(&from, type, cls);
				if (type != 1 && type != 255) continue;
				if (!reply) unicast = 1;
				if (!(cls & 0x8000)) unicast = 0;
				reply = 1;
			}
			if (reply && i == qd) {
				int legacy = ntohs(from.sin_port) != 5353;
				answer(s, joined.imr_address.s_addr, legacy ? (uint16_t)(q[0] << 8 | q[1]) : 0,
				       legacy || unicast, &from, legacy ? q : NULL, (size_t)off);
			}
		}
	}
}
