/* SPDX-License-Identifier: GPL-2.0-only */
/* Client for the PIN exchange used by the ScreenStream 4.4 browser player. */
#include <curl/curl.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define JSMN_STATIC
#define JSMN_STRICT
#include <jsmn.h>
#include "lxcrypto.h"
#include "lxscreenstream44.h"

struct lxss44 {
	CURL *curl;
	curl_socket_t fd;
	int (*stopped)(void *);
	void *arg;
};

static void hex_string(char *out, const uint8_t *bytes, size_t size)
{
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < size; i++) {
		*out++ = hex[bytes[i] >> 4];
		*out++ = hex[bytes[i] & 15];
	}
	*out = 0;
}

static int progress(void *arg, curl_off_t dl, curl_off_t got, curl_off_t ul, curl_off_t sent)
{
	struct lxss44 *ws = arg;
	return ws->stopped(ws->arg);
}

static int ws_wait(struct lxss44 *ws, short events)
{
	struct pollfd pf = {ws->fd, events, 0};
	for (;;) {
		if (ws->stopped(ws->arg))
			return -1;
		int n = poll(&pf, 1, 100);
		if (n > 0)
			return pf.revents & events ? 0 : -1;
		if (n < 0 && errno != EINTR)
			return -1;
	}
}

static int ws_send(struct lxss44 *ws, const char *msg)
{
	size_t len = strlen(msg);
	while (len > 0) {
		size_t n = 0;
		CURLcode rc = curl_ws_send(ws->curl, msg, len, &n, 0, CURLWS_TEXT);
		if (rc == CURLE_AGAIN) {
			if (ws_wait(ws, POLLOUT))
				return -1;
			continue;
		}
		if (rc || !n || n > len)
			return -1;
		msg += n;
		len -= n;
	}
	return 0;
}

/* One complete bounded JSON message. libcurl validates the HTTP upgrade and
 * handles WebSocket masking, ping/pong and the per-frame wire format. */
static int ws_read(struct lxss44 *ws, char *out, size_t size)
{
	size_t used = 0;
	for (;;) {
		const struct curl_ws_frame *frame;
		char buf[1024];
		size_t n = 0;
		CURLcode rc = curl_ws_recv(ws->curl, buf, sizeof(buf), &n, &frame);
		if (ws->stopped(ws->arg))
			return -1;
		if (rc == CURLE_AGAIN) {
			if (ws_wait(ws, POLLIN))
				return -1;
			continue;
		}
		if (rc || !frame || !(frame->flags & CURLWS_TEXT) || n >= size - used)
			return -1;
		memcpy(out + used, buf, n);
		used += n;
		if (!frame->bytesleft && !(frame->flags & CURLWS_CONT)) {
			out[used] = 0;
			return (int)used;
		}
	}
}

static int token_equal(const char *text, const jsmntok_t *tok, const char *literal)
{
	return tok && tok->type == JSMN_STRING && (size_t)(tok->end - tok->start) == strlen(literal) &&
	       !memcmp(text + tok->start, literal, strlen(literal));
}

/* Object keys immediately precede their values in jsmn's token stream. */
static const jsmntok_t *field(const char *text, const jsmntok_t *obj, const jsmntok_t *end, const char *key)
{
	if (!obj || obj->type != JSMN_OBJECT)
		return NULL;
	for (const jsmntok_t *p = obj + 1; end - p >= 2 && p->start < obj->end;) {
		if (token_equal(text, p, key))
			return p + 1;
		int value_end = p[1].end;
		p += 2;
		while (p < end && p->start < value_end)
			p++;
	}
	return NULL;
}

static int receive_reply(struct lxss44 *ws, int challenge, const char *id, char *path, size_t size)
{
	char text[1024];
	jsmntok_t tokens[24];
	jsmn_parser parser;
	int len = ws_read(ws, text, sizeof(text));
	if (len < 0)
		return -1;
	jsmn_init(&parser);
	int n = jsmn_parse(&parser, text, (size_t)len, tokens, sizeof(tokens) / sizeof(tokens[0]));
	if (n < 3 || tokens[0].end != len)
		return -1;
	const jsmntok_t *type = field(text, tokens, tokens + n, "type");
	const jsmntok_t *data = field(text, tokens, tokens + n, "data");
	if (challenge)
		return token_equal(text, type, "UNAUTHORIZED") && !data ? 0 : -1;
	if (!token_equal(text, type, "STREAM_ADDRESS"))
		return -1;
	const jsmntok_t *addr = field(text, data, tokens + n, "streamAddress");
	if (!addr || addr->type != JSMN_STRING)
		return -1;
	int length = addr->end - addr->start;
	const char *name = text + addr->start;
	/* Upstream issues one relative alphanumeric filename with this suffix. */
	if (length < 7 || length > 64 || memcmp(name + length - 6, ".mjpeg", 6) ||
	    strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") != (size_t)length - 6)
		return -1;
	int written = snprintf(path, size, "/%.*s?clientId=%s", length, name, id);
	return written > 0 && (size_t)written < size ? 0 : -1;
}

struct lxss44 *lxss44_authorize(const char *ip, int port, const char *pin, char *path, size_t size,
                               int (*stopped)(void *), void *arg, int *unsupported)
{
	struct lxss44 *ws = calloc(1, sizeof(*ws));
	uint8_t nonce[16], digest[32];
	char id[33], url[128], proof[65], request[128];
	struct lx_sha256 hash;
	*unsupported = 0;
	if (!ws)
		return NULL;
	ws->stopped = stopped;
	ws->arg = arg;
	ws->curl = curl_easy_init();
	if (!ws->curl || lx_random(nonce, sizeof(nonce)))
		goto fail;
	hex_string(id, nonce, sizeof(nonce));
	snprintf(url, sizeof(url), "ws://%s:%d/socket?clientId=%s", ip, port, id);
	curl_easy_setopt(ws->curl, CURLOPT_URL, url);
	curl_easy_setopt(ws->curl, CURLOPT_NOPROXY, "*");
	curl_easy_setopt(ws->curl, CURLOPT_CONNECT_ONLY, 2L);
	curl_easy_setopt(ws->curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(ws->curl, CURLOPT_TIMEOUT_MS, 4000L);
	curl_easy_setopt(ws->curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(ws->curl, CURLOPT_XFERINFOFUNCTION, progress);
	curl_easy_setopt(ws->curl, CURLOPT_XFERINFODATA, ws);
	if (curl_easy_perform(ws->curl)) {
		long status = 0;
		curl_easy_getinfo(ws->curl, CURLINFO_RESPONSE_CODE, &status);
		*unsupported = status == 404 || status == 405;
		goto fail;
	}
	if (curl_easy_getinfo(ws->curl, CURLINFO_ACTIVESOCKET, &ws->fd) ||
	    ws->fd == CURL_SOCKET_BAD || ws_send(ws, "{\"type\":\"CONNECT\"}") || receive_reply(ws, 1, id, path, size))
		goto fail;
	lx_sha256_init(&hash);
	lx_sha256_update(&hash, id, strlen(id));
	lx_sha256_update(&hash, pin, strlen(pin));
	lx_sha256_final(&hash, digest);
	hex_string(proof, digest, sizeof(digest));
	snprintf(request, sizeof(request), "{\"type\":\"PIN\",\"data\":\"%s\"}", proof);
	if (ws_send(ws, request) || receive_reply(ws, 0, id, path, size))
		goto fail;
	return ws;
fail:
	lxss44_close(ws);
	return NULL;
}

int lxss44_closed(struct lxss44 *ws)
{
	/* An established 4.4 control channel is quiet apart from ping/pong.
	 * Reconfiguration (RELOAD), rejection or closure requires fresh pairing. */
	const struct curl_ws_frame *frame;
	char buf[512];
	size_t n;
	CURLcode rc = curl_ws_recv(ws->curl, buf, sizeof(buf), &n, &frame);
	return rc != CURLE_AGAIN && (rc != CURLE_OK || !frame || !(frame->flags & CURLWS_PONG));
}

void lxss44_close(struct lxss44 *ws)
{
	if (ws) {
		if (ws->curl)
			curl_easy_cleanup(ws->curl);
		free(ws);
	}
}
