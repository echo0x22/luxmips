/* SPDX-License-Identifier: GPL-2.0-only */
/* mtp_stream.h: zero-dependency random-access USB MTP streaming reader (usbdevfs).
 *
 * Parses "mtp://<bus:dev>/<handle_hex>/<size_bytes>" and serves pread()-like byte-range reads
 * directly from an Android phone over USB using PTP GetPartialObject (0x101B) / GetPartialObject64
 * (0x95C1), backed by:
 *   - 4-URB zero-copy async bulk-IN pipelining (USBDEVFS_SUBMITURB / REAPURBNDELAY)
 *   - 4-slot x 512 KiB (2 MiB) two-lock LRU cache (hits never block on in-flight USB reads)
 *   - optional background read-ahead prefetch thread so USB I/O overlaps H.264/audio decode */
#ifndef LUX_MTP_STREAM_H
#define LUX_MTP_STREAM_H

#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MTPS_CNT_CMD   1
#define MTPS_CNT_DATA  2
#define MTPS_CNT_RESP  3

#define MTPS_OC_OpenSession        0x1002
#define MTPS_OC_CloseSession       0x1003
#define MTPS_OC_GetPartialObject   0x101B
#define MTPS_OC_GetPartialObject64 0x95C1
#define MTPS_OC_GetObjectPropValue 0x9803

#define MTPS_RC_OK                 0x2001
#define MTPS_RC_SessionAlreadyOpen 0x201E

#define MTPS_BULK_MAX   16384u
#define MTPS_URB_SIZE   16384u
#define MTPS_URB_PIPE   4
/* Block size and count of the cache. A transaction costs the phone about 9 ms whatever its size
 * (one Android phone, 2026-12-07: 400 B reads 8.2 ms each; 512 KiB blocks 11.4-12.7 MB/s; 2 MiB blocks
 * 16.9 MB/s), so a reader that needs the rate (luxplay) defines larger blocks before including
 * this file, and one that does not (music) keeps the small footprint. */
#ifndef MTPS_CACHE_SIZE
#define MTPS_CACHE_SIZE (512u * 1024u)
#endif
#ifndef MTPS_SLOTS
#define MTPS_SLOTS      4
#endif
/* The next block is requested once 1/MTPS_PREFETCH_DIV of the current one has been read. */
#ifndef MTPS_PREFETCH_DIV
#define MTPS_PREFETCH_DIV 2
#endif
#define MTPS_TIMEOUT_MS 2500u

struct mtp_slot {
	uint8_t *buf;
	uint64_t off;
	size_t len;
	size_t req_len;
	uint32_t age;
	int busy;
};

struct mtp_stream {
	int fd;
	int iface;
	int claimed;
	uint8_t ep_in, ep_out;
	uint32_t txid;
	uint32_t handle;
	uint64_t file_size;
	struct mtp_slot slots[MTPS_SLOTS];
	uint32_t tick;
	pthread_mutex_t cache_mu;
	pthread_mutex_t usb_mu;
	pthread_cond_t pf_cv;
	pthread_cond_t slot_cv;
	int sync_init;
	pthread_t pf_th;
	int pf_running;
	int pf_stop;
	int pf_pending;
	uint64_t pf_off;
};

static inline uint16_t mtps_rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t mtps_rd32(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void mtps_wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void mtps_wr32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static int mtps_bulk(struct mtp_stream *s, uint8_t ep, void *buf, size_t len)
{
	struct usbdevfs_bulktransfer bt;
	memset(&bt, 0, sizeof(bt));
	bt.ep = ep;
	bt.len = (unsigned int)len;
	bt.timeout = MTPS_TIMEOUT_MS;
	bt.data = buf;
	int r = ioctl(s->fd, USBDEVFS_BULK, &bt);
	if (r < 0 && errno == EPIPE) {
		unsigned int epu = ep;
		ioctl(s->fd, USBDEVFS_CLEAR_HALT, &epu);
		r = ioctl(s->fd, USBDEVFS_BULK, &bt);
	}
	return r;
}

static int mtps_send_cmd(struct mtp_stream *s, uint16_t code, const uint32_t *params, int np)
{
	uint8_t hdr[32];
	uint32_t len = (uint32_t)(12 + np * 4);
	s->txid++;
	mtps_wr32(hdr, len);
	mtps_wr16(hdr + 4, MTPS_CNT_CMD);
	mtps_wr16(hdr + 6, code);
	mtps_wr32(hdr + 8, s->txid);
	for (int i = 0; i < np; i++) mtps_wr32(hdr + 12 + i * 4, params[i]);
	return mtps_bulk(s, s->ep_out, hdr, len) == (int)len ? 0 : -1;
}

static int mtps_find_eps(int fd, int *iface_out, uint8_t *ep_in, uint8_t *ep_out)
{
	uint8_t buf[4096];
	ssize_t n = pread(fd, buf, sizeof(buf), 0);
	if (n <= 18) return -1;
	size_t off = buf[0];
	int cur_if = -1, match = 0;
	uint8_t ein = 0, eout = 0;
	while (off + 2 <= (size_t)n) {
		uint8_t dl = buf[off], dt = buf[off + 1];
		if (dl < 2 || off + dl > (size_t)n) break;
		if (dt == USB_DT_INTERFACE && dl >= 9) {
			if (match && ein && eout) { *iface_out = cur_if; *ep_in = ein; *ep_out = eout; return 0; }
			uint8_t c = buf[off + 5], sc = buf[off + 6], pr = buf[off + 7];
			cur_if = buf[off + 2];
			match = (c == 0x06 && sc == 0x01 && pr == 0x01) || (c == 0xFF && sc == 0xFF && pr == 0x00);
			ein = eout = 0;
		} else if (dt == USB_DT_ENDPOINT && dl >= 7 && match) {
			uint8_t addr = buf[off + 2], attr = buf[off + 3] & 3;
			if (attr == USB_ENDPOINT_XFER_BULK) {
				if (addr & 0x80) ein = addr; else eout = addr;
			}
		}
		off += dl;
	}
	if (match && ein && eout) { *iface_out = cur_if; *ep_in = ein; *ep_out = eout; return 0; }
	return -1;
}

static int mtps_read_pipelined(struct mtp_stream *s, uint8_t *dst, size_t payload, size_t len,
                               size_t *got_io, size_t *copied_io)
{
	if (payload > len || payload - *got_io < MTPS_BULK_MAX * 2)
		return 1; /* sync fallback for tiny or oversized payloads */

	struct usbdevfs_urb urbs[MTPS_URB_PIPE];
	int active[MTPS_URB_PIPE];
	memset(urbs, 0, sizeof(urbs));
	memset(active, 0, sizeof(active));

	size_t submitted = *got_io;
	int inflight = 0, err = 0;

	for (int k = 0; k < MTPS_URB_PIPE && submitted < payload; k++) {
		size_t want = payload - submitted;
		if (want > MTPS_URB_SIZE) want = MTPS_URB_SIZE;
		urbs[k].type = USBDEVFS_URB_TYPE_BULK;
		urbs[k].endpoint = s->ep_in;
		urbs[k].buffer = dst + submitted;
		urbs[k].buffer_length = (int)want;
		urbs[k].usercontext = &urbs[k];
		if (ioctl(s->fd, USBDEVFS_SUBMITURB, &urbs[k]) < 0) {
			if (inflight == 0)
				return 1;
			err = 1;
			break;
		}
		active[k] = 1;
		inflight++;
		submitted += want;
	}

	while (inflight > 0) {
		struct pollfd pf = { s->fd, POLLOUT, 0 };
		int pr;
		do { pr = poll(&pf, 1, MTPS_TIMEOUT_MS); } while (pr < 0 && errno == EINTR);
		if (pr <= 0) { err = 1; break; }

		void *rp = NULL;
		if (ioctl(s->fd, USBDEVFS_REAPURBNDELAY, &rp) < 0) {
			if (errno == EAGAIN || errno == EINTR) continue;
			err = 1;
			break;
		}
		int idx = -1;
		for (int k = 0; k < MTPS_URB_PIPE; k++)
			if (rp == &urbs[k]) { idx = k; break; }
		if (idx < 0) continue;
		active[idx] = 0;
		inflight--;

		if (urbs[idx].status != 0 || urbs[idx].actual_length <= 0) {
			err = 1;
			break;
		}
		*got_io += (size_t)urbs[idx].actual_length;
		*copied_io += (size_t)urbs[idx].actual_length;

		if (urbs[idx].actual_length < urbs[idx].buffer_length)
			break; /* short packet terminates transfer */

		if (!err && submitted < payload) {
			size_t want = payload - submitted;
			if (want > MTPS_URB_SIZE) want = MTPS_URB_SIZE;
			memset(&urbs[idx], 0, sizeof(urbs[idx]));
			urbs[idx].type = USBDEVFS_URB_TYPE_BULK;
			urbs[idx].endpoint = s->ep_in;
			urbs[idx].buffer = dst + submitted;
			urbs[idx].buffer_length = (int)want;
			urbs[idx].usercontext = &urbs[idx];
			if (ioctl(s->fd, USBDEVFS_SUBMITURB, &urbs[idx]) < 0) {
				err = 1;
				break;
			}
			active[idx] = 1;
			inflight++;
			submitted += want;
		}
	}

	if (inflight > 0) {
		for (int k = 0; k < MTPS_URB_PIPE; k++)
			if (active[k]) ioctl(s->fd, USBDEVFS_DISCARDURB, &urbs[k]);
		while (inflight > 0) {
			void *rp = NULL;
			if (ioctl(s->fd, USBDEVFS_REAPURB, &rp) < 0) {
				if (errno == EINTR) continue;
				break;
			}
			for (int k = 0; k < MTPS_URB_PIPE; k++)
				if (rp == &urbs[k] && active[k]) { active[k] = 0; inflight--; break; }
		}
	}
	return err ? -1 : 0;
}

static ssize_t mtps_fetch_range(struct mtp_stream *s, uint64_t off, uint8_t *dst, uint32_t len)
{
	if (off >= s->file_size || len == 0) return 0;
	if (len > s->file_size - off) len = (uint32_t)(s->file_size - off);

	int rc_send;
	if (off >= 0x7FFFFFFFULL) {
		uint32_t p[4] = { s->handle, (uint32_t)off, (uint32_t)(off >> 32), len };
		rc_send = mtps_send_cmd(s, MTPS_OC_GetPartialObject64, p, 4);
	} else {
		uint32_t p[3] = { s->handle, (uint32_t)off, len };
		rc_send = mtps_send_cmd(s, MTPS_OC_GetPartialObject, p, 3);
	}
	if (rc_send < 0) return -1;

	uint8_t chunk[MTPS_BULK_MAX];
	int r = mtps_bulk(s, s->ep_in, chunk, sizeof(chunk));
	if (r < 12) return -1;
	uint32_t clen = mtps_rd32(chunk);
	uint16_t ctype = mtps_rd16(chunk + 4);
	if (ctype == MTPS_CNT_RESP)
		return mtps_rd16(chunk + 6) == MTPS_RC_OK ? 0 : -1;
	if (ctype != MTPS_CNT_DATA || clen < 12) return -1;

	uint32_t payload = clen - 12;
	size_t got = (size_t)(r - 12);
	if (got > payload) got = payload;
	size_t copied = got < len ? got : len;
	if (copied) memcpy(dst, chunk + 12, copied);

	if (got < payload) {
		static int sync_mode = -1;
		if (sync_mode < 0) sync_mode = (getenv("MTPS_SYNC") && atoi(getenv("MTPS_SYNC"))) ? 1 : 0;
		int prc = sync_mode ? 1 : mtps_read_pipelined(s, dst, payload, len, &got, &copied);
		if (prc < 0) return -1;
		while (got < payload) {
			size_t want = payload - got;
			if (want > MTPS_BULK_MAX) want = MTPS_BULK_MAX;
			int nr = mtps_bulk(s, s->ep_in, chunk, want);
			if (nr <= 0) return -1;
			if (copied < len) {
				size_t cp = (size_t)nr;
				if (copied + cp > len) cp = len - copied;
				memcpy(dst + copied, chunk, cp);
				copied += cp;
			}
			got += (size_t)nr;
		}
	}

	for (int tries = 0; tries < 2; tries++) {
		r = mtps_bulk(s, s->ep_in, chunk, sizeof(chunk));
		if (r == 0) continue;
		break;
	}
	if (r < 12 || mtps_rd16(chunk + 4) != MTPS_CNT_RESP || mtps_rd16(chunk + 6) != MTPS_RC_OK)
		return -1;
	return (ssize_t)copied;
}

static int mtps_covered(const struct mtp_stream *s, uint64_t off)
{
	for (int i = 0; i < MTPS_SLOTS; i++) {
		if (s->slots[i].busy) {
			if (off >= s->slots[i].off && off < s->slots[i].off + s->slots[i].req_len)
				return 1;
		} else if (s->slots[i].len > 0) {
			if (off >= s->slots[i].off && off < s->slots[i].off + s->slots[i].len)
				return 1;
		}
	}
	return 0;
}

static void *mtps_prefetch_main(void *arg)
{
	struct mtp_stream *s = (struct mtp_stream *)arg;
	pthread_mutex_lock(&s->cache_mu);
	while (!s->pf_stop) {
		while (!s->pf_pending && !s->pf_stop)
			pthread_cond_wait(&s->pf_cv, &s->cache_mu);
		if (s->pf_stop) break;
		uint64_t poff = s->pf_off;
		s->pf_pending = 0;
		if (poff >= s->file_size || mtps_covered(s, poff))
			continue;

		/* Pick LRU non-busy slot, never evicting the single most-recently-used slot */
		int vic = -1, mru = -1;
		for (int i = 0; i < MTPS_SLOTS; i++)
			if (mru < 0 || s->slots[i].age > s->slots[mru].age)
				mru = i;
		for (int i = 0; i < MTPS_SLOTS; i++) {
			if (s->slots[i].busy || i == mru) continue;
			if (vic < 0 || s->slots[i].len == 0 || s->slots[i].age < s->slots[vic].age)
				vic = i;
		}
		if (vic < 0) continue;

		size_t rlen = MTPS_CACHE_SIZE;
		if (rlen > s->file_size - poff) rlen = (size_t)(s->file_size - poff);
		s->slots[vic].off = poff;
		s->slots[vic].len = 0;
		s->slots[vic].req_len = rlen;
		s->slots[vic].busy = 1;
		uint8_t *buf = s->slots[vic].buf;
		pthread_mutex_unlock(&s->cache_mu);

		pthread_mutex_lock(&s->usb_mu);
		ssize_t got = s->pf_stop ? 0 : mtps_fetch_range(s, poff, buf, (uint32_t)rlen);
		pthread_mutex_unlock(&s->usb_mu);

		pthread_mutex_lock(&s->cache_mu);
		s->slots[vic].busy = 0;
		s->slots[vic].len = got > 0 ? (size_t)got : 0;
		s->slots[vic].age = s->tick; /* fresh enough to survive, not newer than active slot */
		pthread_cond_broadcast(&s->slot_cv);
	}
	pthread_mutex_unlock(&s->cache_mu);
	return NULL;
}

static void mtp_stream_enable_prefetch(struct mtp_stream *s)
{
	if (!s || !s->sync_init || s->pf_running) return;
	s->pf_stop = 0;
	s->pf_pending = 0;
	if (pthread_create(&s->pf_th, NULL, mtps_prefetch_main, s) == 0)
		s->pf_running = 1;
}

static void mtp_stream_close(struct mtp_stream *s)
{
	if (!s) return;
	if (s->pf_running) {
		pthread_mutex_lock(&s->cache_mu);
		s->pf_stop = 1;
		pthread_cond_broadcast(&s->pf_cv);
		pthread_mutex_unlock(&s->cache_mu);
		pthread_join(s->pf_th, NULL);
		s->pf_running = 0;
	}
	if (s->fd >= 0) {
		if (s->sync_init) pthread_mutex_lock(&s->usb_mu);
		uint8_t resp[64];
		if (mtps_send_cmd(s, MTPS_OC_CloseSession, NULL, 0) == 0)
			mtps_bulk(s, s->ep_in, resp, sizeof(resp));
		if (s->claimed) {
			unsigned int iface = (unsigned int)s->iface;
			ioctl(s->fd, USBDEVFS_RELEASEINTERFACE, &iface);
		}
		close(s->fd);
		s->fd = -1;
		if (s->sync_init) pthread_mutex_unlock(&s->usb_mu);
	}
	for (int i = 0; i < MTPS_SLOTS; i++) {
		free(s->slots[i].buf);
		s->slots[i].buf = NULL;
		s->slots[i].len = 0;
	}
	if (s->sync_init) {
		pthread_cond_destroy(&s->slot_cv);
		pthread_cond_destroy(&s->pf_cv);
		pthread_mutex_destroy(&s->usb_mu);
		pthread_mutex_destroy(&s->cache_mu);
		s->sync_init = 0;
	}
}

static int mtp_stream_open(struct mtp_stream *s, const char *uri)
{
	memset(s, 0, sizeof(*s));
	s->fd = -1;
	if (!uri || strncmp(uri, "mtp://", 6) != 0) return -1;
	int bus = 0, dev = 0;
	unsigned int handle = 0;
	unsigned long long sz = 0;
	if (sscanf(uri + 6, "%d:%d/%x/%llu", &bus, &dev, &handle, &sz) != 4 || sz == 0)
		return -1;

	char path[64];
	snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", bus, dev);
	s->fd = open(path, O_RDWR | O_CLOEXEC);
	if (s->fd < 0) return -1;
	if (mtps_find_eps(s->fd, &s->iface, &s->ep_in, &s->ep_out) < 0) {
		close(s->fd); s->fd = -1; return -1;
	}
	struct usbdevfs_disconnect_claim dc;
	memset(&dc, 0, sizeof(dc));
	dc.interface = (unsigned int)s->iface;
	dc.flags = USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER;
	snprintf(dc.driver, sizeof(dc.driver), "usbfs");
	if (ioctl(s->fd, USBDEVFS_DISCONNECT_CLAIM, &dc) < 0) {
		unsigned int iface = (unsigned int)s->iface;
		if (ioctl(s->fd, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
			close(s->fd); s->fd = -1; return -1;
		}
	}
	s->claimed = 1;

	uint32_t sid = 1;
	uint8_t resp[64];
	int opened = 0;
	for (int attempt = 0; attempt < 3; attempt++) {
		if (attempt > 0) {
			unsigned int ein = s->ep_in, eout = s->ep_out;
			ioctl(s->fd, USBDEVFS_CLEAR_HALT, &ein);
			ioctl(s->fd, USBDEVFS_CLEAR_HALT, &eout);
			usleep(50000);
		}
		if (mtps_send_cmd(s, MTPS_OC_OpenSession, &sid, 1) < 0) continue;
		int r = mtps_bulk(s, s->ep_in, resp, sizeof(resp));
		if (r >= 12 && mtps_rd16(resp + 4) == MTPS_CNT_RESP) {
			uint16_t rc = mtps_rd16(resp + 6);
			if (rc == MTPS_RC_OK || rc == MTPS_RC_SessionAlreadyOpen) {
				opened = 1;
				break;
			}
		}
	}
	if (!opened) { mtp_stream_close(s); return -1; }

	for (int i = 0; i < MTPS_SLOTS; i++) {
		s->slots[i].buf = malloc(MTPS_CACHE_SIZE);
		if (!s->slots[i].buf) { mtp_stream_close(s); return -1; }
	}
	s->handle = handle;
	s->file_size = (uint64_t)sz;
	if (s->file_size == 0xFFFFFFFFULL) {
		uint32_t p[2] = { handle, 0xDC04u };
		uint8_t dbuf[64];
		if (mtps_send_cmd(s, MTPS_OC_GetObjectPropValue, p, 2) == 0) {
			int dr = mtps_bulk(s, s->ep_in, dbuf, sizeof(dbuf));
			if (dr >= 20 && mtps_rd16(dbuf + 4) == MTPS_CNT_DATA) {
				uint64_t sz64 = (uint64_t)mtps_rd32(dbuf + 12) | ((uint64_t)mtps_rd32(dbuf + 16) << 32);
				if (sz64 > 0xFFFFFFFFULL) s->file_size = sz64;
				mtps_bulk(s, s->ep_in, dbuf, sizeof(dbuf));
			}
		}
	}
	pthread_mutex_init(&s->cache_mu, NULL);
	pthread_mutex_init(&s->usb_mu, NULL);
	pthread_cond_init(&s->pf_cv, NULL);
	pthread_cond_init(&s->slot_cv, NULL);
	s->sync_init = 1;
	return 0;
}

static void mtps_maybe_prefetch(struct mtp_stream *s, uint64_t next_off)
{
	if (!s->pf_running || next_off >= s->file_size || mtps_covered(s, next_off))
		return;
	s->pf_off = next_off;
	s->pf_pending = 1;
	pthread_cond_signal(&s->pf_cv);
}

static ssize_t mtp_stream_pread_ex(struct mtp_stream *s, void *buf, size_t len, uint64_t off,
                                   size_t fill_size, int allow_prefetch)
{
	if (!s || s->fd < 0 || off >= s->file_size) return 0;
	if (len > s->file_size - off) len = (size_t)(s->file_size - off);
	if (len == 0) return 0;
	if (fill_size == 0 || fill_size > MTPS_CACHE_SIZE) fill_size = MTPS_CACHE_SIZE;

	pthread_mutex_lock(&s->cache_mu);
	uint8_t *out = (uint8_t *)buf;
	size_t total = 0;

	while (total < len) {
		uint64_t cur = off + total;
		size_t rem = len - total;

		/* 1. Search ready cache slots */
		int hit = -1, inflight = -1;
		for (int i = 0; i < MTPS_SLOTS; i++) {
			if (!s->slots[i].busy && s->slots[i].len > 0 &&
			    cur >= s->slots[i].off && cur < s->slots[i].off + s->slots[i].len) {
				hit = i;
				break;
			}
			if (s->slots[i].busy && cur >= s->slots[i].off &&
			    cur < s->slots[i].off + s->slots[i].req_len) {
				inflight = i;
			}
		}
		if (hit >= 0) {
			s->slots[hit].age = ++s->tick;
			size_t avail = (size_t)(s->slots[hit].off + s->slots[hit].len - cur);
			size_t take = rem < avail ? rem : avail;
			memcpy(out + total, s->slots[hit].buf + (size_t)(cur - s->slots[hit].off), take);
			total += take;
			if (allow_prefetch && (cur + take - s->slots[hit].off) >= s->slots[hit].len / MTPS_PREFETCH_DIV)
				mtps_maybe_prefetch(s, s->slots[hit].off + s->slots[hit].len);
			continue;
		}
		if (inflight >= 0) {
			pthread_cond_wait(&s->slot_cv, &s->cache_mu);
			continue;
		}

		/* 2. Oversized read (> fill_size): bypass cache directly */
		if (rem > fill_size) {
			uint32_t req = rem > 1048576u ? 1048576u : (uint32_t)rem;
			pthread_mutex_unlock(&s->cache_mu);
			pthread_mutex_lock(&s->usb_mu);
			ssize_t got = mtps_fetch_range(s, cur, out + total, req);
			pthread_mutex_unlock(&s->usb_mu);
			pthread_mutex_lock(&s->cache_mu);
			if (got <= 0) {
				pthread_mutex_unlock(&s->cache_mu);
				return total > 0 ? (ssize_t)total : -1;
			}
			total += (size_t)got;
			if (allow_prefetch) mtps_maybe_prefetch(s, cur + (uint64_t)got);
			continue;
		}

		/* 3. Evict LRU non-busy slot and refill fill_size (64 KiB for audio chunks, 512 KiB for video) */
		int vic = -1;
		for (int i = 0; i < MTPS_SLOTS; i++) {
			if (s->slots[i].busy) continue;
			if (vic < 0 || s->slots[i].len == 0 || s->slots[i].age < s->slots[vic].age)
				vic = i;
		}
		if (vic < 0) {
			pthread_cond_wait(&s->slot_cv, &s->cache_mu);
			continue;
		}
		size_t rlen = fill_size;
		if (rlen > s->file_size - cur) rlen = (size_t)(s->file_size - cur);
		s->slots[vic].off = cur;
		s->slots[vic].len = 0;
		s->slots[vic].req_len = rlen;
		s->slots[vic].busy = 1;
		s->slots[vic].age = ++s->tick;
		uint8_t *sbuf = s->slots[vic].buf;
		pthread_mutex_unlock(&s->cache_mu);

		pthread_mutex_lock(&s->usb_mu);
		ssize_t got = mtps_fetch_range(s, cur, sbuf, (uint32_t)rlen);
		pthread_mutex_unlock(&s->usb_mu);

		pthread_mutex_lock(&s->cache_mu);
		s->slots[vic].busy = 0;
		s->slots[vic].len = got > 0 ? (size_t)got : 0;
		s->slots[vic].age = ++s->tick;
		pthread_cond_broadcast(&s->slot_cv);
		if (got <= 0) {
			pthread_mutex_unlock(&s->cache_mu);
			return total > 0 ? (ssize_t)total : -1;
		}
		if (allow_prefetch) mtps_maybe_prefetch(s, cur + (uint64_t)got);
	}

	pthread_mutex_unlock(&s->cache_mu);
	return (ssize_t)total;
}

static ssize_t mtp_stream_pread(struct mtp_stream *s, void *buf, size_t len, uint64_t off)
{
	return mtp_stream_pread_ex(s, buf, len, off, MTPS_CACHE_SIZE, 1);
}

#endif
