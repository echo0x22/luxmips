/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcastd internals shared by the daemon (luxcastd.c) and its per-connection children (lxsess.c).
 *
 * Every TCP cast connection and every HTTP request runs in a child process; the children ask
 * the daemon (one SOCK_SEQPACKET socketpair each, text messages) for anything that needs global
 * state: whether pairing is allowed now, the PIN or browser code, storing a new pair key, taking
 * the screen from a previous cast. Requests (child -> daemon) and answers:
 *   hello pair|session IP CIDHEX KIND NAME   -> ok [PIN DRAW] | deny STATUS REASON
 *   pairfail                                 (a wrong PIN; three end the PIN and block the address)
 *   paired CIDHEX KEYHEX NAME                (store the new key)
 *   refused                                  (BACK on the projector: the address is blocked 30 min)
 *   start KIND IP NAME                       -> go | deny REASON  (preempts the running cast)
 *   stats TEXT                               (key=value pairs for /run/luxcast.state)
 *   code IP                                  -> ok CODE DRAW | deny REASON   (phone browser)
 *   token IP TOKEN                           -> ok | deny REASON             (QR one-time link)
 *   cast IP CODE|TOKEN                       -> ok | deny REASON
 *   stopreq IP                               -> ok | deny
 * The daemon may send "stop" to a child at any time (preempted, PIN expired, code used). */
#ifndef LUXCASTD_H
#define LUXCASTD_H
#include <stddef.h>
#include <stdint.h>

struct ld_conf {
	char name[65];		/* shown on clients; default: hostname */
	char pairing[16];	/* idle (default) | always | off */
	int latency_ms;		/* -1 = adaptive */
	int sync;
	int audio_offset_ms;
};

extern struct ld_conf CONF;
extern uint8_t SID[16];
extern const char *STORE_PATH;
extern char ld_ip[48];		/* the projector's address (for the page and the QR link) */

int ipc_send(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int ipc_recv(int fd, char *buf, size_t n, int timeout_ms);	/* bytes, 0 timeout, -1 closed */
void hex(char *out, const uint8_t *p, size_t n);
int unhex(uint8_t *out, const char *s, size_t n);

void sess_lxc2(int fd, int ipc, const char *ip);	/* child: one cast connection; exits */
void sess_web(int fd, int ipc, const char *ip);		/* child: one HTTP request; may become a pull cast */
#endif
