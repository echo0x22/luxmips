/* SPDX-License-Identifier: GPL-2.0-only */
/* luxplay: video player for LuxMIPS on the VF320 — MP4 (H.264) or raw Annex-B .264.
 *
 * Pipeline: MP4 sample table -> Annex-B access units -> our own H.264 driver (vfh264) on the SoC's
 * hardware decoder -> the decoder's secondary scaler writes a vertically flipped copy of every
 * picture (the panel is mounted upside down) -> the display engine's video plane shows that copy,
 * scaled to the panel in hardware, flipped at the frame's presentation time. The CPU never touches
 * a pixel. Audio: AAC (faad2, fixed point: the 74Kc has no FPU) resampled to 48 kHz stereo and piped
 * into vf-play (system volume); the video follows the audio clock = frames the audio driver has
 * actually played (/proc/asound/card0/vf320 "consumed", reset at every open).
 *
 * Remote: OK / PLAY pause, LEFT / RIGHT seek -/+10 s, BACK stop. Volume keys stay with luxvol.
 * Physical memory (above Linux's mem=71M): coefficient table 0x05400000, bitstream 0x05401000
 * (1020 KiB), decoder work area 0x05A00000-0x06600000, flipped display copies 0x06600000-0x07000000
 * (lxrx moves both for 1080p, see lxrx.c). 0x05300000-0x053FFFFF stays with the vfrt audio and
 * menu kernels; 0x07000000-0x08000000 belongs to Linux (mem=16M@112M): 720p only needs 7 slots.
 * mtp:// paths read straight from a phone (luxmtp/mtp_stream.h). */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <poll.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "vfh264.h"
#include "vplane.h"
#include "vplane_coef.h"
#include "../luxcast/vplane_coef_sharp.h"
#include "neaacdec.h"
#include "vfrt_audio_client.h"	/* clean_dev/linux_modern/vfrt: AAC on the second CPU */

#include "../luxpadmap.h"
/* A film from a phone needs the rate: 2 MiB blocks read 16.9 MB/s where 512 KiB blocks read
 * 11.4-12.7 (the phone spends ~9 ms on a transaction of any size), and the next block is asked
 * for as soon as the current one is entered, so the link never waits for the reader. */
#define MTPS_CACHE_SIZE (2u << 20)
#define MTPS_SLOTS 3
#define MTPS_PREFETCH_DIV 16
#include "../luxmtp/mtp_stream.h"

#define COEF_PHYS	0x05400000u
#define BS_PHYS		0x05401000u
#define BS_SIZE		0x000FF000u
#define WORK_PHYS	0x05A00000u
#define COPY_PHYS	0x06600000u
#define MAP_PHYS	COEF_PHYS
#define MAP_END		0x07000000u
#define VIRT(p)		(mem + ((p) - MAP_PHYS))

static uint8_t *mem;
static volatile uint32_t *sys, *ve;
#define SYS(o)	sys[(o) / 4]
#define VE(o)	ve[(o) / 4]
#define H(o)	ve[(0x200 + (o)) / 4]

static struct vfh264 dec;
static int ttyfd = -1, plane_on;
static volatile sig_atomic_t quit;

/* integer milliseconds: the 74Kc has no FPU, keep the per-frame paths integer */
static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

/* ---------------------------------------------------------------- MP4 (ISO BMFF) demuxer ---- */
struct sample {
	uint64_t off;
	int64_t cts;
#ifdef LUXPLAY_LXRX
	int64_t dts;
#endif
	uint32_t size;
	uint8_t key;
};
struct track { uint32_t timescale; struct sample *s; uint32_t n; };
static struct mp4 {
	int fd;
	int is_mtp;
	struct mtp_stream mtp;
	uint64_t file_size;
	struct track v, a;
	uint8_t nal_len;			/* avcC lengthSizeMinusOne + 1 */
	uint8_t ps[512]; uint32_t ps_len;	/* SPS + PPS in Annex-B */
	uint16_t w, h;
	uint8_t asc[64]; uint32_t asc_len;	/* AAC AudioSpecificConfig */
} mp;

static ssize_t mp_pread(void *buf, size_t len, uint64_t off)
{
	if (mp.is_mtp)
		return mtp_stream_pread(&mp.mtp, buf, len, off);
	return pread(mp.fd, buf, len, (off_t)off);
}

static void mp_mtp_cleanup(void)
{
	if (mp.is_mtp) {
		mtp_stream_close(&mp.mtp);
		mp.is_mtp = 0;
	}
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

static uint8_t *readat(uint64_t off, uint32_t len)
{
	uint8_t *b;

	if (off > mp.file_size || len > mp.file_size - off)
		return NULL;
	b = malloc(len ? len : 1);

	if (b && mp_pread(b, len, off) != (ssize_t)len) {
		free(b);
		return NULL;
	}
	return b;
}

/* find child box `type` inside [start, end); returns payload offset and size */
static int find_box(uint64_t start, uint64_t end, const char *type, uint64_t *poff, uint64_t *psize)
{
	uint8_t h[16];

	while (start + 8 <= end) {
		uint64_t size, hl = 8;

		ssize_t got = mp_pread(h, sizeof(h), start);

		if (got < 8)
			return -1;
		size = be32(h);
		if (size == 1) {
			if (got < 16)
				return -1;
			size = be64(h + 8);
			hl = 16;
		} else if (size == 0) {
			size = end - start;
		}
		if (size < hl || size > end - start)
			return -1;
		if (!memcmp(h + 4, type, 4)) {
			*poff = start + hl;
			*psize = size - hl;
			return 0;
		}
		start += size;
	}
	return -1;
}

static int read_avcc(const uint8_t *p, size_t len)
{
	const uint8_t *end = p + len;
	uint32_t total = 0;
	unsigned sets;

	if (len < 7 || p[0] != 1)
		return -1;
	mp.nal_len = (p[4] & 3) + 1;
	sets = p[5] & 31;
	p += 6;
	for (int group = 0; group < 2; group++) {
		if (group) {
			if (p == end)
				return -1;
			sets = *p++;
		}
		for (unsigned i = 0; i < sets; i++) {
			if (end - p < 2)
				return -1;
			unsigned n = be16(p);
			p += 2;
			if (!n || n > (size_t)(end - p) || n + 4 > sizeof(mp.ps) - total)
				return -1;
			memcpy(mp.ps + total, "\0\0\0\1", 4);
			memcpy(mp.ps + total + 4, p, n);
			total += n + 4;
			p += n;
		}
	}
	mp.ps_len = total;
	return 0;
}

static void read_esds(const uint8_t *p, const uint8_t *end)
{
	while (end - p >= 2) {
		unsigned tag = *p++, len = 0;
		for (int i = 0; ; i++) {
			if (p == end || i == 4)
				return;
			unsigned b = *p++;
			len = (len << 7) | (b & 127);
			if (!(b & 128))
				break;
		}
		if (len > (size_t)(end - p))
			return;
		end = p + len;
		if (tag == 3 && len >= 3 && !(p[2] & 0xe0))
			p += 3;
		else if (tag == 4 && len >= 13)
			p += 13;
		else {
			if (tag == 5 && len <= sizeof(mp.asc)) {
				memcpy(mp.asc, p, len);
				mp.asc_len = len;
			}
			return;
		}
	}
}

/* the 4-character type of the first sample entry in stsd */
static const char *stsd_peek(uint64_t stbl, uint64_t stbl_sz)
{
	static char t[5];
	uint64_t o, sz;

	memset(t, 0, sizeof(t));
	if (!find_box(stbl, stbl + stbl_sz, "stsd", &o, &sz) && sz >= 16)
		mp_pread(t, 4, o + 12);
	return t;
}

/* sample table of one track; stsd is returned for the caller (codec setup) */
static int load_track(uint64_t stbl, uint64_t stbl_sz, struct track *t, uint8_t **stsd_out)
{
	uint8_t *stsd = NULL, *stts = NULL, *ctts = NULL, *stsc = NULL, *stsz = NULL, *stco = NULL, *stss = NULL;
	uint64_t o, sz;
	uint32_t i, j, k, co64 = 0, nchunks, nstsc, n;

	/* The live Linux profile has 71 MiB. Bound resident indices and temporary tables. */
	size_t left = 8u << 20;
	uint32_t sizes[7] = {0};
	int result = -1;
#define LOAD(name, var, index) do { \
	if (!find_box(stbl, stbl + stbl_sz, name, &o, &sz)) { \
		if (sz > left || !(var = readat(o, (uint32_t)sz))) goto out; \
		sizes[index] = (uint32_t)sz; left -= (size_t)sz; \
	} \
} while (0)
	LOAD("stsd", stsd, 0); LOAD("stts", stts, 1); LOAD("ctts", ctts, 2);
	LOAD("stsc", stsc, 3); LOAD("stsz", stsz, 4); LOAD("stss", stss, 5); LOAD("stco", stco, 6);
	if (!stco) { LOAD("co64", stco, 6); co64 = 1; }
#undef LOAD
	if (!stsd || sizes[0] < 16 || !be32(stsd + 4) ||
	    be32(stsd + 8) > sizes[0] - 8 ||
	    be32(stsd + 8) < (t == &mp.v ? 86u : 36u) || !stsz || sizes[4] < 12)
		goto out;
#define TABLE_OK(data, bytes, stride) ((data) && (bytes) >= 8 && be32((data) + 4) <= ((bytes) - 8) / (stride))
	if (!TABLE_OK(stts, sizes[1], 8) || (ctts && !TABLE_OK(ctts, sizes[2], 8)) ||
	    !TABLE_OK(stsc, sizes[3], 12) || (stss && !TABLE_OK(stss, sizes[5], 4)) ||
	    !TABLE_OK(stco, sizes[6], co64 ? 8u : 4u))
		goto out;
#undef TABLE_OK
	n = be32(stsz + 8);
	if (!n || (uint64_t)n + mp.a.n + mp.v.n > (20u << 20) / sizeof(*t->s) ||
	    (!be32(stsz + 4) && n > (sizes[4] - 12) / 4) || !(t->s = calloc(n, sizeof(*t->s))))
		goto out;
	for (i = 0; i < n; i++)
		t->s[i].size = be32(stsz + 4) ? be32(stsz + 4) : be32(stsz + 12 + 4 * i);
	nchunks = be32(stco + 4);
	nstsc = be32(stsc + 4);
	for (i = 0, k = 0; i < nstsc && k < n; i++) {
		uint32_t first = be32(stsc + 8 + 12 * i), per = be32(stsc + 12 + 12 * i);
		uint32_t last = i + 1 < nstsc ? be32(stsc + 8 + 12 * (i + 1)) : nchunks + 1;

		if (!first || (!i && first != 1) || !per || last <= first || last > nchunks + 1)
			goto out;
		for (j = first; j < last && k < n; j++) {
			uint64_t off = co64 ? be64(stco + 8 + 8 * (j - 1)) : be32(stco + 8 + 4 * (j - 1));
			uint32_t m;

			for (m = 0; m < per && k < n; m++, k++) {
				if (off > mp.file_size || t->s[k].size > mp.file_size - off ||
				    t->s[k].size > BS_SIZE)
					goto out;
				t->s[k].off = off;
				off += t->s[k].size;
			}
		}
	}
	if (k != n)
		goto out;
	{
		int64_t tt = 0;
		uint32_t ne = be32(stts + 4);

		for (i = 0, k = 0; i < ne; i++)
			for (j = 0; j < be32(stts + 8 + 8 * i) && k < n; j++, k++) {
				t->s[k].cts = tt;
#ifdef LUXPLAY_LXRX
				t->s[k].dts = tt;
#endif
				tt += be32(stts + 12 + 8 * i);
			}
	}
	if (k != n)
		goto out;
	if (ctts) {
		for (i = 0, k = 0; i < be32(ctts + 4); i++)
			for (j = 0; j < be32(ctts + 8 + 8 * i) && k < n; j++, k++)
				t->s[k].cts += (int32_t)be32(ctts + 12 + 8 * i);	/* signed in version 0 too: QuickTime writes negative offsets there */
		if (k != n)
			goto out;
	}
	if (stss) {
		for (i = 0; i < be32(stss + 4); i++)
			if (be32(stss + 8 + 4 * i) - 1 < n)
				t->s[be32(stss + 8 + 4 * i) - 1].key = 1;
	} else {
		for (i = 0; i < n; i++)
			t->s[i].key = 1;
	}
	t->n = n;
	*stsd_out = stsd;
	result = 0;
out:
	if (result) {
		free(stsd);
		free(t->s);
		t->s = NULL;
	}
	free(stts); free(ctts); free(stsc); free(stsz); free(stco); free(stss);
	return result;
}

static int mp4_open(const char *path)
{
	struct stat st;
	uint64_t moov, moov_sz, trak, trak_sz, cur, end, o, sz;
	uint8_t *b;

	if (!strncmp(path, "mtp://", 6)) {
		if (mtp_stream_open(&mp.mtp, path) < 0)
			return -1;
		mp.is_mtp = 1;
		mp.fd = -1;
		mp.file_size = mp.mtp.file_size;
		atexit(mp_mtp_cleanup);
	} else {
		mp.fd = open(path, O_RDONLY | O_CLOEXEC);
		if (mp.fd < 0 || fstat(mp.fd, &st) || st.st_size <= 0)
			return -1;
		mp.file_size = st.st_size;
	}
	if (find_box(0, mp.file_size, "moov", &moov, &moov_sz))
		return -1;
	for (cur = moov, end = moov + moov_sz; !find_box(cur, end, "trak", &trak, &trak_sz); cur = trak + trak_sz) {
		uint64_t mdia, mdia_sz, minf, minf_sz, stbl, stbl_sz;
		uint32_t timescale = 0;
		uint8_t *stsd = NULL;
		int video;

		if (find_box(trak, trak + trak_sz, "mdia", &mdia, &mdia_sz) || find_box(mdia, mdia + mdia_sz, "hdlr", &o, &sz))
			continue;
		b = sz >= 12 ? readat(o, 12) : NULL;
		if (!b)
			continue;
		video = !memcmp(b + 8, "vide", 4);
		if (!video && memcmp(b + 8, "soun", 4)) {
			free(b);
			continue;
		}
		free(b);
		if ((video && mp.v.n) || (!video && mp.a.n))
			continue;			/* first track of each kind */
		if (!find_box(mdia, mdia + mdia_sz, "mdhd", &o, &sz) && sz >= 24 && (b = readat(o, 24))) {
			timescale = b[0] == 1 ? be32(b + 20) : be32(b + 12);
			free(b);
		}
		if (!timescale || find_box(mdia, mdia + mdia_sz, "minf", &minf, &minf_sz) ||
		    find_box(minf, minf + minf_sz, "stbl", &stbl, &stbl_sz))
			continue;
		if (video) {
			if (memcmp(stsd_peek(stbl, stbl_sz), "avc", 3))
				continue;
			if (load_track(stbl, stbl_sz, &mp.v, &stsd))
				continue;
			mp.v.timescale = timescale;
			mp.w = be16(stsd + 8 + 32);
			mp.h = be16(stsd + 8 + 34);
			for (o = 8 + 86; o + 8 <= be32(stsd + 8) + 8; ) {	/* avcC inside the avc1 entry */
				uint32_t bs = be32(stsd + o);

				if (bs < 8 || bs > be32(stsd + 8) + 8 - o)
					break;
				if (!memcmp(stsd + o + 4, "avcC", 4)) {
					if (read_avcc(stsd + o + 8, bs - 8))
						mp.nal_len = 0;
					break;
				}
				o += bs;
			}
		} else {
			const uint8_t *p, *e;

			if (memcmp(stsd_peek(stbl, stbl_sz), "mp4a", 4) || load_track(stbl, stbl_sz, &mp.a, &stsd))
				continue;
			mp.a.timescale = timescale;
			/* mp4a SoundSampleEntry is 36 bytes, then esds: ES_Descr(3) > DecoderConfig(4) > DecSpecificInfo(5) */
			for (p = stsd + 8 + 36, e = stsd + 8 + be32(stsd + 8); e - p >= 8; p += be32(p)) {
				uint32_t size = be32(p);
				if (size < 8 || size > (size_t)(e - p))
					break;
				if (size >= 12 && !memcmp(p + 4, "esds", 4)) {
					read_esds(p + 12, p + size);
					break;
				}
			}
			if (!mp.asc_len) {
				free(mp.a.s);
				mp.a.s = NULL;
				mp.a.n = 0;
			}
		}
		free(stsd);
	}
	if (!mp.v.n || !mp.nal_len)
		return -2;
	return 0;
}

/* sample i -> Annex-B at dst (SPS/PPS first when `with_ps`); returns length or -1 */
static int mp4_sample(uint32_t i, uint8_t *dst, uint32_t cap, int with_ps)
{
	if (i >= mp.v.n || mp.v.s[i].size > cap || (with_ps && mp.ps_len > cap))
		return -1;
	uint32_t sz = mp.v.s[i].size, len = 0;
	if (with_ps) {
		if (mp.ps_len + sz > cap)
			return -1;
		memcpy(dst, mp.ps, mp.ps_len);
		len = mp.ps_len;
	}
	/* Fast zero-copy in-place AVCC->Annex-B when nal_len == 4 (standard MP4):
	 * read directly into dst and overwrite each 4-byte length prefix with 00 00 00 01. */
	if (mp.nal_len == 4) {
		uint8_t *p = dst + len;
		if (mp_pread(p, sz, mp.v.s[i].off) != (ssize_t)sz)
			return -1;
		uint32_t o = 0;
		while (o + 4 <= sz) {
			uint32_t nl = be32(p + o);
			if (!nl || nl > sz - (o + 4))
				return -1;
			p[o] = 0; p[o + 1] = 0; p[o + 2] = 0; p[o + 3] = 1;
			o += 4 + nl;
		}
		return o == sz ? (int)(len + sz) : -1;
	}
	uint8_t *b = readat(mp.v.s[i].off, sz);
	uint32_t o = 0;
	if (!b)
		return -1;
	while (o + mp.nal_len <= sz) {
		uint32_t nl = 0, q;

		for (q = 0; q < mp.nal_len; q++)
			nl = nl << 8 | b[o + q];
		o += mp.nal_len;
		if (!nl || nl > sz - o || len + 4 + nl > cap) {
			free(b);
			return -1;
		}
		memcpy(dst + len, "\0\0\0\1", 4);
		memcpy(dst + len + 4, b + o, nl);
		len += 4 + nl;
		o += nl;
	}
	free(b);
	return o == sz ? (int)len : -1;
}

/* ---------------------------------------------------------------- hardware ---- */
/* Playback DMA uses physical addresses. Expanded Linux RAM profiles may own these banks. */
static int dma_window_free(FILE *map, uint32_t start, uint32_t end)
{
	char line[256], name[80];
	unsigned long long lo, hi;
	int saw_ram = 0;

	while (fgets(line, sizeof(line), map)) {
		if (sscanf(line, " %llx-%llx : %79[^\n]", &lo, &hi, name) != 3 ||
		    strcmp(name, "System RAM"))
			continue;
		if (hi > lo)
			saw_ram = 1;
		if (lo < end && hi >= start)
			return 0;
	}
	return saw_ram && !ferror(map);
}

static int hook(void *arg, const struct vfh264_picture *pic, struct vfh264_reg_write *w, int max)
{
	uint32_t y = COPY_PHYS + (uint32_t)pic->slot * dec.frame_bytes;

	(void)arg;
	if (max < 4)
		return 0;
	w[0] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x30, y };			/* copy Y */
	w[1] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x34, y + dec.y_bytes };	/* copy CbCr */
	w[2] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x00, pic->width };		/* 1:1 width */
	w[3] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x04, 0x18000000u };		/* vertical flip */
	return 4;
}

static void stop_engine(void)
{
	volatile uint8_t *rst = (volatile uint8_t *)&SYS(0x80);

	*rst |= 0x02;
	usleep(50);
	*rst &= (uint8_t)~0x02;
	VE(0x00) = 1;
}

/* run one access unit on the hardware; 0 ok, 1 no picture, <0 error */
static int decode(const uint8_t *au, uint32_t len)
{
	struct vfh264_picture pic;
	uint32_t st0, st1, cnt;
	int64_t t0;
	int r, k, done = 0, err;

	memcpy(VIRT(BS_PHYS), au, len);
	memset(VIRT(BS_PHYS) + len, 0, 0x200);
	r = vfh264_decode_au(&dec, au, len, BS_PHYS, &pic);
	if (r == VFH264_ERR_NOPIC)
		return 1;
	if (r)
		return fprintf(stderr, "luxplay: %s\n", vfh264_strerror(r)), r;
	if (pic.slot < 0 || (uint64_t)(pic.slot + 1) * dec.frame_bytes > MAP_END - COPY_PHYS)
		return fprintf(stderr, "luxplay: %ux%u needs more display memory\n", pic.width, pic.height), -100;
	for (k = 0; k < pic.n_direct; k++)
		VE(pic.direct[k].addr - 0x18802000u) = pic.direct[k].value;
	VE(0x00) = 1;
	VE(0x04) = 0;
	VE(0xc0) = (pic.queue_phys & 0x0fffff00u) | 0x10000000u;
	VE(0xc4) = pic.records;
	t0 = now_ms();
	atomic_thread_fence(memory_order_seq_cst);	/* queue in uncached RAM before the VE doorbell */
	VE(0xc8) = 1;
	while (!quit && now_ms() - t0 < 500) {
		if (VE(0xcc) & 1) {
			done = 1;
			break;
		}
		usleep(100);
	}
	st0 = H(0x88);
	VE(0xc0) = 0;
	H(0x88) = 7;
	VE(0xcc) = 1;
	st1 = H(0x88);
	cnt = H(0x8c) & 0xffff;
	err = !done || ((st0 | st1) & 2) || 2 * cnt < pic.mbs;
	if (err) {
		fprintf(stderr, "luxplay: decoder stopped (done=%d status=%x/%x macroblocks=%u/%u)\n",
			done, st0, st1, cnt, pic.mbs);
		stop_engine();
	}
	vfh264_picture_done(&dec, err);
	return err ? -1 : 0;
}

static void restore(void)
{
	if (plane_on)
		vp_off();
	plane_on = 0;
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
}
static void on_signal(int s) { (void)s; quit = 1; }

/* ---------------------------------------------------------------- audio ---- */
/* One "session" = one vf-play process fed from a given audio sample; pause and seek end the
 * session and start a new one, so the driver's per-open frame counter is the clock of the session:
 * clock_ms = a_pts0_ms + consumed * 1000 / 48000. */
static struct {
	pthread_t th;
	int running, fd;
	atomic_int stop;
	pid_t pid;
	uint32_t first;			/* audio sample to start from */
	int64_t pts0_ms;		/* presentation time of that sample */
} au_s;

static int64_t audio_consumed(void)
{
	char buf[256];
	int fd = open("/proc/asound/card0/vf320", O_RDONLY), n;
	const char *c;

	if (fd < 0)
		return -1;
	n = (int)read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	if (!strstr(buf, "running=1") || !(c = strstr(buf, "consumed=")))
		return -1;
	return strtoll(c + 9, NULL, 10);
}

static int null_audio, scpu_allowed;

/* -1 while the session has not started playing yet */
static int64_t audio_clock_ms(void)
{
	int64_t c;

	if (!au_s.running || null_audio)
		return -1;
	c = audio_consumed();
	if (c <= 0)
		return -1;
	return au_s.pts0_ms + c * 1000 / 48000;
}

/* LUXPLAY_NULL_AUDIO=1: no sound at all (tests); the sink is paced to real time here */
static int64_t null_t0, null_frames;

static int audio_out(const int16_t *pcm, uint32_t frames)
{
	const uint8_t *p = (const uint8_t *)pcm;
	size_t left = (size_t)frames * 4;
	struct pollfd sink = { .fd = au_s.fd, .events = POLLOUT };

	while (left && !au_s.stop) {
		ssize_t n = write(au_s.fd, p, left);

		if (n > 0) {
			p += n;
			left -= n;
		} else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
			poll(&sink, 1, 50);
		} else {
			return -1;
		}
	}
	if (left)
		return -1;
	if (null_audio) {
		int64_t ahead;

		if (!null_t0)
			null_t0 = now_ms();
		null_frames += frames;
		ahead = null_frames * 1000 / 48000 - (now_ms() - null_t0);
		if (ahead > 0)
			usleep((useconds_t)ahead * 1000);
	}
	return 0;
}

static NeAACDecHandle aac_open(void)
{
	NeAACDecHandle h = NeAACDecOpen();
	NeAACDecConfigurationPtr cfg;
	unsigned long rate = 0;
	unsigned char ch = 0;

	if (!h)
		return NULL;
	cfg = NeAACDecGetCurrentConfiguration(h);
	cfg->outputFormat = FAAD_FMT_16BIT;
	cfg->downMatrix = 1;
	NeAACDecSetConfiguration(h, cfg);
	if (NeAACDecInit2(h, mp.asc, mp.asc_len, &rate, &ch) < 0 || !rate) {
		NeAACDecClose(h);
		return NULL;
	}
	return h;
}

/* AAC is decoded by the second CPU when its firmware has the audio kernels (48 kHz stereo comes
 * back); otherwise, or after any failure there, here with faad2 */
static void *audio_main(void *arg)
{
	NeAACDecHandle h = NULL;
	static struct vfrt_audio va;
	static int16_t pcm48[2 * 6144];
	int16_t out[2 * 4096];
	uint32_t i, pos = 0, step = 0;		/* resampler: 16.16 position in the input, step = rate / 48000 */
	int16_t prev_l = 0, prev_r = 0;
	int scpu = scpu_allowed && !vfa_open(&va, VFRT_AUDIO_AAC, 48000, 2, mp.asc, mp.asc_len);

	(void)arg;
	if (scpu) {
		fprintf(stderr, "luxplay: AAC decoded on the second CPU\n");
	} else if (!(h = aac_open())) {
		fprintf(stderr, "luxplay: AAC init failed\n");
		return NULL;
	}
	for (i = au_s.first; i < mp.a.n && !au_s.stop; i++) {
		NeAACDecFrameInfo info;
		uint8_t *b = readat(mp.a.s[i].off, mp.a.s[i].size);
		int16_t *pcm;
		uint32_t frames, n = 0;

		if (!b)
			break;
		if (scpu) {
			int got = vfa_decode(&va, b, mp.a.s[i].size, pcm48, 6144);

			if (got >= 0) {
				free(b);
				if (got && audio_out(pcm48, (uint32_t)got))
					au_s.stop = 1;
				continue;
			}
			fprintf(stderr, "luxplay: the second CPU stopped answering: decoding AAC here\n");
			vfa_close(&va);
			scpu = 0;
			if (!(h = aac_open())) {
				free(b);
				break;
			}
		}
		pcm = NeAACDecDecode(h, &info, b, mp.a.s[i].size);
		free(b);
		if (info.error || !pcm || !info.channels || info.samples < info.channels || !info.samplerate)
			continue;
		if (!step)
			step = (uint32_t)(((uint64_t)info.samplerate << 16) / 48000);
		frames = (uint32_t)(info.samples / info.channels);
		/* linear interpolation between consecutive input frames, integer only */
		while ((pos >> 16) < frames) {
			uint32_t k = pos >> 16, f = pos & 0xffff;
			int16_t l1 = pcm[k * info.channels], r1 = pcm[k * info.channels + (info.channels > 1)];
			int16_t l0 = k ? pcm[(k - 1) * info.channels] : prev_l;
			int16_t r0 = k ? pcm[(k - 1) * info.channels + (info.channels > 1)] : prev_r;

			out[2 * n] = (int16_t)(l0 + (((int64_t)(l1 - l0) * f) >> 16));
			out[2 * n + 1] = (int16_t)(r0 + (((int64_t)(r1 - r0) * f) >> 16));
			pos += step;
			if (++n == 4096) {
				if (audio_out(out, 4096))
					au_s.stop = 1;
				n = 0;
			}
		}
		pos -= frames << 16;
		prev_l = pcm[(frames - 1) * info.channels];
		prev_r = pcm[(frames - 1) * info.channels + (info.channels > 1)];
		if (n && audio_out(out, n))
			au_s.stop = 1;
	}
	if (scpu) {
		fprintf(stderr, "luxplay: second CPU: %u AAC frames, %u us average, %u us max per frame\n",
			va.jobs, va.jobs ? va.us_total / va.jobs : 0, va.us_max);
		vfa_close(&va);
	}
	if (h)
		NeAACDecClose(h);
	return NULL;
}

static void audio_stop(void)
{
	if (!au_s.running)
		return;
	au_s.stop = 1;
	pthread_join(au_s.th, NULL);
	close(au_s.fd);
	if (au_s.pid > 0) {
		kill(au_s.pid, SIGTERM);
		waitpid(au_s.pid, NULL, 0);
	}
	au_s.running = 0;
}

/* start playing the audio track at presentation time t_ms (ms) */
static void audio_start(int64_t t_ms)
{
	int p[2];
	uint32_t i;

	null_audio = getenv("LUXPLAY_NULL_AUDIO") && atoi(getenv("LUXPLAY_NULL_AUDIO"));
	if (!mp.a.n || au_s.running || (!null_audio && access("/usr/local/bin/vf-play", X_OK)) || pipe2(p, O_CLOEXEC))
		return;
	for (i = 0; i + 1 < mp.a.n && mp.a.s[i + 1].cts * 1000 / mp.a.timescale <= t_ms; i++)
		;
	if (fcntl(p[1], F_SETFL, O_NONBLOCK) < 0) {
		close(p[0]); close(p[1]);
		return;
	}
	au_s.first = i;
	au_s.pts0_ms = mp.a.s[i].cts * 1000 / mp.a.timescale;
	if (null_audio) {		/* the pipe's read end goes to /dev/null in a child that just drains it */
		null_t0 = 0;
		null_frames = 0;
	}
	au_s.pid = fork();
	if (au_s.pid == 0) {
		int null = open("/dev/null", O_WRONLY);

		dup2(p[0], 0);
		if (null >= 0) { dup2(null, 1); dup2(null, 2); }
		close(p[0]); close(p[1]);
		if (null_audio)
			execl("/bin/sh", "sh", "-c", "exec cat > /dev/null", (char *)NULL);
		execl("/usr/local/bin/vf-play", "vf-play", "-", (char *)NULL);	/* system volume */
		_exit(127);
	}
	close(p[0]);
	if (au_s.pid < 0) {
		close(p[1]);
		return;
	}
	au_s.fd = p[1];
	fcntl(au_s.fd, F_SETFD, FD_CLOEXEC);
	fcntl(au_s.fd, F_SETPIPE_SZ, 16384);	/* ~85 ms of 48 kHz stereo */
	au_s.stop = 0;
	au_s.running = !pthread_create(&au_s.th, NULL, audio_main, NULL);
	if (!au_s.running) {
		close(au_s.fd);
		kill(au_s.pid, SIGTERM);
		waitpid(au_s.pid, NULL, 0);
	}
}

/* ---------------------------------------------------------------- player ---- */
#define QMAX 4
static struct vfh264_frame q[QMAX];
static int qn;

static uint32_t keyframe_at(int64_t t_ms)	/* last video keyframe at or before t_ms */
{
	uint32_t i, best = 0;

	for (i = 0; i < mp.v.n; i++)
		if (mp.v.s[i].key && mp.v.s[i].cts * 1000 / mp.v.timescale <= t_ms)
			best = i;
	return best;
}

static int64_t vpts_ms(uint32_t i) { return i < mp.v.n ? mp.v.s[i].cts * 1000 / mp.v.timescale : 0; }

static unsigned display_slots(void)
{
	uint32_t wmb = (mp.w + 15u) / 16, hb2 = ((mp.h + 15u) / 16 + 1) / 2;
	uint64_t fb = (uint64_t)wmb * 512 * (hb2 + (hb2 + 1) / 2);

	if (!fb || fb > MAP_END - COPY_PHYS)
		return 0;
	unsigned slots = (MAP_END - COPY_PHYS) / fb;
	return slots < VFH264_MAX_SLOTS ? slots : VFH264_MAX_SLOTS;
}

static int progress_fd = -1;

static void playback_stage(const char *stage)
{
	if (progress_fd >= 0) {
		dprintf(progress_fd, "%lld %s\n", (long long)now_ms(), stage);
		fdatasync(progress_fd);
	}
}

#ifdef LUXPLAY_SOFTWARE
#include "video_soft.h"
#else
static struct vfh264_config cfg;
static int open_video(void)
{
	int fd;
	unsigned slots = display_slots();
	if (!slots)
		return fprintf(stderr, "luxplay: frame exceeds display pool\n"), -1;
	FILE *iomem = fopen("/proc/iomem", "r");
	if (!iomem || !dma_window_free(iomem, MAP_PHYS, MAP_END))
		return fprintf(stderr, "luxplay: decoder memory overlaps Linux RAM or cannot be verified\n"), -1;
	rewind(iomem);
	scpu_allowed = dma_window_free(iomem, VFRT_STAGE0_PHYS, MAP_PHYS);
	fclose(iomem);
	fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18800000);
	ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18802000);
	vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, VP_DE_PHYS);
	mem = mmap(NULL, MAP_END - MAP_PHYS, PROT_READ | PROT_WRITE, MAP_SHARED, fd, MAP_PHYS);
	if (fd < 0 || (void *)sys == MAP_FAILED || (void *)ve == MAP_FAILED || (void *)vp_de == MAP_FAILED || mem == MAP_FAILED)
		return perror("luxplay: /dev/mem"), -1;
	/* With a gated clock a VE register read itself can stall. Check the always-on SYS first. */
	uint32_t cg0 = SYS(0x60), cg1 = SYS(0x64), rst = SYS(0x80);
	if ((cg0 & (1u << 13)) || (cg1 & 2) || (rst & 2))
		return fprintf(stderr, "luxplay: video engine gated or held in reset (%08x %08x %08x)\n",
			       cg0, cg1, rst), -1;
	memcpy(VIRT(COEF_PHYS), vplane_coef, sizeof(vplane_coef));
	memset(&cfg, 0, sizeof(cfg));
	cfg.work_phys = WORK_PHYS;
	cfg.work_size = COPY_PHYS - WORK_PHYS;
	cfg.queue_virt = VIRT(WORK_PHYS);
	cfg.scale_en = 1;
	cfg.hook = hook;
	cfg.max_slots = slots;
	if (vfh264_init(&dec, &cfg))
		return fprintf(stderr, "luxplay: decoder init failed\n"), -1;
	memset(VIRT(WORK_PHYS), 0, 0x200000);

	{	/* the console layer above the plane: fully transparent while we play */
		int fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
		void *fbm = fbfd >= 0 ? mmap(NULL, 1280 * 720 * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0) : MAP_FAILED;

		if (fbm != MAP_FAILED) {
			memset(fbm, 0, 1280 * 720 * 4);
			munmap(fbm, 1280 * 720 * 4);
		}
		if (fbfd >= 0)
			close(fbfd);
	}
	return 0;
}
static void video_release(int slot) { vfh264_release(&dec, slot); }
static void video_reset(void)
{
	vfh264_init(&dec, &cfg);
	memset(VIRT(WORK_PHYS), 0, 0x200000);
}
static int video_feed(uint8_t *au, int len, uint32_t index)
{
	(void)index;
	return decode(au, (uint32_t)len);
}
static int video_flush(void) { vfh264_flush(&dec); return 0; }
static int video_receive(struct vfh264_frame *f) { return vfh264_get_output(&dec, f); }
static int video_show(const struct vfh264_frame *f)
{
	if (!f->crop_w || !f->crop_h || f->crop_x + f->crop_w > f->width ||
	    f->crop_y + f->crop_h > f->height)
		return -1;
	uint32_t y = COPY_PHYS + (uint32_t)f->slot * dec.frame_bytes, c = y + dec.y_bytes;

	if (!plane_on) {
		unsigned dw = 1280, dh = 720;

		if (f->crop_w * 720 > f->crop_h * 1280)	/* letterbox / pillarbox */
			dh = f->crop_h * 1280 / f->crop_w & ~1u;
		else
			dw = f->crop_w * 720 / f->crop_h & ~1u;
		if (!dw || !dh)
			return -1;
		if (vp_coef_sharp_on())	/* the scaler's taps for this ratio (vplane_coef_sharp.h) */
			vp_coef_scaler(VIRT(COEF_PHYS), f->width, f->crop_h, dw, dh, 2);
		vp_show(y, c, COEF_PHYS, f->width, f->crop_h, (1280 - dw) / 2, (720 - dh) / 2, dw, dh);
		plane_on = 1;
	} else {
		vp_flip(y, c);
	}
	for (int i = 0; i < 40 && vp_active_y() != y; i++)	/* until the engine fetches it */
		usleep(1000);
	return 0;
}
#endif

#ifdef LUXPLAY_LXRX
#include "player_rx.h"
#else
/* The remote and keyboards (not grabbed: the volume keys stay with luxvol); up to max fds. */
static int open_input_devices(int *fds, int max)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	int n = 0;

	while (d && (de = readdir(d)) && n < max) {
		char path[300];

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		if ((fds[n] = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
			continue;
		if (luxpad_is_motion_sensor(fds[n]))
			close(fds[n]);	/* a controller's accelerometer: a flood of events for nobody */
		else
			n++;
	}
	if (d)
		closedir(d);
	return n;
}

int main(int argc, char **argv)
{
	static uint8_t au[BS_SIZE - 0x1000];
	int lockfd, failed = 0, submitted_first = 0, i, shown_slot = -1, paused = 0, r, inputs[8], ninputs = 0;
	uint32_t next = 0, base = 0, n_in = 0;		/* base = first sample fed since the decoder (re)start */
	int64_t wall0 = 0, pause_pos = 0, last_pts = 0, shown = 0, dropped = 0, prev_audio = -1;
	int64_t last_present = 0;
#ifdef LUXPLAY_SOFTWARE
	unsigned skipped_samples = 0;
#endif

	signal(SIGPIPE, SIG_IGN);
	if (argc < 2)
		return fprintf(stderr, "usage: luxplay FILE.mp4\n"), 1;
	const char *logpath = getenv("LUXPLAY_LOG");
	progress_fd = open(logpath ? logpath : "/var/log/luxplay-last.log",
			   O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
#ifdef LUXPLAY_SOFTWARE
	playback_stage("opening MP4, CPU video and audio");
#else
	playback_stage("opening MP4, VE video");
#endif
	if ((r = mp4_open(argv[1])))
		return fprintf(stderr, "luxplay: %s: not an MP4 with H.264 video (%d)\n", argv[1], r), 1;
	fprintf(stderr, "luxplay: %s: %ux%u, %u frames, %lld s, audio %s\n", argv[1], mp.w, mp.h, mp.v.n,
		(long long)(vpts_ms(mp.v.n - 1) / 1000), mp.a.n ? "AAC" : "none");
	lockfd = open("/run/lxrx.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (lockfd < 0 || flock(lockfd, LOCK_EX | LOCK_NB))
		return perror("luxplay: video decoder lock"), 1;
	playback_stage("opening video output");
	if (open_video() < 0)
		return 1;
	playback_stage("video output ready");
	ninputs = open_input_devices(inputs, 8);
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
	atexit(restore);
	signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGHUP, on_signal);
	playback_stage("starting audio");
	audio_start(0);
	wall0 = now_ms();

	while (!quit) {
		struct input_event ev;
		int k, seek = 0;
		int64_t clock;

		for (k = 0; k < ninputs; k++)
			while (read(inputs[k], &ev, sizeof(ev)) == sizeof(ev)) {
				if (ev.type != EV_KEY || ev.value != 1)
					continue;
				if (ev.code == KEY_EXIT || ev.code == KEY_BACK || ev.code == KEY_ESC)
					quit = 1;
				else if (ev.code == KEY_OK || ev.code == KEY_PLAY || ev.code == KEY_PLAYPAUSE || ev.code == KEY_SPACE) {
					paused = !paused;
					if (paused) {
						pause_pos = last_pts;
						audio_stop();
					} else {
						audio_start(pause_pos);
						wall0 = now_ms() - pause_pos;
						prev_audio = -1;
					}
				} else if (ev.code == KEY_LEFT || ev.code == KEY_RIGHT) {
					seek = ev.code == KEY_RIGHT ? 10000 : -10000;
				}
			}
		if (seek) {
			int64_t tgt = last_pts + seek;

			next = keyframe_at(tgt < 0 ? 0 : tgt);
			base = next;
			n_in = 0;
			for (i = 0; i < qn; i++)
				video_release(q[i].slot);
			qn = 0;
			video_reset();
			shown_slot = -1;
			audio_stop();
			last_pts = vpts_ms(next);
			if (!paused)
				audio_start(last_pts);
			wall0 = now_ms() - last_pts;
			prev_audio = -1;
		}
		if (paused) {
			usleep(20000);
			continue;
		}
		/* keep a few decoded frames ready */
		if (qn < QMAX - 1 && next < mp.v.n) {
#ifdef LUXPLAY_SOFTWARE
			/* Relieve sustained CPU pressure before conversion or scaling. A sync
			 * sample can safely discard outstanding references without moving audio. */
			int64_t target_ms = now_ms() - wall0;
			int64_t lag = target_ms - vpts_ms(next);
			if (lag > 350) {
				uint32_t sync_sample = next;
				for (uint32_t j = next + 1; j < mp.v.n; j++) {
					if (!mp.v.s[j].key)
						continue;
					if (vpts_ms(j) > target_ms)
						break;
					sync_sample = j;
				}
				if (sync_sample > next) {
					skipped_samples += sync_sample - next;
#ifdef LUXPLAY_TEST_FB
					test_skips++;
#endif
					dropped += qn;
					video_reset();
					qn = 0;
					shown_slot = -1;
					base = next = sync_sample;
					n_in = 0;
					lag = target_ms - vpts_ms(next);
				}
			}
			video_codec->skip_frame = lag > 100 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
			video_codec->skip_loop_filter = lag > 60 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
#endif
			int len = mp4_sample(next, au, sizeof(au) - 0x200, n_in == 0);

			next++;
			n_in++;
			if (!submitted_first) {
				playback_stage("submitting first video sample");
				submitted_first = 1;
			}
			/* an empty sample is legal (the frame before it stays up): nothing to decode */
			if (len < 0 || (len > 0 && video_feed(au, len, n_in - 1) < 0)) {
				fprintf(stderr, "luxplay: stopping at sample %u\n", next - 1);
				failed = !quit;
				break;
			}
			/* receive output before sending the drain packet */
			while (qn < QMAX && (r = video_receive(&q[qn])) > 0)
				qn++;
			if (r < 0 || (next == mp.v.n && video_flush() < 0)) {
				failed = 1;
				break;
			}
			continue;
		}
		/* A final flush can produce more than QMAX B-frames. */
		while (qn < QMAX && (r = video_receive(&q[qn])) > 0)
			qn++;
		if (r < 0) {
			failed = 1;
			break;
		}
		if (!qn) {
			if (next >= mp.v.n)
				break;			/* end of file */
			continue;
		}
		/* master clock: the audio driver while a session plays, else the wall clock */
		clock = audio_clock_ms();
		int64_t now = now_ms();
		if (clock < 0 && au_s.running && prev_audio < 0 && !null_audio &&
		    now - wall0 - au_s.pts0_ms < 1500) {
			usleep(2000);
			continue;
		}
		if (clock >= 0 && clock != prev_audio) {
			prev_audio = clock;
			wall0 = now - clock;
		} else if (clock < 0 || now - wall0 - clock >= 250) {
			clock = now - wall0;	/* EOF or a stalled ALSA counter */
		}
		{
			int64_t pts = vpts_ms(base + q[0].decode_index);

			if (clock < pts) {
				usleep(pts - clock > 4 ? 3000 : 1000);
				continue;
			}
			last_pts = pts;
#ifdef LUXPLAY_SOFTWARE
			/* On a CPU too slow even for reference pictures, still display
			 * the latest decoded frame at least four times per second. */
			int omit_late = clock > pts + 80 && shown && (qn > 1 || next < mp.v.n) &&
				        now - last_present < 250;
#else
			int omit_late = clock > pts + 80 && qn > 1 && now - last_present < 100;
#endif
			if (omit_late) {	/* late: skip it */
				video_release(q[0].slot);
				dropped++;
			} else {
				if (video_show(&q[0]) < 0) {
					failed = 1;
					break;
				}
				last_present = now_ms();
				if (!shown)
					playback_stage("first frame presented");
				if (shown_slot >= 0)
					video_release(shown_slot);
				shown_slot = q[0].slot;
				shown++;
			}
			memmove(q, q + 1, (size_t)(qn - 1) * sizeof(q[0]));
			qn--;
		}
	}
	playback_stage("stopping audio");
	audio_stop();
	playback_stage(failed ? "playback failed" : "playback complete");
#ifdef LUXPLAY_SOFTWARE
	fprintf(stderr, "luxplay: CPU decode %lld ms, conversion %lld ms, framebuffer %lld ms"
			" for %u presentations, %u samples skipped to sync frames\n",
		(long long)decode_ms, (long long)convert_ms, (long long)copy_ms, paint_count, skipped_samples);
#endif
	fprintf(stderr, "luxplay: %lld frames shown, %lld dropped\n", (long long)shown, (long long)dropped);
	return failed;
}
#endif
