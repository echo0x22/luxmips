/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxTerm socket protocol (/run/luxterm.sock, SOCK_STREAM): messages are
 *   [type: 1 byte][payload length: 3 bytes, little endian][payload]
 * Relays (one per mirrored SSH login) and the Terminal app (luxterm) talk to luxtermd. */
#ifndef LT_PROTO_H
#define LT_PROTO_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define LT_SOCK		"/run/luxterm.sock"
#define LT_MAXMSG	16384
#define LT_FALLBACK	222		/* relay exit status: nothing mirrored, the login continues plainly */
#define LT_CRASHED	223		/* relay exit status: it failed during the session; plain shell */

enum {
	M_HELLO = 'H',		/* relay -> d: "from=IP user=NAME cols=N rows=N pid=N" */
	M_OUT = 'O',		/* relay -> d: what the session printed */
	M_KEY = 'K',		/* relay -> d: a key was typed (when, never which) */
	M_WINSZ = 'W',		/* relay -> d: the laptop window, "cols rows" */
	M_APPLIED = 'R',	/* relay -> d: the session's pty is now "cols rows" (in order with output) */
	M_BYE = 'B',		/* relay -> d: the session ended */
	M_ACCEPT = 'A',		/* d -> relay: "id cols rows": mirrored, the wall's size for it */
	M_FULL = 'F',		/* d -> relay: eight are shown already */
	M_SIZE = 'S',		/* d -> relay: the wall now wants "cols rows" */
	M_VIEW = 'V',		/* app -> d: show the wall until this connection closes */
	M_ENDED = 'E',		/* d -> app: the person left (BACK held, INPUT) */
	M_BUSY = 'X',		/* d -> app: cannot show (text) */
	M_STATUS = 'Q',		/* app -> d, d -> app: status text */
};

static inline void lt_hdr(uint8_t *h, int type, size_t len)
{
	h[0] = (uint8_t)type;
	h[1] = (uint8_t)len;
	h[2] = (uint8_t)(len >> 8);
	h[3] = (uint8_t)(len >> 16);
}

static inline size_t lt_len(const uint8_t *h) { return (size_t)h[1] | (size_t)h[2] << 8 | (size_t)h[3] << 16; }

/* where the relay and the app find luxtermd: LUXTERM_SOCK overrides it (host tests) */
static inline const char *lt_sock_path(void)
{
	const char *s = getenv("LUXTERM_SOCK");

	return s ? s : LT_SOCK;
}

#endif
