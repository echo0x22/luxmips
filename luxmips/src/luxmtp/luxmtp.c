/* SPDX-License-Identifier: GPL-2.0-only */
/* luxmtp: lightweight zero-dependency Android USB MTP/PTP client for LuxMIPS.
 *
 * Talks directly to Linux usbdevfs (/dev/bus/usb/BBB/DDD) via USBDEVFS_BULK so
 * it needs no libusb, libmtp, FUSE or GLib (~35 KB static MIPS binary, <256 KB RAM).
 *
 * Commands:
 *   luxmtp list
 *       <bus:dev>\t<name>\t<storage_hex>\t<storage_label>\t<max_bytes>\t<free_bytes>
 *       (prints storage_hex=0, label=locked if the phone is connected in charging/locked mode)
 *   luxmtp ls <bus:dev> <storage_hex> <parent_hex>
 *       <handle_hex>\t<D|F>\t<size>\t<mtime>\t<name>
 *       (parent_hex=ffffffff lists the storage root)
 *   luxmtp get <bus:dev> <handle_hex> <dest_path>
 *       downloads the object to <dest_path> (atomic write via .part -> rename)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/ch9.h>
#include <linux/usbdevice_fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* PTP / MTP container types */
#define PTP_CNT_CMD   1
#define PTP_CNT_DATA  2
#define PTP_CNT_RESP  3

/* PTP / MTP opcodes */
#define PTP_OC_OpenSession       0x1002
#define PTP_OC_CloseSession      0x1003
#define PTP_OC_GetStorageIDs     0x1004
#define PTP_OC_GetStorageInfo    0x1005
#define PTP_OC_GetObjectHandles  0x1007
#define PTP_OC_GetObjectInfo     0x1008
#define PTP_OC_GetObject         0x1009
#define PTP_OC_GetThumb          0x100A
#define MTP_OC_GetObjectPropList 0x9805

/* MTP object property codes */
#define MTP_PROP_StorageID     0xDC01
#define MTP_PROP_ObjectFormat  0xDC02
#define MTP_PROP_ObjectSize    0xDC04
#define MTP_PROP_FileName      0xDC07
#define MTP_PROP_DateCreated   0xDC08
#define MTP_PROP_DateModified  0xDC09
#define MTP_PROP_ParentObject  0xDC0B

/* PTP / MTP response codes */
#define PTP_RC_OK                 0x2001
#define PTP_RC_SessionAlreadyOpen 0x201E

/* MTP object formats */
#define PTP_OF_Association 0x3001 /* folder */

#define BULK_CHUNK 16384 /* Linux usbdevfs USBDEVFS_BULK max buffer size */
#define IO_TIMEOUT_MS 2000

struct mtp_dev {
	int bus, dev;
	int fd;
	int iface;
	int claimed;
	uint8_t ep_in, ep_out;
	uint16_t maxpkt_in, maxpkt_out;
	uint32_t txid;
	char name[128];
};

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static int read_sysfs_str(const char *dir, const char *file, char *out, size_t cap)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", dir, file);
	FILE *f = fopen(path, "r");
	if (!f) { out[0] = 0; return -1; }
	if (!fgets(out, (int)cap, f)) out[0] = 0;
	fclose(f);
	size_t n = strlen(out);
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
		out[--n] = 0;
	return 0;
}

/* Decode a PTP UTF-16LE length-prefixed string into UTF-8. Returns bytes consumed. */
static size_t ptp_str(const uint8_t *buf, size_t len, char *out, size_t cap)
{
	if (!len) { if (cap) out[0] = 0; return 0; }
	unsigned nchars = buf[0];
	size_t need = 1 + (size_t)nchars * 2;
	if (need > len) need = len;
	size_t oi = 0;
	for (unsigned i = 0; i < nchars && 1 + (size_t)i * 2 + 1 < need; i++) {
		uint32_t cp = rd16(buf + 1 + (size_t)i * 2);
		if (cp == 0) break;
		if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < nchars && 1 + (size_t)(i + 1) * 2 + 1 < need) {
			uint32_t lo = rd16(buf + 1 + (size_t)(i + 1) * 2);
			if (lo >= 0xDC00 && lo <= 0xDFFF) {
				cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
				i++;
			}
		}
		if (cp == '\t' || cp == '\n' || cp == '\r') cp = ' ';
		if (cp < 0x80) {
			if (oi + 1 < cap) out[oi++] = (char)cp;
		} else if (cp < 0x800) {
			if (oi + 2 < cap) {
				out[oi++] = (char)(0xC0 | (cp >> 6));
				out[oi++] = (char)(0x80 | (cp & 0x3F));
			}
		} else if (cp < 0x10000) {
			if (oi + 3 < cap) {
				out[oi++] = (char)(0xE0 | (cp >> 12));
				out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
				out[oi++] = (char)(0x80 | (cp & 0x3F));
			}
		} else {
			if (oi + 4 < cap) {
				out[oi++] = (char)(0xF0 | (cp >> 18));
				out[oi++] = (char)(0x80 | ((cp >> 12) & 0x3F));
				out[oi++] = (char)(0x80 | ((cp >> 6) & 0x3F));
				out[oi++] = (char)(0x80 | (cp & 0x3F));
			}
		}
	}
	if (cap) out[oi] = 0;
	return 1 + (size_t)nchars * 2;
}

/* Parse PTP timestamp "YYYYMMDDTHHMMSS..." into unix seconds (0 on failure). */
static long ptp_time(const char *s)
{
	if (!s || strlen(s) < 15 || s[8] != 'T') return 0;
	struct tm tm;
	memset(&tm, 0, sizeof(tm));
	if (sscanf(s, "%4d%2d%2dT%2d%2d%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
	           &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
		return 0;
	tm.tm_year -= 1900;
	tm.tm_mon -= 1;
	return (long)timegm(&tm);
}

/* Parse usbdevfs raw descriptors to find the MTP/PTP interface and its Bulk IN/OUT endpoints. */
static int find_mtp_endpoints(int fd, int *iface_out, uint8_t *ep_in, uint8_t *ep_out,
                              uint16_t *mp_in, uint16_t *mp_out)
{
	uint8_t buf[4096];
	ssize_t n = pread(fd, buf, sizeof(buf), 0);
	if (n <= 18) return -1;

	/* Skip device descriptor (18 bytes) and scan configuration descriptors. */
	size_t off = buf[0];
	int cur_iface = -1, cur_match = 0;
	uint8_t ein = 0, eout = 0;
	uint16_t minp = 512, moutp = 512;

	while (off + 2 <= (size_t)n) {
		uint8_t dlen = buf[off];
		uint8_t dtype = buf[off + 1];
		if (dlen < 2 || off + dlen > (size_t)n) break;

		if (dtype == USB_DT_INTERFACE && dlen >= 9) {
			if (cur_match && ein && eout) {
				*iface_out = cur_iface;
				*ep_in = ein; *ep_out = eout;
				*mp_in = minp; *mp_out = moutp;
				return 0;
			}
			uint8_t cls = buf[off + 5], sub = buf[off + 6], proto = buf[off + 7];
			cur_iface = buf[off + 2];
			/* Standard Still Image / PTP / MTP: 06/01/01; Android vendor MTP: ff/ff/00 */
			cur_match = (cls == 0x06 && sub == 0x01 && proto == 0x01) ||
			            (cls == 0xFF && sub == 0xFF && proto == 0x00);
			ein = eout = 0;
		} else if (dtype == USB_DT_ENDPOINT && dlen >= 7 && cur_match) {
			uint8_t addr = buf[off + 2];
			uint8_t attr = buf[off + 3] & 0x03;
			uint16_t mp = rd16(buf + off + 4) & 0x07FF;
			if (attr == USB_ENDPOINT_XFER_BULK) {
				if (addr & 0x80) { ein = addr; minp = mp ? mp : 512; }
				else { eout = addr; moutp = mp ? mp : 512; }
			}
		}
		off += dlen;
	}
	if (cur_match && ein && eout) {
		*iface_out = cur_iface;
		*ep_in = ein; *ep_out = eout;
		*mp_in = minp; *mp_out = moutp;
		return 0;
	}
	return -1;
}

static int mtp_open(struct mtp_dev *d, int bus, int dev)
{
	char path[64];
	memset(d, 0, sizeof(*d));
	d->bus = bus; d->dev = dev; d->fd = -1;
	snprintf(path, sizeof(path), "/dev/bus/usb/%03d/%03d", bus, dev);
	d->fd = open(path, O_RDWR | O_CLOEXEC);
	if (d->fd < 0) return -1;
	if (find_mtp_endpoints(d->fd, &d->iface, &d->ep_in, &d->ep_out, &d->maxpkt_in, &d->maxpkt_out) < 0) {
		close(d->fd);
		d->fd = -1;
		return -2; /* connected (e.g. ADB/charging only), MTP interface not exposed yet */
	}
	struct usbdevfs_disconnect_claim dc;
	memset(&dc, 0, sizeof(dc));
	dc.interface = (unsigned int)d->iface;
	dc.flags = USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER;
	snprintf(dc.driver, sizeof(dc.driver), "usbfs");
	if (ioctl(d->fd, USBDEVFS_DISCONNECT_CLAIM, &dc) < 0) {
		unsigned int iface = (unsigned int)d->iface;
		if (ioctl(d->fd, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
			close(d->fd);
			d->fd = -1;
			return -1;
		}
	}
	d->claimed = 1;
	return 0;
}

static void mtp_close(struct mtp_dev *d)
{
	if (d->fd >= 0) {
		if (d->claimed) {
			unsigned int iface = (unsigned int)d->iface;
			ioctl(d->fd, USBDEVFS_RELEASEINTERFACE, &iface);
		}
		close(d->fd);
		d->fd = -1;
	}
}

static int bulk_xfer(struct mtp_dev *d, uint8_t ep, void *data, size_t len, unsigned timeout_ms)
{
	struct usbdevfs_bulktransfer bt;
	memset(&bt, 0, sizeof(bt));
	bt.ep = ep;
	bt.len = (unsigned int)len;
	bt.timeout = timeout_ms;
	bt.data = data;
	int r = ioctl(d->fd, USBDEVFS_BULK, &bt);
	if (r < 0 && errno == EPIPE) {
		unsigned int epu = ep;
		ioctl(d->fd, USBDEVFS_CLEAR_HALT, &epu);
		r = ioctl(d->fd, USBDEVFS_BULK, &bt);
	}
	return r;
}

/* Send a PTP command container. */
static int ptp_send_cmd(struct mtp_dev *d, uint16_t code, const uint32_t *params, int nparams)
{
	uint8_t hdr[32];
	uint32_t len = (uint32_t)(12 + nparams * 4);
	d->txid++;
	wr32(hdr, len);
	wr16(hdr + 4, PTP_CNT_CMD);
	wr16(hdr + 6, code);
	wr32(hdr + 8, d->txid);
	for (int i = 0; i < nparams; i++)
		wr32(hdr + 12 + i * 4, params[i]);
	int r = bulk_xfer(d, d->ep_out, hdr, len, IO_TIMEOUT_MS);
	return r == (int)len ? 0 : -1;
}

/* Execute a PTP command with optional small IN data payload (allocated into *data_out). */
static int ptp_trans(struct mtp_dev *d, uint16_t code, const uint32_t *params, int nparams,
                     uint8_t **data_out, size_t *data_len, uint16_t *rc_out)
{
	if (data_out) *data_out = NULL;
	if (data_len) *data_len = 0;
	if (rc_out) *rc_out = 0;

	if (ptp_send_cmd(d, code, params, nparams) < 0)
		return -1;

	uint8_t chunk[BULK_CHUNK];
	int r = bulk_xfer(d, d->ep_in, chunk, sizeof(chunk), IO_TIMEOUT_MS);
	if (r < 12) return -1;

	uint32_t clen = rd32(chunk);
	uint16_t ctype = rd16(chunk + 4);
	uint16_t ccode = rd16(chunk + 6);

	if (ctype == PTP_CNT_DATA) {
		if (clen < 12 || clen > 16u * 1024u * 1024u) return -1;
		size_t payload_total = clen - 12;
		uint8_t *buf = malloc(payload_total ? payload_total : 1);
		if (!buf) return -1;
		size_t got = (size_t)(r - 12);
		if (got > payload_total) got = payload_total;
		if (got) memcpy(buf, chunk + 12, got);

		int last_r = r;
		while (got < payload_total) {
			size_t want = payload_total - got;
			if (want > BULK_CHUNK) want = BULK_CHUNK;
			int nr = bulk_xfer(d, d->ep_in, buf + got, want, IO_TIMEOUT_MS);
			if (nr <= 0) { free(buf); return -1; }
			got += (size_t)nr;
			last_r = nr;
		}
		/* Consume ZLP if total container length was an exact multiple of maxpacket and short read didn't happen. */
		if ((clen % d->maxpkt_in) == 0 && (size_t)last_r == (size_t)d->maxpkt_in && got == payload_total) {
			/* Next read might be ZLP or the response container itself. */
		}

		/* Read response container (skipping optional 0-byte ZLP). */
		for (int tries = 0; tries < 2; tries++) {
			r = bulk_xfer(d, d->ep_in, chunk, sizeof(chunk), IO_TIMEOUT_MS);
			if (r == 0) continue;
			break;
		}
		if (r < 12 || rd16(chunk + 4) != PTP_CNT_RESP) {
			free(buf);
			return -1;
		}
		ccode = rd16(chunk + 6);
		if (data_out) *data_out = buf; else free(buf);
		if (data_len) *data_len = payload_total;
	} else if (ctype != PTP_CNT_RESP) {
		return -1;
	}

	if (rc_out) *rc_out = ccode;
	return 0;
}

/* Stream a binary object (GetObject or GetThumb) directly to an fd without RAM buffering. */
static int ptp_stream_object_to_fd(struct mtp_dev *d, uint16_t opcode, uint32_t handle, int outfd)
{
	uint32_t p[1] = { handle };
	if (ptp_send_cmd(d, opcode, p, 1) < 0)
		return -1;

	uint8_t chunk[BULK_CHUNK];
	int r = bulk_xfer(d, d->ep_in, chunk, sizeof(chunk), 15000);
	if (r < 12) return -1;

	uint32_t clen = rd32(chunk);
	uint16_t ctype = rd16(chunk + 4);
	if (ctype == PTP_CNT_RESP)
		return rd16(chunk + 6) == PTP_RC_OK ? 0 : -1;
	if (ctype != PTP_CNT_DATA)
		return -1;

	/* clen == 0xFFFFFFFF means >4 GiB streaming until short packet. */
	int unknown_len = (clen == 0xFFFFFFFFu);
	uint64_t remaining = unknown_len ? UINT64_MAX : (uint64_t)(clen - 12);

	size_t first = (size_t)(r - 12);
	if (!unknown_len && first > remaining) first = (size_t)remaining;
	if (first > 0) {
		if (write(outfd, chunk + 12, first) != (ssize_t)first) return -1;
		if (!unknown_len) remaining -= first;
	}

	int last_r = r;
	while (unknown_len ? (last_r == BULK_CHUNK || (last_r > 0 && (last_r % d->maxpkt_in) == 0)) : (remaining > 0)) {
		size_t want = BULK_CHUNK;
		if (!unknown_len && remaining < want) want = (size_t)remaining;
		int nr = bulk_xfer(d, d->ep_in, chunk, want, 15000);
		if (nr < 0) return -1;
		last_r = nr;
		if (nr == 0) break;
		size_t wr = (size_t)nr;
		if (!unknown_len && wr > remaining) wr = (size_t)remaining;
		if (write(outfd, chunk, wr) != (ssize_t)wr) return -1;
		if (!unknown_len) remaining -= wr;
	}

	/* Read trailing response container (tolerating an optional ZLP). */
	for (int tries = 0; tries < 2; tries++) {
		r = bulk_xfer(d, d->ep_in, chunk, sizeof(chunk), 10000);
		if (r == 0) continue;
		break;
	}
	if (r < 12 || rd16(chunk + 4) != PTP_CNT_RESP) return -1;
	return rd16(chunk + 6) == PTP_RC_OK ? 0 : -1;
}

static int mtp_open_session(struct mtp_dev *d)
{
	uint32_t sid = 1;
	uint16_t rc = 0;
	if (ptp_trans(d, PTP_OC_OpenSession, &sid, 1, NULL, NULL, &rc) < 0)
		return -1;
	if (rc == PTP_RC_OK || rc == PTP_RC_SessionAlreadyOpen)
		return 0;
	return -1;
}

static void mtp_close_session(struct mtp_dev *d)
{
	uint16_t rc = 0;
	ptp_trans(d, PTP_OC_CloseSession, NULL, 0, NULL, NULL, &rc);
}

static int is_mtp_sysfs_device(const char *devdir)
{
	DIR *d = opendir(devdir);
	if (!d) return 0;
	struct dirent *de;
	int found = 0;
	while ((de = readdir(d))) {
		if (!strchr(de->d_name, ':')) continue;
		char ifdir[512], cls[16], sub[16], proto[16], istr[64];
		snprintf(ifdir, sizeof(ifdir), "%s/%s", devdir, de->d_name);
		read_sysfs_str(ifdir, "bInterfaceClass", cls, sizeof(cls));
		read_sysfs_str(ifdir, "bInterfaceSubClass", sub, sizeof(sub));
		read_sysfs_str(ifdir, "bInterfaceProtocol", proto, sizeof(proto));
		read_sysfs_str(ifdir, "interface", istr, sizeof(istr));
		if ((!strcmp(cls, "06") && !strcmp(sub, "01") && !strcmp(proto, "01")) ||
		    (!strcmp(cls, "ff") && !strcmp(sub, "ff") && !strcmp(proto, "00")) ||
		    (!strcmp(cls, "ff") && !strcmp(sub, "42") && !strcmp(proto, "01")) ||
		    strstr(istr, "MTP")) {
			found = 1;
			break;
		}
	}
	closedir(d);
	return found;
}

static int cmd_list(void)
{
	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) return 0;
	struct dirent *de;
	while ((de = readdir(d))) {
		if (de->d_name[0] == '.' || strchr(de->d_name, ':') || !strncmp(de->d_name, "usb", 3))
			continue;
		char devdir[512], sbus[16], sdev[16], mfr[64], prod[64];
		snprintf(devdir, sizeof(devdir), "/sys/bus/usb/devices/%s", de->d_name);
		if (!is_mtp_sysfs_device(devdir)) continue;
		if (read_sysfs_str(devdir, "busnum", sbus, sizeof(sbus)) < 0 ||
		    read_sysfs_str(devdir, "devnum", sdev, sizeof(sdev)) < 0)
			continue;
		read_sysfs_str(devdir, "manufacturer", mfr, sizeof(mfr));
		read_sysfs_str(devdir, "product", prod, sizeof(prod));
		int bus = atoi(sbus), dev = atoi(sdev);
		char name[128];
		if (prod[0]) snprintf(name, sizeof(name), "%s", prod);
		else if (mfr[0]) snprintf(name, sizeof(name), "%s Phone", mfr);
		else snprintf(name, sizeof(name), "USB Phone (%d:%d)", bus, dev);

		struct mtp_dev md;
		int or = mtp_open(&md, bus, dev);
		if (or < 0) {
			printf("%d:%d\t%s\t0\t%s\t0\t0\n", bus, dev, name, or == -2 ? "locked" : "busy");
			continue;
		}
		if (mtp_open_session(&md) < 0) {
			printf("%d:%d\t%s\t0\tlocked\t0\t0\n", bus, dev, name);
			mtp_close(&md);
			continue;
		}
		uint8_t *ids = NULL;
		size_t idlen = 0;
		uint16_t rc = 0;
		int printed = 0;
		if (ptp_trans(&md, PTP_OC_GetStorageIDs, NULL, 0, &ids, &idlen, &rc) == 0 &&
		    rc == PTP_RC_OK && idlen >= 4) {
			uint32_t cnt = rd32(ids);
			for (uint32_t i = 0; i < cnt && 4 + (size_t)(i + 1) * 4 <= idlen; i++) {
				uint32_t sid = rd32(ids + 4 + (size_t)i * 4);
				uint8_t *si = NULL;
				size_t silen = 0;
				uint64_t maxb = 0, freeb = 0;
				char label[96] = "Internal storage";
				if (ptp_trans(&md, PTP_OC_GetStorageInfo, &sid, 1, &si, &silen, &rc) == 0 &&
				    rc == PTP_RC_OK && silen >= 26) {
					maxb = rd64(si + 6);
					freeb = rd64(si + 14);
					char desc[96] = "";
					ptp_str(si + 26, silen - 26, desc, sizeof(desc));
					if (desc[0]) snprintf(label, sizeof(label), "%s", desc);
				}
				free(si);
				printf("%d:%d\t%s\t%08x\t%s\t%llu\t%llu\n",
				       bus, dev, name, sid, label,
				       (unsigned long long)maxb, (unsigned long long)freeb);
				printed++;
			}
		}
		free(ids);
		if (!printed)
			printf("%d:%d\t%s\t0\tlocked\t0\t0\n", bus, dev, name);
		mtp_close_session(&md);
		mtp_close(&md);
	}
	closedir(d);
	return 0;
}

struct prop_obj {
	uint32_t handle;
	uint32_t storage;
	uint32_t parent;
	uint16_t fmt;
	uint64_t size;
	long mtime;
	char name[256];
};

static size_t mtp_val_size(uint16_t dtype, const uint8_t *p, size_t rem)
{
	switch (dtype) {
	case 0x0001: case 0x0002: return 1;
	case 0x0003: case 0x0004: return 2;
	case 0x0005: case 0x0006: return 4;
	case 0x0007: case 0x0008: return 8;
	case 0x0009: case 0x000A: return 16;
	case 0xFFFF:
		if (rem < 1) return rem + 1;
		return 1 + (size_t)p[0] * 2;
	default:
		if (dtype >= 0x4001 && dtype <= 0x400A) {
			if (rem < 4) return rem + 1;
			uint32_t cnt = rd32(p);
			size_t esz = (dtype <= 0x4002) ? 1 : (dtype <= 0x4004) ? 2 :
			             (dtype <= 0x4006) ? 4 : (dtype <= 0x4008) ? 8 : 16;
			return 4 + (size_t)cnt * esz;
		}
		return rem + 1;
	}
}

/* Fast bulk folder listing via MTP GetObjectPropList (1 USB round-trip instead of N).
 * Returns count >= 0 on success, or -1 if unsupported so caller falls back to GetObjectInfo. */
static int ls_bulk_proplist(struct mtp_dev *md, uint32_t storage, uint32_t parent)
{
	/* Android MtpServer: handle=0xFFFFFFFF means root (parent=0), depth=1 means direct children.
	 * Pass prop_code=0xFFFFFFFF (all props) for compatibility across Android MTP stacks. */
	uint32_t qhandle = (parent == 0xFFFFFFFFu) ? 0xFFFFFFFFu : parent;
	uint32_t expected_parent = (parent == 0xFFFFFFFFu) ? 0u : parent;
	uint32_t params[5] = { qhandle, 0u, 0xFFFFFFFFu, 0u, 1u };
	uint8_t *buf = NULL;
	size_t blen = 0;
	uint16_t rc = 0;

	if (ptp_trans(md, MTP_OC_GetObjectPropList, params, 5, &buf, &blen, &rc) < 0 ||
	    rc != PTP_RC_OK || blen < 4) {
		free(buf);
		return -1;
	}

	uint32_t nquads = rd32(buf);
	if (nquads == 0) {
		free(buf);
		return 0;
	}

	struct prop_obj cur;
	memset(&cur, 0, sizeof(cur));
	int have_cur = 0, emitted = 0;
	size_t off = 4;

	for (uint32_t i = 0; i < nquads && off + 8 <= blen; i++) {
		uint32_t h = rd32(buf + off);
		uint16_t prop = rd16(buf + off + 4);
		uint16_t dtype = rd16(buf + off + 6);
		off += 8;

		size_t vsz = mtp_val_size(dtype, buf + off, blen - off);
		if (off + vsz > blen) {
			free(buf);
			return emitted > 0 ? emitted : -1;
		}

		if (!have_cur || h != cur.handle) {
			if (have_cur && cur.name[0] && cur.handle != parent &&
			    (cur.storage == 0 || cur.storage == storage) &&
			    cur.parent == expected_parent) {
				printf("%08x\t%c\t%llu\t%ld\t%s\n",
				       cur.handle, cur.fmt == PTP_OF_Association ? 'D' : 'F',
				       (unsigned long long)cur.size, cur.mtime, cur.name);
				emitted++;
			}
			memset(&cur, 0, sizeof(cur));
			cur.handle = h;
			cur.parent = expected_parent;
			have_cur = 1;
		}

		const uint8_t *v = buf + off;
		if (prop == MTP_PROP_StorageID && vsz == 4)
			cur.storage = rd32(v);
		else if (prop == MTP_PROP_ObjectFormat && vsz == 2)
			cur.fmt = rd16(v);
		else if (prop == MTP_PROP_ObjectSize)
			cur.size = (vsz == 8) ? rd64(v) : (vsz == 4) ? rd32(v) : cur.size;
		else if (prop == MTP_PROP_ParentObject && vsz == 4)
			cur.parent = rd32(v);
		else if (prop == MTP_PROP_FileName && dtype == 0xFFFF)
			ptp_str(v, vsz, cur.name, sizeof(cur.name));
		else if ((prop == MTP_PROP_DateModified || (prop == MTP_PROP_DateCreated && !cur.mtime)) &&
		         dtype == 0xFFFF) {
			char ds[64] = "";
			ptp_str(v, vsz, ds, sizeof(ds));
			long mt = ptp_time(ds);
			if (mt > 0) cur.mtime = mt;
		}
		off += vsz;
	}
	if (have_cur && cur.name[0] && cur.handle != parent &&
	    (cur.storage == 0 || cur.storage == storage) &&
	    cur.parent == expected_parent) {
		printf("%08x\t%c\t%llu\t%ld\t%s\n",
		       cur.handle, cur.fmt == PTP_OF_Association ? 'D' : 'F',
		       (unsigned long long)cur.size, cur.mtime, cur.name);
		emitted++;
	}
	free(buf);
	return emitted;
}

static int cmd_ls(const char *busdev, const char *shex, const char *phex)
{
	int bus = 0, dev = 0;
	if (sscanf(busdev, "%d:%d", &bus, &dev) != 2) return 2;
	uint32_t storage = (uint32_t)strtoul(shex, NULL, 16);
	uint32_t parent = (uint32_t)strtoul(phex, NULL, 16);

	struct mtp_dev md;
	if (mtp_open(&md, bus, dev) < 0) return 1;
	if (mtp_open_session(&md) < 0) { mtp_close(&md); return 1; }

	/* Try 1-round-trip bulk listing for subfolders (Android treats 0xFFFFFFFF as all objects). */
	if (parent != 0xFFFFFFFFu && ls_bulk_proplist(&md, storage, parent) > 0) {
		mtp_close_session(&md);
		mtp_close(&md);
		return 0;
	}

	uint32_t params[3] = { storage, 0, parent };
	uint8_t *handles = NULL;
	size_t hlen = 0;
	uint16_t rc = 0;
	if (ptp_trans(&md, PTP_OC_GetObjectHandles, params, 3, &handles, &hlen, &rc) < 0 ||
	    rc != PTP_RC_OK || hlen < 4) {
		free(handles);
		mtp_close_session(&md);
		mtp_close(&md);
		return 1;
	}

	uint32_t cnt = rd32(handles);
	if (cnt > 2000) cnt = 2000;
	for (uint32_t i = 0; i < cnt && 4 + (size_t)(i + 1) * 4 <= hlen; i++) {
		uint32_t h = rd32(handles + 4 + (size_t)i * 4);
		uint8_t *info = NULL;
		size_t ilen = 0;
		if (ptp_trans(&md, PTP_OC_GetObjectInfo, &h, 1, &info, &ilen, &rc) == 0 &&
		    rc == PTP_RC_OK && ilen > 52) {
			uint16_t fmt = rd16(info + 4);
			uint32_t sz = rd32(info + 8);
			char fname[256] = "", cdate[64] = "", mdate[64] = "";
			size_t pos = 52;
			pos += ptp_str(info + pos, ilen - pos, fname, sizeof(fname));
			if (pos < ilen) pos += ptp_str(info + pos, ilen - pos, cdate, sizeof(cdate));
			if (pos < ilen) ptp_str(info + pos, ilen - pos, mdate, sizeof(mdate));
			long mt = ptp_time(mdate[0] ? mdate : cdate);
			if (fname[0])
				printf("%08x\t%c\t%u\t%ld\t%s\n",
				       h, fmt == PTP_OF_Association ? 'D' : 'F', sz, mt, fname);
		}
		free(info);
	}
	free(handles);
	mtp_close_session(&md);
	mtp_close(&md);
	return 0;
}

static int cmd_fetch(uint16_t opcode, const char *busdev, const char *hhex, const char *dest)
{
	int bus = 0, dev = 0;
	if (sscanf(busdev, "%d:%d", &bus, &dev) != 2) return 2;
	uint32_t handle = (uint32_t)strtoul(hhex, NULL, 16);

	struct mtp_dev md;
	if (mtp_open(&md, bus, dev) < 0) return 1;
	if (mtp_open_session(&md) < 0) { mtp_close(&md); return 1; }

	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.part", dest);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) { mtp_close_session(&md); mtp_close(&md); return 1; }

	int ok = ptp_stream_object_to_fd(&md, opcode, handle, fd) == 0;
	struct stat st;
	if (ok && (fstat(fd, &st) < 0 || st.st_size == 0)) ok = 0;
	close(fd);
	mtp_close_session(&md);
	mtp_close(&md);
	if (!ok) { unlink(tmp); return 1; }
	if (rename(tmp, dest) < 0) { unlink(tmp); return 1; }
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "list"))
		return cmd_list();
	if (argc >= 5 && !strcmp(argv[1], "ls"))
		return cmd_ls(argv[2], argv[3], argv[4]);
	if (argc >= 5 && !strcmp(argv[1], "get"))
		return cmd_fetch(PTP_OC_GetObject, argv[2], argv[3], argv[4]);
	if (argc >= 5 && !strcmp(argv[1], "thumb"))
		return cmd_fetch(PTP_OC_GetThumb, argv[2], argv[3], argv[4]);
	fprintf(stderr, "usage:\n"
	                "  luxmtp list\n"
	                "  luxmtp ls <bus:dev> <storage_hex> <parent_hex>\n"
	                "  luxmtp get <bus:dev> <handle_hex> <dest_file>\n"
	                "  luxmtp thumb <bus:dev> <handle_hex> <dest_file>\n");
	return 2;
}
