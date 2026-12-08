/* SPDX-License-Identifier: GPL-2.0-only */
/* LXC2: the LuxMIPS cast protocol (laptop sender scripts/luxcast, the Android app, luxcastd).
 * UDP discovery on port 7330: "LXC2?" -> "LXC2 1 TCP WEB SID NAME".
 * "LXC2? addr" also requests an explicit receiver IPv4 address (broadcast relays
 * can rewrite the source): "LXC2 2 TCP WEB SID IPV4 NAME". Older receivers
 * answer either query with v1. Authenticate the selected SID during pairing.
 * One TCP connection to port 7330 per cast; all integers big-endian.
 *
 * 1. Hello, in the clear.
 *    client: "LXC2" u8 version=1, u8 mode (0 session, 1 pair), u8 kind (1 laptop, 2 phone, 3 other),
 *            cid[16] (random, kept by the client), cn[16] (fresh nonce), u8 n, name[n] (UTF-8, <= 64)
 *    server: "LXS2" u8 version=1, u8 status, sid[16] (projector id), sn[16] (fresh nonce), u8 n, name[n]
 *    status != 0 ends the connection (see enum lxs_status).
 *
 * 2a. Session (mode 0, cid paired before; K = the pair key both sides stored):
 *    client: mac_c[32] = HMAC(K, "LXC2 auth c" | cid | sid | cn | sn)
 *    server: u8 status, then (status 0) mac_s[32] = HMAC(K, "LXC2 auth s" | cid | sid | cn | sn)
 *
 * 2b. Pairing (mode 1). The projector shows a 6-digit PIN; the user types it on the client. An EKE
 *    over X25519 (one guess per attempt for an active attacker; the PIN is single-use, 3 tries):
 *    mask_x = SHA-256("LXC2 mask " x | pin | cid | sid | cn | sn), x = "c" or "s", top bit cleared
 *    client: Xc ^ mask_c (32)              Xc = X25519(a, 9)
 *    server: Xs ^ mask_s (32)              Xs = X25519(b, 9)
 *    Z = X25519(a, Xs) = X25519(b, Xc) (all-zero Z = abort)
 *    K = HMAC(Z, "LXC2 pair" | cid | sid | cn | sn | Xc | Xs | pin)
 *    client: HMAC(K, "LXC2 confirm c" | cn | sn)
 *    server: u8 status (0 ok, 6 wrong PIN), then HMAC(K, "LXC2 confirm s" | cn | sn)
 *    Both store K (server: per cid, client: per sid) and continue as a session.
 *
 * 3. Records, both directions: u32 len, then ChaCha20-Poly1305(key, nonce = 0^4 | u64 counter,
 *    aad = the 4 length bytes) of (u8 type | payload); len counts ciphertext + 16-byte tag;
 *    counters start at 0 in each direction.
 *    key c->s = HMAC(K, "LXC2 key c2s" | cn | sn), key s->c = HMAC(K, "LXC2 key s2c" | cn | sn)
 *
 * The phone-browser page (ScreenStream pull) is plain HTTP on port 7380 and authorised by a
 * one-time 6-digit code shown on the projector (or the one-time link in the Cast screen's QR). */
#ifndef LXPROTO_H
#define LXPROTO_H

#define LXC2_PORT	7330		/* TCP casts, UDP discovery */
#define LXC2_WEB_PORT	7380		/* HTTP page for phone browsers */
#define LXC2_VERSION	1
#define LXC2_MAX_RECORD	(2u << 20)	/* one access unit or JPEG */

enum lxs_status {
	LXS_OK = 0,
	LXS_UNKNOWN = 1,	/* not paired (any more): connect again in pairing mode */
	LXS_BUSY = 2,		/* projector busy (an app or a video is on screen, another pairing runs) */
	LXS_BLOCKED = 3,	/* too many attempts or refused recently: wait */
	LXS_VERSION = 4,
	LXS_AUTH = 5,		/* session MAC wrong (forgotten on the projector?) */
	LXS_PIN = 6,		/* wrong PIN */
	LXS_REFUSED = 7,	/* refused on the projector (BACK) or the PIN timed out */
	LXS_OFF = 8,		/* pairing switched off in /etc/luxcast.conf */
};

enum lxm_type {
	/* client -> projector */
	LXM_VCONF = 0x01,	/* u8 codec (1 H.264 Annex-B, 2 MJPEG), u16 width, u16 height, u16 fps */
	LXM_VFRAME = 0x02,	/* u32 seq, i64 pts_us, u8 flags (1 = key frame), data */
	LXM_ACONF = 0x03,	/* u8 codec (1 PCM s16le, 2 AAC, 3 Opus), u32 rate, u8 channels, u8 n, cfg[n] */
	LXM_AFRAME = 0x04,	/* i64 pts_us, data */
	LXM_PING = 0x05,	/* i64 t_client_us */
	LXM_BYE = 0x06,		/* u8 reason */
	LXM_INFO = 0x07,	/* UTF-8 text shown in the HUD (e.g. "x264 4200 kbit/s") */
	/* projector -> client */
	LXM_PONG = 0x81,	/* i64 t_client_us (echo), i64 t_server_us */
	LXM_ACK = 0x82,		/* u32 seq, i64 t_server_us at arrival, u32 decode_us */
	LXM_SHOWN = 0x83,	/* i64 pts_us, i64 t_server_us when the engine latched it */
	LXM_IDR = 0x84,		/* please send a key frame */
	LXM_STATS = 0x85,	/* UTF-8 "key=value ..." once a second */
	LXM_SBYE = 0x86,	/* u8 reason: 1 stopped on the projector, 2 another device took over, 3 error */
};

enum { LXB_STOPPED = 1, LXB_TAKEN = 2, LXB_ERROR = 3 };
#endif
