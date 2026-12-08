/* SPDX-License-Identifier: GPL-2.0-only */
/* lxrx: receiver core for LuxMIPS casting (see lxrx.h and README.md "Receiver core API").
 *
 * Video, H.264: the access unit is copied to 0x05401000, vfh264 builds the command queue, the
 * hardware decodes it (polled, ~4 ms at 720p) and its secondary scaler writes a vertically
 * flipped copy (the panel is upside down) to 0x06600000 + slot * frame_bytes, which the video
 * plane shows - exactly luxplay's path. Above 720p (1080p) the work area grows to
 * 0x05500000-0x06B00000 (a full High@4.2 DPB) and the scaler writes half-size copies
 * (1/2 x 1/2, flipped) to 0x06B00000; the display engine scales them up to the panel. Decoded frames go to the presenter thread, which flips the
 * plane at the frame's due time (at most one flip per refresh; a frame overtaken by a newer due
 * frame is dropped) and returns slots to the decoder once the engine has latched the next one.
 * Video, MJPEG: libjpeg-turbo straight into tiled YCbCr in the framebuffer memory (luxcast-rx's
 * fast writers), shown at once; the graphics layer is off meanwhile.
 * Audio: packets are queued with their pts; the audio thread decodes (PCM, AAC via faad2 fixed
 * point, Opus fixed point), and writes snd-vf320 directly in 256-frame periods (the 1024-frame
 * ring = 21 ms), keeping every sample's play time at pts + base + latency by dropping or
 * repeating single samples (small errors) or skipping / inserting silence (large ones).
 * Clock: base = smallest (arrival - pts) of the last ~4 s over both streams; due = pts + base +
 * latency; latency = decaying peak of (arrival - pts - base) + margin, per stream, the larger of
 * the two when `sync` is on. Integer only: the 74Kc has no FPU. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>
#ifndef LXRX_SIM
#include <sound/asound.h>
#include <sys/cachectl.h>
#endif
#include "vfh264.h"
#include "vplane.h"
#include "vplane_coef.h"
#include "vplane_coef_sharp.h"
#include "lxrx.h"
#include "lxscreen.h"
#include "lxui.h"
#include "../luxtempo.h"
#include "../luxsound.h"
#ifdef HAVE_AAC
#include "neaacdec.h"
#endif
#ifdef HAVE_OPUS
#include <opus.h>
#endif
#ifndef LXRX_SIM
#include "vfrt_audio_client.h"		/* clean_dev/linux_modern/vfrt: decode on the second CPU */
#endif
#ifdef HAVE_JPEG
#include <setjmp.h>
#include <jpeglib.h>
#endif

#include "../luxpadmap.h"
#ifndef LXRX_SIM
#include "../dma_window.h"		/* hw_map: the physical window must not be Linux RAM */
#endif

#define COEF_PHYS	0x05400000u
#define BS_PHYS		0x05401000u
#define BS_SIZE		0x000FF000u
#define WORK_PHYS	0x05A00000u
#define COPY_PHYS	0x06600000u
#define WORK_PHYS_HD	0x05500000u	/* >720p (1080p): 22 MiB DPB + 5 MiB 1/2x1/2 flipped copies */
#define COPY_PHYS_HD	0x06B00000u
#define MAP_PHYS	COEF_PHYS
#define MAP_END		0x07000000u
#define VIRT(p)		(r->mem + ((p) - MAP_PHYS))
#define VE(o)		r->ve[(o) / 4]
#define H(o)		r->ve[(0x200 + (o)) / 4]

#define QMAX		4		/* decoded frames waiting for their time */
#define AQMAX		96		/* audio packets waiting (~2 s of 20 ms frames) */
#define NB		8		/* clock window: NB buckets of 500 ms */
#define FPS_N		128

char lxrx_error[160];

struct pframe {
	int slot, buf;			/* H.264 decoder slot / MJPEG buffer (-1 = none) */
	uint32_t y, c;
	uint16_t w, h, crop_w, crop_h;	/* coded size and the visible window */
	int64_t pts, arrival;
};

struct apkt { int64_t pts, arrival; uint32_t len; uint8_t key; uint8_t data[]; };	/* also queued H.264 access units
								 * (key: the source's key frame after lxrx_video_resync) */
#define VQMAX		90		/* access units waiting to be decoded (1.5 s at 60 fps) */
#define DECODE_LEAD	14000		/* decode this long before the due time (hardware: 4-10 ms) */

struct lxrx {
	struct lxrx_opts o;
	int tempo;			/* percent (luxplay's speed): decoded sound through luxtempo.h */
	int memfd, lockfd;
	uint8_t *mem;
	volatile uint32_t *sys, *ve;
	pthread_mutex_t mu;		/* queues, clock, stats */
	pthread_cond_t cv;
	pthread_mutex_t pl_mu;		/* plane registers */
	volatile int stop;
	/* video */
	int vcodec;
	struct vfh264 *dec;
	struct vfh264_config cfg;
	int vw, vh;			/* size hint of the stream (display memory cap) */
	int hd_downscale;		/* >720p: hardware 1/2x1/2 secondary scaler + 22 MiB DPB */
	uint32_t work_phys, copy_phys, copy_y_bytes, copy_fb, copy_w, copy_h;
	int dec_fresh;			/* decoder (re)initialised: drop until an IDR decodes, or the key frame below */
	int key_next;			/* lxrx_video_resync(): the next access unit is a key frame */
	int key_armed;			/* that key frame decoded as an I-picture: key_index ends dec_fresh */
	uint32_t key_index;		/* ... when it leaves the decoder (leading pictures before it still go) */
	int64_t pts_of[32];		/* decode index -> pts */
	int screen_taken;
	struct pframe q[QMAX];
	int qn;
	struct pframe shown;
	int rel[64], nrel;		/* slots the presenter gave back */
	int plane_on, plane_w, plane_h, plane_cw, plane_ch;
	int screen_lost;
	pthread_t pth, ith, dth;
	int pth_on, ith_on, dth_on;
	struct apkt *vq[VQMAX];		/* H.264 jitter buffer (compressed) */
	int vqh, vqn;
	int file_clock, drain_requested, flushed, presenting;
	int lag_ema;			/* presenter: frame lateness, ms x16 */
	int reinit, reinit_w, reinit_h;	/* lxrx_video_start -> decoder thread */
	pthread_cond_t dcv;
	/* MJPEG */
	uint8_t *fbv;
	uint32_t fbphys, fblen, fbysz, fbcsz, fbfsz;
	int fbn, fbback, gma_saved;
	uint32_t gma_alpha;
	uint8_t *jrows[3];
	/* clock (all us) */
	int64_t bmin[NB], bstart, base;
	int bi, clk_valid;
	int32_t jring[2][256];		/* recent jitter samples (us) per stream: [0] video, [1] audio */
	int64_t jtime[2][256];
	int jn[2], ji[2];
	int64_t jv, ja, jt;		/* 90th percentile of the last 2 s, video / audio; last decay */
	int64_t lat_v, lat_a;		/* current buffers */
	/* audio */
	int acodec, arate, achan;
	uint8_t acfg[64];
	size_t acfg_len;
	struct apkt *aq[AQMAX];
	int aqh, aqn;
	pthread_t ath;
	int ath_on;
	volatile int astop;
	int a_queue_ms;
	/* stats */
	struct lxrx_stats st;
	int64_t fps_t[FPS_N];
	int fps_i;
	/* remote */
	int infd[8], ninfd;
	char inpath[8][24];
	int64_t back_down, info_until;
	int hud_on, info_hold;
	char hud_text[256];
};

int64_t lxrx_now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void sleep_us(int64_t us)
{
	struct timespec t;

	if (us <= 0)
		return;
	t.tv_sec = (time_t)(us / 1000000);
	t.tv_nsec = (long)(us % 1000000) * 1000;
	nanosleep(&t, NULL);
}

static void emit(struct lxrx *r, int type, int64_t pts, int key)
{
	struct lxrx_event e = { type, pts, lxrx_now_us(), key };

	if (r->o.event)
		r->o.event(r->o.event_arg, &e);
}

void lxrx_opts_default(struct lxrx_opts *o)
{
	memset(o, 0, sizeof(*o));
	o->latency_ms = -1;
	o->sync = 1;
}

/* ---------------------------------------------------------------- clock */
static void clk_add(struct lxrx *r, int64_t pts, int64_t arrival, int audio)
{
	int64_t d = arrival - pts, j;
	int i;

	if (r->file_clock) {
		r->base = 0;
		r->clk_valid = 1;
		r->lat_a = r->lat_v = (r->o.latency_ms >= 0 ? r->o.latency_ms : 120) * 1000LL;
		r->st.latency_ms = (int)(r->lat_v / 1000);
		r->st.jitter_ms = 0;
		return;
	}
	if (!r->clk_valid) {
		for (i = 0; i < NB; i++)
			r->bmin[i] = d;
		r->bstart = arrival;
		r->jt = arrival;
		r->clk_valid = 1;
	}
	if (arrival - r->bstart >= 500000) {
		r->bi = (r->bi + 1) % NB;
		r->bmin[r->bi] = d;
		r->bstart = arrival;
	} else if (d < r->bmin[r->bi]) {
		r->bmin[r->bi] = d;
	}
	r->base = r->bmin[0];
	for (i = 1; i < NB; i++)
		if (r->bmin[i] < r->base)
			r->base = r->bmin[i];
	/* Jitter = arrival - pts - base. The buffer follows its 90th percentile over the last 2 s: a
	 * Wi-Fi retransmission stall (100 ms - 1 s on the shared network) makes a few frames late instead
	 * of holding every frame back for seconds. Rises at once, falls 1 ms per 100 ms. */
	j = d - r->base;
	if (j > 400000)
		j = 400000;
	{
		int k = audio ? 1 : 0, n, i2, cnt = 0;
		int32_t tmp[256], p90;

		r->jring[k][r->ji[k]] = (int32_t)j;
		r->jtime[k][r->ji[k]] = arrival;
		r->ji[k] = (r->ji[k] + 1) % 256;
		if (r->jn[k] < 256)
			r->jn[k]++;
		n = r->jn[k];
		for (i2 = 0; i2 < n; i2++)
			if (arrival - r->jtime[k][i2] <= 2000000)
				tmp[cnt++] = r->jring[k][i2];
		{	/* quickselect the 90th percentile */
			int lo = 0, hi = cnt - 1, want = cnt * 9 / 10;

			while (lo < hi) {
				int32_t piv = tmp[(lo + hi) / 2];
				int a = lo, b = hi;

				while (a <= b) {
					while (tmp[a] < piv) a++;
					while (tmp[b] > piv) b--;
					if (a <= b) { int32_t t2 = tmp[a]; tmp[a] = tmp[b]; tmp[b] = t2; a++; b--; }
				}
				if (want <= b) hi = b; else if (want >= a) lo = a; else break;
			}
			p90 = cnt ? tmp[want] : 0;
		}
		while (arrival - r->jt >= 100000) {
			if (r->jv > 1000) r->jv -= 1000;
			if (r->ja > 1000) r->ja -= 1000;
			r->jt += 100000;
		}
		if (k && p90 > r->ja)
			r->ja = p90;
		if (!k && p90 > r->jv)
			r->jv = p90;
	}
	if (r->o.latency_ms >= 0) {
		r->lat_v = r->lat_a = (int64_t)r->o.latency_ms * 1000;
	} else {
		r->lat_v = r->jv + 4000;
		r->lat_a = r->ja + 12000;
		if (r->lat_a < 30000)
			r->lat_a = 30000;	/* ALSA period + scheduling */
		/* a bad Wi-Fi minute: rather some late frames than a quarter-second lag on everything */
		if (r->lat_v > 150000)
			r->lat_v = 150000;
		if (r->lat_a > 180000)
			r->lat_a = 180000;
	}
	if (r->o.sync && r->acodec && r->lat_a > r->lat_v)
		r->lat_v = r->lat_a;
	if (r->o.sync && r->lat_v > r->lat_a && r->acodec)
		r->lat_a = r->lat_v;
	r->st.latency_ms = (int)(r->lat_v / 1000);
	r->st.jitter_ms = (int)((r->jv > r->ja ? r->jv : r->ja) / 1000);
}

/* ---------------------------------------------------------------- hardware (or its simulation) */
#ifdef LXRX_SIM
static uint32_t sim_ve[0x400], sim_sys[0x400], sim_de[0x400];
#endif

static int hw_map(struct lxrx *r)
{
#ifdef LXRX_SIM
	r->mem = calloc(1, MAP_END - MAP_PHYS);
	r->ve = sim_ve;
	r->sys = sim_sys;
	vp_de = sim_de;
	return r->mem ? 0 : -1;
#else
	if (!lux_dma_window_free(MAP_PHYS, MAP_END)) {
		fprintf(stderr, "lxrx: decoder memory overlaps Linux RAM or cannot be verified\n");
		return -1;
	}
	r->memfd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (r->memfd < 0)
		return -1;
	r->sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, r->memfd, 0x18800000);
	r->ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, r->memfd, 0x18802000);
	vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, r->memfd, VP_DE_PHYS);
	r->mem = mmap(NULL, MAP_END - MAP_PHYS, PROT_READ | PROT_WRITE, MAP_SHARED, r->memfd, MAP_PHYS);
	if ((void *)r->sys == MAP_FAILED || (void *)r->ve == MAP_FAILED || (void *)vp_de == MAP_FAILED || r->mem == MAP_FAILED)
		return -1;
	return 0;
#endif
}

/* the engine latches the plane at vsync; the simulation does it at the next 60 Hz edge */
static uint32_t active_y(void)
{
#ifdef LXRX_SIM
	int64_t now = lxrx_now_us(), next = (now / 16667 + 1) * 16667;

	sleep_us(next - now);
	sim_de[0x964 / 4] = sim_de[0x164 / 4];
	sim_de[0x990 / 4] = sim_de[0x190 / 4];
#endif
	return vp_active_y();
}

static void stop_engine(struct lxrx *r)
{
	volatile uint8_t *rst = (volatile uint8_t *)&r->sys[0x80 / 4];

	*rst |= 0x02;
	usleep(50);
	*rst &= (uint8_t)~0x02;
	VE(0x00) = 1;
}

static int scaler_hook(void *arg, const struct vfh264_picture *pic, struct vfh264_reg_write *w, int max)
{
	struct lxrx *r = arg;
	if (max < 4)
		return 0;
	if (r->hd_downscale) {
		uint32_t y = r->copy_phys + (uint32_t)pic->slot * r->copy_fb;
		w[0] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x30, y };
		w[1] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x34, y + r->copy_y_bytes };
		w[2] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x00, r->copy_w };
		w[3] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x04, 0x18005555u };	/* vflip + 1/2x1/2 */
		return 4;
	}
	uint32_t y = r->copy_phys + (uint32_t)pic->slot * r->dec->frame_bytes;
	w[0] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x30, y };			/* copy Y */
	w[1] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x34, y + r->dec->y_bytes };	/* copy CbCr */
	w[2] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x00, pic->width };		/* 1:1 */
	w[3] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x04, 0x18000000u };		/* vertical flip */
	return 4;
}

/* ---------------------------------------------------------------- screen and plane */
static void plane_off(struct lxrx *r)
{
	pthread_mutex_lock(&r->pl_mu);
	if (r->plane_on && !r->o.no_screen)
		vp_off();
	r->plane_on = 0;
	pthread_mutex_unlock(&r->pl_mu);
}

static int take_screen(struct lxrx *r)
{
	if (r->o.no_screen || r->screen_taken)
		return 0;
	if (!lxs_held() && lxs_take()) {
		snprintf(lxrx_error, sizeof(lxrx_error), "%s", lxs_err);
		return -1;
	}
	lxs_fill(0);				/* transparent: the plane shows through (also hides a PIN screen) */
	r->screen_taken = 1;
	return 0;
}

/* show frame f: program the plane on the first frame or a size change, else page flip; then wait
 * until the engine fetches it (<= one refresh) */
static void present(struct lxrx *r, const struct pframe *f)
{
	int i;

	if (r->o.no_screen || r->screen_lost)
		return;
	pthread_mutex_lock(&r->pl_mu);
	if (!r->plane_on || r->plane_w != f->w || r->plane_h != f->h || r->plane_cw != f->crop_w || r->plane_ch != f->crop_h) {
		unsigned dw = LXS_W, dh = LXS_H;

		if ((unsigned)f->crop_w * LXS_H > (unsigned)f->crop_h * LXS_W)	/* letterbox / pillarbox */
			dh = (unsigned)f->crop_h * LXS_W / f->crop_w & ~1u;
		else
			dw = (unsigned)f->crop_w * LXS_H / f->crop_h & ~1u;
		if (vp_coef_sharp_on())	/* the scaler's taps for this ratio (vplane_coef_sharp.h) */
			vp_coef_scaler(VIRT(COEF_PHYS), f->w, f->crop_h, dw, dh, 2);
		vp_show(f->y, f->c, COEF_PHYS, f->w, f->crop_h, (LXS_W - dw) / 2, (LXS_H - dh) / 2, dw, dh);
		r->plane_on = 1;
		r->plane_w = f->w; r->plane_h = f->h; r->plane_cw = f->crop_w; r->plane_ch = f->crop_h;
	} else {
		vp_flip(f->y, f->c);
	}
	pthread_mutex_unlock(&r->pl_mu);
	for (i = 0; i < 40 && active_y() != f->y; i++)
		usleep(1000);
}

static void give_back(struct lxrx *r, const struct pframe *f)	/* mu held */
{
	if (f->slot >= 0 && r->nrel < 64)
		r->rel[r->nrel++] = f->slot;
}

static void *presenter(void *arg)
{
	struct lxrx *r = arg;

	pthread_mutex_lock(&r->mu);
	while (!r->stop) {
		struct pframe f;
		int64_t now, due;

		if (!r->qn) {
			pthread_cond_wait(&r->cv, &r->mu);
			continue;
		}
		now = lxrx_now_us();
		/* a newer frame is already due: the older one would only cost a refresh */
		while (r->qn >= 2 && r->q[1].pts + r->base + r->lat_v - 4000 <= now) {
			give_back(r, &r->q[0]);
			emit(r, LXRX_EV_DROPPED, r->q[0].pts, 0);
			r->st.v_dropped++;
			memmove(r->q, r->q + 1, (size_t)(r->qn - 1) * sizeof(r->q[0]));
			r->qn--;
		}
		due = r->q[0].pts + r->base + r->lat_v;
		if (due - 4000 > now) {			/* flip ~4 ms early: it shows at the next vsync */
			int64_t w = due - 4000 - now;

			pthread_mutex_unlock(&r->mu);
			sleep_us(w > 5000 ? 5000 : w);
			pthread_mutex_lock(&r->mu);
			continue;
		}
		f = r->q[0];
		memmove(r->q, r->q + 1, (size_t)(r->qn - 1) * sizeof(r->q[0]));
		r->qn--;
		r->presenting = 1;
		{	/* a frame the decoder delivered after its time is shown late: the picture trails the sound */
			int lag = (int)((now - due) / 1000);

			if (lag < 0) lag = 0;
			r->lag_ema += (lag * 16 - r->lag_ema) / 8;
			r->st.v_lag_ms = r->lag_ema / 16;
			if (lag > r->st.v_lag_max_ms) r->st.v_lag_max_ms = lag;
		}
		if (r->file_clock)
			pthread_cond_signal(&r->dcv);
		pthread_mutex_unlock(&r->mu);
		present(r, &f);
		now = lxrx_now_us();
		emit(r, LXRX_EV_SHOWN, f.pts, 0);
		pthread_mutex_lock(&r->mu);
		if (r->shown.slot >= 0)
			give_back(r, &r->shown);
		r->shown = f;
		r->presenting = 0;
		pthread_cond_signal(&r->dcv);
		r->st.v_shown++;
		r->st.last_shown_pts = f.pts;
		r->st.last_shown_t = now;
		r->fps_t[r->fps_i++ % FPS_N] = now;
	}
	pthread_mutex_unlock(&r->mu);
	return NULL;
}

/* ---------------------------------------------------------------- H.264 */
static void vq_clear(struct lxrx *r)	/* mu held: drop the queued access units */
{
	while (r->vqn) {
		free(r->vq[r->vqh]);
		r->vqh = (r->vqh + 1) % VQMAX;
		r->vqn--;
	}
}

static void drain_releases(struct lxrx *r)
{
	pthread_mutex_lock(&r->mu);
	while (r->nrel)
		vfh264_release(r->dec, r->rel[--r->nrel]);
	pthread_mutex_unlock(&r->mu);
}

/* The previous geometry owns the displayed slot until scanout stops. Only
 * the decoder thread can enqueue more pictures while the layout is retired. */
static int retire_h264_layout(struct lxrx *r)
{
	struct vfh264_frame unused;
	pthread_mutex_lock(&r->mu);
	while (r->qn) {
		give_back(r, &r->q[--r->qn]);
		r->st.v_dropped++;
	}
	while (r->presenting && !r->stop)
		pthread_cond_wait(&r->dcv, &r->mu);
	if (r->stop || r->reinit) {
		pthread_mutex_unlock(&r->mu);
		return -1;
	}
	if (!r->o.no_screen && r->shown.slot >= 0) {
		plane_off(r);
#ifdef LXRX_SIM
		active_y();			/* advance the simulated display to its next refresh */
#endif
		int64_t until = lxrx_now_us() + 60000;
		while (VP_RD(0x990) & (1u << 21)) {	/* active main-picture enable */
			if (lxrx_now_us() >= until) {
				pthread_mutex_unlock(&r->mu);
				snprintf(lxrx_error, sizeof(lxrx_error), "h264: old scanout still active");
				return -1;
			}
			usleep(500);
		}
	}
	give_back(r, &r->shown);
	r->shown.slot = -1;
	while (r->nrel)
		vfh264_release(r->dec, r->rel[--r->nrel]);
	pthread_mutex_unlock(&r->mu);
	while (vfh264_get_output(r->dec, &unused))
		vfh264_release(r->dec, unused.slot);
	return 0;
}

static int dec_init(struct lxrx *r, int w, int h)
{
	uint32_t wmb = ((uint32_t)w + 15) / 16, hb2 = (((uint32_t)h + 15) / 16 + 1) / 2;
	uint32_t fb = (wmb * 512 * hb2 + wmb * 512 * ((hb2 + 1) / 2) + 0xfff) & ~0xfffu;

	memset(&r->cfg, 0, sizeof(r->cfg));
	r->hd_downscale = (w > 0 && h > 0 && (uint64_t)w * (uint64_t)h > 1280ULL * 720ULL);
	if (r->hd_downscale) {
		uint32_t cw = (((uint32_t)w >> 1) + 15u) & ~15u;
		uint32_t ch = (((uint32_t)h >> 1) + 15u) & ~15u;
		uint32_t cwmb = cw / 16u, chb2 = (ch / 16u + 1u) / 2u;
		r->copy_w = cw;
		r->copy_h = ch;
		r->copy_y_bytes = cwmb * 512u * chb2;
		r->copy_fb = (r->copy_y_bytes + cwmb * 512u * ((chb2 + 1u) / 2u) + 0xfffu) & ~0xfffu;
		r->work_phys = WORK_PHYS_HD;
		r->copy_phys = COPY_PHYS_HD;
	} else {
		r->copy_w = (uint32_t)w;
		r->copy_h = (uint32_t)h;
		r->copy_y_bytes = wmb * 512 * hb2;
		r->copy_fb = fb;
		r->work_phys = WORK_PHYS;
		r->copy_phys = COPY_PHYS;
	}
	r->cfg.work_phys = r->work_phys;
	r->cfg.work_size = r->copy_phys - r->work_phys;
	r->cfg.queue_virt = VIRT(r->work_phys);
	r->cfg.scale_en = 1;
	r->cfg.hook = scaler_hook;
	r->cfg.hook_arg = r;
	if (w > 0 && h > 0 && r->copy_fb > 0) {		/* the flipped copies must fit [copy_phys, MAP_END) */
		r->cfg.max_slots = (int)((MAP_END - r->copy_phys) / r->copy_fb);
		if (r->cfg.max_slots > VFH264_MAX_SLOTS)
			r->cfg.max_slots = VFH264_MAX_SLOTS;
	}
	if (vfh264_init(r->dec, &r->cfg))
		return -1;
	memset(VIRT(r->work_phys), 0, 0x200000);
	r->dec_fresh = 1;
	r->key_armed = 0;
	return 0;
}

static void queue_h264_output(struct lxrx *r, int64_t arrival)
{
	struct vfh264_frame fr;

	while (vfh264_get_output(r->dec, &fr)) {
		struct pframe f;

		f.slot = fr.slot;
		f.buf = -1;
		if (r->hd_downscale) {
			f.y = r->copy_phys + (uint32_t)fr.slot * r->copy_fb;
			f.c = f.y + r->copy_y_bytes;
			f.w = (int)r->copy_w;
			f.h = (int)r->copy_h;
			f.crop_w = fr.crop_w >> 1;
			f.crop_h = fr.crop_h >> 1;
		} else {
			f.y = r->copy_phys + (uint32_t)fr.slot * r->dec->frame_bytes;
			f.c = f.y + r->dec->y_bytes;
			f.w = fr.width;
			f.h = fr.height;
			f.crop_w = fr.crop_w;
			f.crop_h = fr.crop_h;
		}
		uint32_t last = r->dec->decode_count - 1;
		f.pts = r->pts_of[(last - fr.decode_index < 32 ? fr.decode_index : last) % 32];
		f.arrival = arrival;
		if (r->dec_fresh && r->key_armed && fr.decode_index == r->key_index)
			r->dec_fresh = r->key_armed = 0;	/* the source's key frame: show from here */
		if (fr.error || r->dec_fresh) {
			vfh264_release(r->dec, fr.slot);
			continue;
		}
		pthread_mutex_lock(&r->mu);
		while (r->file_clock && r->qn >= 2 && !r->stop && !r->reinit)
			pthread_cond_wait(&r->dcv, &r->mu);
		if (r->stop || r->reinit) {
			pthread_mutex_unlock(&r->mu);
			vfh264_release(r->dec, fr.slot);
			continue;
		}
		if (r->qn == QMAX) {		/* presenter far behind: drop the oldest */
			give_back(r, &r->q[0]);
			r->st.v_dropped++;
			memmove(r->q, r->q + 1, (QMAX - 1) * sizeof(r->q[0]));
			r->qn--;
		}
		r->q[r->qn++] = f;
		pthread_cond_signal(&r->cv);
		pthread_mutex_unlock(&r->mu);
	}
}

static int h264_frame(struct lxrx *r, const uint8_t *au, size_t len, int64_t pts, int64_t arrival, int key)
{
	struct vfh264_picture pic;
	uint32_t st0, st1, cnt;
	int64_t t0;
	int rc, k, done = 0, err;

	if (len + 0x200 > BS_SIZE)
		return -1;
	drain_releases(r);
	memcpy(VIRT(BS_PHYS), au, len);
	memset(VIRT(BS_PHYS) + len, 0, 0x200);
	rc = vfh264_decode_au(r->dec, au, len, BS_PHYS, &pic);
	if (rc == VFH264_ERR_NOPIC)
		return 1;
	if (rc == VFH264_ERR_NOSLOT && pic.width) {
		if (retire_h264_layout(r))
			return -1;
		/* Keep parsed parameter sets, including those from a separate AU,
		 * and submit the very first picture at the new dimensions again. */
		rc = vfh264_decode_au(r->dec, au, len, BS_PHYS, &pic);
	}
	if (rc == VFH264_ERR_NOSLOT) {		/* the presenter still holds frames: wait for vsync/release */
		for (k = 0; k < 250 && rc == VFH264_ERR_NOSLOT && !r->stop; k++) {
			usleep(2000);
			drain_releases(r);
			rc = vfh264_decode_au(r->dec, au, len, BS_PHYS, &pic);
		}
	}
	if (rc) {
		snprintf(lxrx_error, sizeof(lxrx_error), "h264: %s", vfh264_strerror(rc));
		if (rc == VFH264_ERR_NOREF || rc == VFH264_ERR_BITSTREAM)
			dec_init(r, r->vw, r->vh);		/* wait for the next IDR on a clean decoder */
		return -1;
	}
	uint32_t cfb = r->hd_downscale ? r->copy_fb : r->dec->frame_bytes;
	if ((uint32_t)(pic.slot + 1) * cfb > MAP_END - r->copy_phys) {
		snprintf(lxrx_error, sizeof(lxrx_error), "h264: %ux%u needs more display memory", pic.width, pic.height);
		vfh264_picture_done(r->dec, 1);
		return -1;
	}
	r->pts_of[pic.decode_index % 32] = pts;
	for (k = 0; k < pic.n_direct; k++)
		VE(pic.direct[k].addr - 0x18802000u) = pic.direct[k].value;
	VE(0x00) = 1;
	VE(0x04) = 0;
	VE(0xc0) = (pic.queue_phys & 0x0fffff00u) | 0x10000000u;
	VE(0xc4) = pic.records;
	t0 = lxrx_now_us();
	VE(0xc8) = 1;
#ifdef LXRX_SIM
	VE(0xcc) = 1;
	H(0x8c) = pic.mbs;
#endif
	for (;;) {
		if (VE(0xcc) & 1) {
			done = 1;
			break;
		}
		if (lxrx_now_us() - t0 > 500000)
			break;
		sleep_us(250);
	}
	r->st.decode_us = (int)(lxrx_now_us() - t0);
	st0 = H(0x88);
	VE(0xc0) = 0;
	H(0x88) = 7;
	VE(0xcc) = 1;
	st1 = H(0x88);
	cnt = H(0x8c) & 0xffff;
#ifdef LXRX_SIM
	st0 = st1 = 0;
#endif
	err = !done || ((st0 | st1) & 2) || 2 * cnt < pic.mbs;
	if (err)
		stop_engine(r);
	vfh264_picture_done(r->dec, err);
	if (err) {
		snprintf(lxrx_error, sizeof(lxrx_error), "h264: hardware error (state %x/%x, %u of %u MBs)", st0, st1, cnt, pic.mbs);
		r->st.v_errors++;
		emit(r, LXRX_EV_DECODE_ERROR, pts, 0);
	}
	if (pic.idr)
		r->dec_fresh = 0;
	/* A key frame that is not an IDR (open-GOP films: every key frame after the first) also
	 * starts a clean picture: a new session at a later place (seek, new speed) waited for an
	 * IDR that never came and showed nothing. The pictures decoded after it but shown before
	 * it may refer to what came before: they are dropped until it is output. */
	if (key && !err && r->dec_fresh && (pic.type == 'I' || pic.type == 'i')) {
		r->key_armed = 1;
		r->key_index = pic.decode_index;
	}
	r->st.width = pic.width;
	r->st.height = pic.height;
	queue_h264_output(r, arrival);
	return err ? -1 : 0;
}

/* The jitter buffer holds compressed access units: an AU is decoded DECODE_LEAD before it is due,
 * so the buffer can be as long as the network needs while only a frame or two hold decoder slots. */
static void *decoder_main(void *arg)
{
	struct lxrx *r = arg;

	pthread_mutex_lock(&r->mu);
	while (!r->stop) {
		struct apkt *p;
		int64_t now = lxrx_now_us(), due;

		if (r->reinit) {
			int w = r->reinit_w, h = r->reinit_h;

			r->reinit = 0;
			pthread_mutex_unlock(&r->mu);
			dec_init(r, w, h);
			pthread_mutex_lock(&r->mu);
			continue;
		}
		if (!r->vqn) {
			if (r->drain_requested && !r->flushed) {
				pthread_mutex_unlock(&r->mu);
				vfh264_flush(r->dec);
				queue_h264_output(r, now);
				pthread_mutex_lock(&r->mu);
				r->flushed = 1;
				continue;
			}
			pthread_cond_wait(&r->dcv, &r->mu);
			continue;
		}
		p = r->vq[r->vqh];
		due = p->pts + r->base + r->lat_v;
		/* Keep compressed AUs in vq[] instead of occupying scarce 1080p DPB slots hundreds of ms early. */
		int64_t lead_us = r->hd_downscale ? 45000 : DECODE_LEAD;
		if ((!r->file_clock || (r->hd_downscale && r->qn >= 1)) && due - lead_us > now && r->vqn < VQMAX - 4) {
			int64_t w = due - lead_us - now;

			pthread_mutex_unlock(&r->mu);
			sleep_us(w > 4000 ? 4000 : w);
			pthread_mutex_lock(&r->mu);
			continue;
		}
		r->vqh = (r->vqh + 1) % VQMAX;
		r->vqn--;
		pthread_mutex_unlock(&r->mu);
		if (h264_frame(r, p->data, p->len, p->pts, p->arrival, p->key) < 0 && lxrx_error[0]) {
			fprintf(stderr, "lxrx: %s (access unit of %u bytes at %lld ms: %02x %02x %02x %02x %02x %02x %02x %02x)\n",
				lxrx_error, p->len, (long long)(p->pts / 1000), p->data[0], p->data[1], p->data[2],
				p->data[3], p->data[4], p->data[5], p->data[6], p->data[7]);
			lxrx_error[0] = 0;
		}
		free(p);
		pthread_mutex_lock(&r->mu);
	}
	vq_clear(r);
	pthread_mutex_unlock(&r->mu);
	return NULL;
}

/* ---------------------------------------------------------------- MJPEG (software, shown at once) */
#ifdef HAVE_JPEG
struct jerr { struct jpeg_error_mgr pub; jmp_buf jump; };
static void jpeg_fail(j_common_ptr cinfo) { longjmp(((struct jerr *)cinfo->err)->jump, 1); }

static int mjpeg_setup(struct lxrx *r, unsigned w, unsigned h)
{
	unsigned wmb = vp_wmb(w), k;

	r->fbysz = (uint32_t)((vp_plane_size(w, h) + 0xfff) & ~(size_t)0xfff);
	r->fbcsz = (uint32_t)((vp_plane_size(w, (h + 1) / 2) + 0xfff) & ~(size_t)0xfff);
	r->fbfsz = r->fbysz + r->fbcsz;
	if (!r->fbv && lxs_fbmem(&r->fbphys, &r->fblen, &r->fbv))
		return -1;
	r->fbn = (int)((r->fblen - 0x1000) / r->fbfsz);
	if (r->fbn < 2)
		return -1;
	if (r->fbn > 3)
		r->fbn = 3;
	for (k = 0; k < 3; k++) {
		free(r->jrows[k]);
		r->jrows[k] = aligned_alloc(32, (size_t)16 * wmb * 16);
		if (!r->jrows[k])
			return -1;
	}
	for (k = 0; k < (unsigned)r->fbn; k++) {
		memset(r->fbv + k * r->fbfsz, 0x10, r->fbysz);
		memset(r->fbv + k * r->fbfsz + r->fbysz, 0x80, r->fbcsz);
	}
	memcpy(r->fbv + r->fbn * r->fbfsz, vplane_coef, sizeof(vplane_coef));
#ifndef LXRX_SIM
	cacheflush(r->fbv, (int)r->fblen, DCACHE);
#endif
	if (!r->gma_saved && !r->o.no_screen) {
		r->gma_alpha = VP_RD(0x308);
		r->gma_saved = 1;
	}
	r->fbback = 0;
	return 0;
}

/* JPEG (4:2:0) -> tiled Y and CbCr, bottom-up; any width (rows are padded to whole macroblocks) */
static int jpeg_tiles(struct lxrx *r, const uint8_t *data, size_t size, uint8_t *yp, uint8_t *cp, unsigned *pw, unsigned *ph)
{
	struct jpeg_decompress_struct d;
	struct jerr err;
	JSAMPROW yr[16], ur[8], vr[8];
	JSAMPARRAY planes[3] = { yr, ur, vr };
	unsigned w, h, wmb, cw, k;

	d.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = jpeg_fail;
	if (setjmp(err.jump)) {
		jpeg_destroy_decompress(&d);
		return -1;
	}
	jpeg_create_decompress(&d);
	jpeg_mem_src(&d, data, (unsigned long)size);
	jpeg_read_header(&d, TRUE);
	d.raw_data_out = TRUE;
	d.dct_method = JDCT_IFAST;
	jpeg_start_decompress(&d);
	w = d.output_width;
	h = d.output_height;
	if (d.num_components != 3 || d.comp_info[0].h_samp_factor != 2 || d.comp_info[0].v_samp_factor != 2 ||
	    d.comp_info[1].h_samp_factor != 1 || d.comp_info[1].v_samp_factor != 1 || w != *pw || h != *ph) {
		*pw = w;
		*ph = h;
		jpeg_destroy_decompress(&d);
		return -2;			/* size or sampling changed: caller re-sets up */
	}
	wmb = vp_wmb(w);
	cw = wmb * 16;
	for (k = 0; k < 16; k++)
		yr[k] = r->jrows[0] + (size_t)k * cw;
	for (k = 0; k < 8; k++) {
		ur[k] = r->jrows[1] + (size_t)k * (cw / 2);
		vr[k] = r->jrows[2] + (size_t)k * (cw / 2);
	}
	while (d.output_scanline < h) {
		unsigned y = d.output_scanline;

		jpeg_read_raw_data(&d, planes, 16);
		if (!(h & 7) && y + 16 <= h) {
			for (k = 0; k < 16; k += 4) {
				const uint8_t *const rr[4] = { yr[k + 3], yr[k + 2], yr[k + 1], yr[k] };

				vp_put_y4(yp, wmb, h - 4 - (y + k), rr);
			}
			for (k = 0; k < 8; k += 4) {
				const uint8_t *const u4[4] = { ur[k + 3], ur[k + 2], ur[k + 1], ur[k] };
				const uint8_t *const v4[4] = { vr[k + 3], vr[k + 2], vr[k + 1], vr[k] };

				vp_put_c4(cp, wmb, h / 2 - 4 - (y / 2 + k), u4, v4);
			}
			continue;
		}
		for (k = 0; k < 16 && y + k < h; k++)
			vp_put_y_row(yp, wmb, h - 1 - (y + k), yr[k], 0);
		for (k = 0; k < 8 && y / 2 + k < (h + 1) / 2; k++)
			vp_put_c_row(cp, wmb, (h + 1) / 2 - 1 - (y / 2 + k), ur[k], vr[k], 0);
	}
	jpeg_finish_decompress(&d);
	jpeg_destroy_decompress(&d);
	return 0;
}

static int mjpeg_frame(struct lxrx *r, const uint8_t *data, size_t len, int64_t pts)
{
	unsigned w = (unsigned)r->st.width, h = (unsigned)r->st.height;
	uint8_t *base;
	struct pframe f;
	int rc, k;

	if (!r->fbn && w && mjpeg_setup(r, w, h))
		return -1;
	for (k = 0; k < 2; k++) {
		if (!r->fbn) {			/* only reads the size (always "changed" from 0x0) */
			w = h = 0;
			rc = jpeg_tiles(r, data, len, NULL, NULL, &w, &h);
		} else {
			uint32_t yphys = r->fbphys + (uint32_t)r->fbback * r->fbfsz;
			int spin = 0;

			while (r->plane_on && active_y() == yphys && spin++ < 40)
				;			/* on screen until the last flip latched */
			base = r->fbv + (size_t)r->fbback * r->fbfsz;
			rc = jpeg_tiles(r, data, len, base, base + r->fbysz, &w, &h);
		}
		if (rc != -2)
			break;
		if (w < 16 || h < 16 || w > 2048 || h > 2048)
			return -1;
		r->st.width = (int)w;
		r->st.height = (int)h;
		r->fbn = 0;
		if (mjpeg_setup(r, w, h))
			return -1;
	}
	if (rc) {
		r->st.v_errors++;
		return -1;
	}
#ifndef LXRX_SIM
	cacheflush(r->fbv + (size_t)r->fbback * r->fbfsz, (int)r->fbfsz, DCACHE);
#endif
	f.slot = -1;
	f.buf = r->fbback;
	f.y = r->fbphys + (uint32_t)r->fbback * r->fbfsz;
	f.c = f.y + r->fbysz;
	f.w = (uint16_t)w;
	f.h = (uint16_t)h;
	f.crop_w = (uint16_t)w;
	f.crop_h = (uint16_t)h;
	f.pts = pts;
	if (!r->o.no_screen && !r->plane_on) {
		pthread_mutex_lock(&r->pl_mu);
		vp_graphics(0);			/* our frames live in its memory */
		pthread_mutex_unlock(&r->pl_mu);
	}
	present(r, &f);
	r->fbback = (r->fbback + 1) % r->fbn;
	pthread_mutex_lock(&r->mu);
	r->st.v_shown++;
	r->st.last_shown_pts = pts;
	r->st.last_shown_t = lxrx_now_us();
	r->fps_t[r->fps_i++ % FPS_N] = r->st.last_shown_t;
	pthread_mutex_unlock(&r->mu);
	emit(r, LXRX_EV_SHOWN, pts, 0);
	return 0;
}
#endif

/* ---------------------------------------------------------------- audio output */
struct aout {
	int pcm, ctl, tty;
	int null;			/* LXRX_NULL_AUDIO=1 (tests: silent) or the host simulation */
	int64_t written;		/* frames */
	uint64_t non_silent_writes;
	int64_t sim_t0;
	unsigned xruns;
};

/* a sink that consumes 48 kHz in real time with a 1024-frame "ring", like snd-vf320 */
static int64_t null_delay(struct aout *a)	/* frames not yet played */
{
	int64_t played;

	if (!a->sim_t0)
		return a->written;
	played = (lxrx_now_us() - a->sim_t0) * 48 / 1000;
	if (played > a->written) {		/* underrun: the ring ran dry */
		a->xruns++;
		a->sim_t0 = lxrx_now_us() - a->written * 1000 / 48;
		played = a->written;
	}
	return a->written - played;
}
static int null_write(struct aout *a, const int16_t *s, unsigned frames)
{
	(void)s;
	while (null_delay(a) + frames > 1024)
		sleep_us(1000);
	a->written += frames;
	if (!a->sim_t0 && a->written >= 512)
		a->sim_t0 = lxrx_now_us();
	return 0;
}

#ifdef LXRX_SIM
static int aout_open(struct aout *a) { memset(a, 0, sizeof(*a)); a->pcm = -1; a->null = 1; return 0; }
static int64_t aout_delay(struct aout *a) { return null_delay(a); }
static int aout_write(struct aout *a, const int16_t *s, unsigned frames) { return null_write(a, s, frames); }
static void aout_close(struct aout *a) { (void)a; }
#else
static int companion_open(void)
{
	struct termios t;
	int fd = open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return -1;
	if (tcgetattr(fd, &t)) {
		close(fd);
		return -1;
	}
	cfmakeraw(&t);
	t.c_iflag = 0;
	t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS | HUPCL);
	t.c_cflag |= CS8 | CLOCAL | CREAD;
	cfsetispeed(&t, B115200);
	cfsetospeed(&t, B115200);
	if (tcsetattr(fd, TCSANOW, &t)) {
		close(fd);
		return -1;
	}
	tcflush(fd, TCIFLUSH);
	return fd;
}

/* AC6955F frame: ac 69 size16 id=0 cmd len payload sum16 (vf-play.c); the reply is ignored */
static void companion_send(int fd, uint8_t cmd, uint8_t value)
{
	uint8_t f[10] = { 0xac, 0x69, 10, 0, 0, cmd, 1, value, 0, 0 }, rbuf[64];
	unsigned sum = 0, i;
	int tries;

	if (fd < 0)
		return;
	for (i = 0; i < 8; i++)
		sum += f[i];
	f[8] = (uint8_t)sum;
	f[9] = (uint8_t)(sum >> 8);
	if (write(fd, f, sizeof(f)) != (ssize_t)sizeof(f))
		return;
	for (tries = 0; tries < 12; tries++) {
		struct pollfd p = { fd, POLLIN, 0 };

		if (poll(&p, 1, 10) > 0 && read(fd, rbuf, sizeof(rbuf)) < 0)
			break;
	}
}

static int ctl_set(int fd, const char *name, long value)
{
	struct snd_ctl_elem_value e;

	memset(&e, 0, sizeof(e));
	e.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)e.id.name, sizeof(e.id.name), "%s", name);
	e.value.integer.value[0] = value;
	return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &e);
}

static void hw_mask(struct snd_pcm_hw_params *p, int key, unsigned value)
{
	struct snd_mask *m = &p->masks[key - SNDRV_PCM_HW_PARAM_FIRST_MASK];

	memset(m, 0, sizeof(*m));
	m->bits[value / 32] = 1u << (value % 32);
}

static void hw_int(struct snd_pcm_hw_params *p, int key, unsigned value)
{
	struct snd_interval *i = &p->intervals[key - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

	i->min = i->max = value;
	i->integer = 1;
}

/* snd-vf320: 48 kHz S16 stereo, 4 x 256-frame periods (vf-play.c's setup) */
static int pcm_configure(int fd)
{
	struct snd_pcm_hw_params p;
	struct snd_pcm_sw_params sw;
	unsigned i;

	memset(&p, 0, sizeof(p));
	for (i = 0; i < sizeof(p.masks) / sizeof(p.masks[0]); i++)
		memset(&p.masks[i], 0xff, sizeof(p.masks[i]));
	for (i = 0; i < sizeof(p.intervals) / sizeof(p.intervals[0]); i++)
		p.intervals[i].max = UINT_MAX;
	hw_mask(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	hw_mask(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	hw_mask(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
	hw_int(&p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
	hw_int(&p, SNDRV_PCM_HW_PARAM_FRAME_BITS, 32);
	hw_int(&p, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
	hw_int(&p, SNDRV_PCM_HW_PARAM_RATE, 48000);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 256);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 1024);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4);
	hw_int(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 1024);
	hw_int(&p, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 4096);
	p.rmask = UINT_MAX;
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p))
		return -1;
	memset(&sw, 0, sizeof(sw));
	sw.period_step = 1;
	sw.avail_min = 256;
	sw.xfer_align = 8;
	sw.start_threshold = 512;
	sw.stop_threshold = 1024;
	sw.boundary = 1024;
	while (sw.boundary <= ((unsigned long)LONG_MAX - 1024) / 2)
		sw.boundary *= 2;
	if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw))
		return -1;
	return ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
}

static int aout_open(struct aout *a)
{
	memset(a, 0, sizeof(*a));
	if (getenv("LXRX_NULL_AUDIO") && atoi(getenv("LXRX_NULL_AUDIO"))) {
		a->pcm = a->ctl = a->tty = -1;
		a->null = 1;
		return 0;
	}
	a->ctl = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
	/* a menu click holds the only PCM for about half a second: wait for it (up to 2 s) instead
	 * of playing the whole film or cast without sound */
	for (int waited = 0;; waited += 20) {
		a->pcm = open("/dev/snd/pcmC0D0p", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (a->pcm >= 0 || (errno != EBUSY && errno != EAGAIN) || waited >= 2000)
			break;
		usleep(20000);
	}
	if (a->ctl < 0 || a->pcm < 0 || ctl_set(a->ctl, "PCM Playback Switch", 0) || pcm_configure(a->pcm)) {
		if (a->ctl >= 0) close(a->ctl);
		if (a->pcm >= 0) close(a->pcm);
		a->ctl = a->pcm = -1;
		return -1;
	}
	/* volume is the system's (luxvol: "PCM Playback Volume" + snd-vf320 peak): never touched here */
	a->tty = companion_open();
	companion_send(a->tty, 0xc7, 1);	/* mute while switching */
	companion_send(a->tty, 0xc8, 1);	/* source = FIBER (SPDIF from the SoC) */
	companion_send(a->tty, 0xc7, 0);	/* unmute */
	ctl_set(a->ctl, "PCM Playback Switch", 1);
	return 0;
}

static int64_t aout_delay(struct aout *a)
{
	long d = 0;

	if (a->null)
		return null_delay(a);
	if (ioctl(a->pcm, SNDRV_PCM_IOCTL_DELAY, &d) < 0)
		return 0;			/* not running (prepared, empty) */
	return d;
}

static int aout_write(struct aout *a, const int16_t *buf, unsigned frames)
{
	if (a->null)
		return null_write(a, buf, frames);
	while (frames) {
		struct snd_xferi x = { .buf = (void *)buf, .frames = frames };
		int rc = ioctl(a->pcm, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);

		if (rc < 0 && errno == EPIPE) {
			a->xruns++;
			if (ioctl(a->pcm, SNDRV_PCM_IOCTL_PREPARE))
				return -1;
			continue;
		}
		if (rc < 0 && errno != EAGAIN && errno != EINTR)
			return -1;
		if (rc == 0 && x.result > 0) {
			const int16_t *end = buf + x.result * 2;
			for (const int16_t *sample = buf; sample < end; sample++) {
				if (*sample) {
					a->non_silent_writes++;
					break;
				}
			}
			buf = end;
			frames -= (unsigned)x.result;
			a->written += x.result;
			continue;
		}
		{
			struct pollfd p = { a->pcm, POLLOUT, 0 };

			(void)poll(&p, 1, 50);
		}
	}
	return 0;
}

static void aout_close(struct aout *a)
{
	if (a->null)
		return;
	if (a->pcm >= 0) {
		ioctl(a->pcm, SNDRV_PCM_IOCTL_DROP);
		close(a->pcm);
	}
	if (a->ctl >= 0) {
		ctl_set(a->ctl, "PCM Playback Switch", 0);
		close(a->ctl);
	}
	if (a->tty >= 0) {
		companion_send(a->tty, 0xc7, 1);
		close(a->tty);
	}
}
#endif

/* ---------------------------------------------------------------- audio thread */
struct adec {
	struct lxrx *r;
	int codec, rate, ch;
	int scpu;			/* decoded by the second CPU (vfrt audio kernels) */
#ifndef LXRX_SIM
	struct vfrt_audio va;
#endif
#ifdef HAVE_AAC
	NeAACDecHandle aac;
#endif
#ifdef HAVE_OPUS
	OpusDecoder *opus;
#endif
	uint32_t pos, step;		/* resampler 16.16 */
	int ready;			/* AAC decoder initialised */
	int16_t prev[2];
};

static int adec_local(struct lxrx *r, struct adec *d)
{
#ifdef HAVE_AAC
	if (d->codec == LXRX_AAC) {
		NeAACDecConfigurationPtr c;
		unsigned long rate = 0;
		unsigned char ch = 0;

		d->aac = NeAACDecOpen();
		if (!d->aac)
			return -1;
		c = NeAACDecGetCurrentConfiguration(d->aac);
		c->outputFormat = FAAD_FMT_16BIT;
		c->downMatrix = 1;
		NeAACDecSetConfiguration(d->aac, c);
		if (r->acfg_len) {		/* raw AAC + AudioSpecificConfig; else ADTS, set up from the stream */
			if (NeAACDecInit2(d->aac, r->acfg, (unsigned long)r->acfg_len, &rate, &ch) < 0)
				return -1;
			d->ready = 1;
			d->rate = (int)rate;
		}
	}
#endif
#ifdef HAVE_OPUS
	if (d->codec == LXRX_OPUS) {
		int e;

		d->opus = opus_decoder_create(48000, 2, &e);
		if (!d->opus)
			return -1;
		d->rate = 48000;
	}
#endif
	if (d->codec != LXRX_PCM_S16LE && d->codec != LXRX_PCM_S16BE
#ifdef HAVE_AAC
	    && d->codec != LXRX_AAC
#endif
#ifdef HAVE_OPUS
	    && d->codec != LXRX_OPUS
#endif
	    )
		return -1;
	return 0;
}

/* AAC and Opus go to the second CPU when its firmware has the audio kernels; anything else, or
 * any failure there (now or later), decodes here */
static int adec_open(struct lxrx *r, struct adec *d)
{
	memset(d, 0, sizeof(*d));
	d->r = r;
	d->codec = r->acodec;
	d->rate = r->arate;
	d->ch = r->achan;
#ifndef LXRX_SIM
	if ((d->codec == LXRX_AAC || d->codec == LXRX_OPUS) &&
	    !vfa_open(&d->va, d->codec == LXRX_AAC ? VFRT_AUDIO_AAC : VFRT_AUDIO_OPUS, d->rate, d->ch, r->acfg, r->acfg_len)) {
		d->scpu = 1;
		fprintf(stderr, "lxrx: audio decoded on the second CPU\n");
		return 0;
	}
#endif
	return adec_local(r, d);
}

static void adec_close(struct adec *d)
{
#ifndef LXRX_SIM
	if (d->scpu)
		vfa_close(&d->va);
#endif
#ifdef HAVE_AAC
	if (d->aac)
		NeAACDecClose(d->aac);
#endif
#ifdef HAVE_OPUS
	if (d->opus)
		opus_decoder_destroy(d->opus);
#endif
	(void)d;
}

/* packet -> 48 kHz stereo frames in out (cap frames); returns frames */
static int adec_run(struct adec *d, const struct apkt *p, int16_t *out, int cap)
{
	static int16_t tmp[2 * 5760];
	const int16_t *pcm = tmp;
	int ch = d->ch, rate = d->rate, frames = 0, n = 0;
	uint32_t i;

#ifdef LXRX_SIM
	{	/* tests: the time a packet takes on the projector (the second CPU's round trip: 3.7 ms
		 * on average, 11.5 ms at most for 1024 AAC frames): LXRX_SIM_ADEC_US, and one packet in
		 * eight (pseudo-random) takes LXRX_SIM_ADEC_MAX_US */
		static int cost_us = -1, max_us;
		static uint32_t seed = 1;

		if (cost_us < 0) {
			cost_us = getenv("LXRX_SIM_ADEC_US") ? atoi(getenv("LXRX_SIM_ADEC_US")) : 0;
			max_us = getenv("LXRX_SIM_ADEC_MAX_US") ? atoi(getenv("LXRX_SIM_ADEC_MAX_US")) : cost_us;
		}
		seed = seed * 1103515245u + 12345u;
		if (cost_us > 0)
			sleep_us((seed >> 16) % 8 ? cost_us : max_us);
	}
#else
	if (d->scpu) {
		int got = vfa_decode(&d->va, p->data, p->len, out, cap);

		if (got >= 0)
			return got;
		fprintf(stderr, "lxrx: the second CPU stopped answering: decoding audio here\n");
		vfa_close(&d->va);
		d->scpu = 0;
		if (adec_local(d->r, d))
			return 0;
	}
#endif
	if (d->codec == LXRX_PCM_S16LE || d->codec == LXRX_PCM_S16BE) {
		frames = (int)(p->len / 2 / (unsigned)ch);
		if (frames > 5760 * 2 / ch)
			frames = 5760 * 2 / ch;
		for (i = 0; i < (uint32_t)(frames * ch); i++)
			tmp[i] = d->codec == LXRX_PCM_S16LE ? (int16_t)(p->data[2 * i] | p->data[2 * i + 1] << 8)
							    : (int16_t)(p->data[2 * i] << 8 | p->data[2 * i + 1]);
	}
#ifdef HAVE_AAC
	else if (d->codec == LXRX_AAC) {
		NeAACDecFrameInfo info;
		void *o;

		if (!d->ready) {
			unsigned long rr = 0;
			unsigned char cc = 0;

			if (NeAACDecInit(d->aac, (unsigned char *)p->data, p->len, &rr, &cc) < 0)
				return 0;
			d->ready = 1;
		}
		o = NeAACDecDecode(d->aac, &info, (unsigned char *)p->data, p->len);
		if (info.error || !o || !info.channels)
			return 0;
		pcm = o;
		ch = info.channels;
		rate = (int)info.samplerate;
		frames = (int)(info.samples / info.channels);
	}
#endif
#ifdef HAVE_OPUS
	else if (d->codec == LXRX_OPUS) {
		frames = opus_decode(d->opus, p->data, (opus_int32)p->len, tmp, 5760, 0);
		if (frames < 0)
			return 0;
		ch = 2;
		rate = 48000;
	}
#endif
	if (rate == 48000) {			/* straight copy (mono duplicated) */
		for (i = 0; i < (uint32_t)frames && (int)i < cap; i++) {
			out[2 * i] = pcm[i * ch];
			out[2 * i + 1] = pcm[i * ch + (ch > 1)];
		}
		return (int)i;
	}
	d->step = (uint32_t)(((uint64_t)rate << 16) / 48000);
	while ((d->pos >> 16) < (uint32_t)frames && n < cap) {	/* linear interpolation, integer only */
		uint32_t k = d->pos >> 16, f = d->pos & 0xffff;
		int16_t l1 = pcm[k * ch], r1 = pcm[k * ch + (ch > 1)];
		int16_t l0 = k ? pcm[(k - 1) * ch] : d->prev[0], r0 = k ? pcm[(k - 1) * ch + (ch > 1)] : d->prev[1];

		out[2 * n] = (int16_t)(l0 + (((int32_t)(l1 - l0) * (int32_t)f) >> 16));
		out[2 * n + 1] = (int16_t)(r0 + (((int32_t)(r1 - r0) * (int32_t)f) >> 16));
		d->pos += d->step;
		n++;
	}
	/* out of room before the input was used up: restart at the next frame instead of
	 * wrapping the position (as vfrt kernels_audio.c) */
	d->pos = (d->pos >> 16) < (uint32_t)frames ? 0 : d->pos - ((uint32_t)frames << 16);
	if (frames) {
		d->prev[0] = pcm[(frames - 1) * ch];
		d->prev[1] = pcm[(frames - 1) * ch + (ch > 1)];
	}
	return n;
}

static struct apkt *aq_pop(struct lxrx *r)
{
	struct apkt *p = NULL;

	pthread_mutex_lock(&r->mu);
	if (r->aqn) {
		p = r->aq[r->aqh];
		r->aqh = (r->aqh + 1) % AQMAX;
		r->aqn--;
	}
	pthread_mutex_unlock(&r->mu);
	return p;
}

#define FIFO 16384			/* decoded frames (341 ms) */
#define TEMPO_AHEAD (2 * LUXTEMPO_OUT)	/* decoded frames kept ready at another speed (60 ms) */
static void *audio_main(void *arg)
{
	struct lxrx *r = arg;
	static int16_t fifo[FIFO * 2], out[256 * 2], silence[256 * 2];
	struct sched_param rt = { .sched_priority = 20 };
	struct aout ao;
	struct adec dec;
	int64_t fifo_pts = 0;		/* pts of fifo[0] */
	int fn = 0, adj = 0;
	/* A faster or slower film: its timestamps arrive already scaled (luxplay), the decoded sound
	 * goes through the tempo stage so that it keeps its pitch and fills the scaled time. */
	static int16_t tdec[8192 * 2];
	struct luxtempo tp;
	int tempo;
	struct {			/* tempo != 100: printed when the sound stops; the counts between
				 * two packets are kept only once the next one came (not the start or end) */
		unsigned packets, short_passes, short_pend;
		int64_t pass_max_us, low, low_pend;	/* longest decoding pass; least sound queued (frames) */
	} tst = { 0, 0, 0, 0, INT64_MAX, INT64_MAX };

	/* The music player's bass stage for the small speaker (luxsound.h, no delay), with
	 * /etc/luxaud.conf and LXRX_* variables; no loudness levelling for films and casting
	 * unless LXRX_LEVEL=1 says so (their quiet and loud scenes are meant), except in night
	 * mode (dsp=2), where evening them out is the point. */
	static struct luxsound snd;
	struct luxsound_cfg scfg;
	int sdsp = luxsound_conf(&scfg, "/etc/luxaud.conf", "LXRX");
	int slive = sdsp || !getenv("LXRX_DSP");	/* off at start: passes, Settings may turn it on live */

	if (!getenv("LXRX_LEVEL") && sdsp != 2)
		scfg.level = 0;
	luxsound_init(&snd, &scfg);
	luxtempo_init(&tp);
	pthread_mutex_lock(&r->mu);
	tempo = r->tempo ? r->tempo : 100;
	pthread_mutex_unlock(&r->mu);
	tp.speed = tempo;
	uint64_t previous_writes = r->st.alsa_frames_written;
	uint64_t previous_non_silent = r->st.alsa_non_silent_writes;

	if (adec_open(r, &dec)) {
		snprintf(lxrx_error, sizeof(lxrx_error), "audio: codec %d not available", r->acodec);
		adec_close(&dec);
		return NULL;
	}
	if (aout_open(&ao)) {
		snprintf(lxrx_error, sizeof(lxrx_error), "audio: snd-vf320 busy or missing");
		adec_close(&dec);
		return NULL;
	}
	pthread_setschedparam(pthread_self(), SCHED_FIFO, &rt);
	while (!r->astop) {
		int64_t now, due, play, err, lat, base;
		unsigned n, k;
		int valid;

		/* decode until a period is ready */
		if (tempo != 100) {
			/* The tempo stage gives sound in LUXTEMPO_OUT steps, each needing LUXTEMPO_OUT *
			 * tempo / 100 new input frames: at 200 % three AAC packets. Decoding them only once
			 * the FIFO is below a period left the 21 ms ring to cover three decodes in a row
			 * (3.7 ms each on the second CPU, 11.5 ms at worst): underruns grew with the speed.
			 * Keep TEMPO_AHEAD frames ready instead, one packet per period written, and decode
			 * back to back only when not even a period is left. */
			int64_t t0 = lxrx_now_us(), dt;
			int packets = 0, got;

			if (tp.have_tail) {		/* playing: how much sound is ready */
				int64_t q = aout_delay(&ao) + fn;

				if (q < tst.low_pend)
					tst.low_pend = q;
				if (fn < 256)
					tst.short_pend++;
			}
			for (;;) {
				struct apkt *p;

				while (fn + LUXTEMPO_OUT <= FIFO && (got = luxtempo_take(&tp, fifo + 2 * fn)) > 0)
					fn += got;
				if (fn >= TEMPO_AHEAD || (fn >= 256 && (packets || aout_delay(&ao) < 896)))
					break;
				p = aq_pop(r);
				if (!p)
					break;
				if (tst.low_pend < tst.low)
					tst.low = tst.low_pend;
				tst.short_passes += tst.short_pend;
				tst.low_pend = INT64_MAX;
				tst.short_pend = 0;
				/* the tempo stage holds ~50 ms: only a real gap (a lost second) restarts */
				if ((fn || tp.have_tail) && llabs(p->pts - (fifo_pts + (int64_t)fn * 1000 / 48)) > 1000000) {
					fn = 0;
					luxtempo_reset(&tp);
					luxsound_reset(&snd);
				}
				if (!fn && !tp.have_tail && !tp.n)	/* output frame 0 = input frame SEEK */
					fifo_pts = p->pts + (int64_t)LUXTEMPO_SEEK * 1000 / 48 * 100 / tempo;
				got = adec_run(&dec, p, tdec, 8192);
				free(p);
				if (got > 0 && slive)
					luxsound_process(&snd, tdec, got);
				if (got > 0)
					luxtempo_feed(&tp, tdec, got);
				packets++;
			}
			dt = lxrx_now_us() - t0;
			tst.packets += (unsigned)packets;
			if (dt > tst.pass_max_us)
				tst.pass_max_us = dt;
		}
		while (tempo == 100 && fn < 256) {
			struct apkt *p = aq_pop(r);
			int got;

			if (!p)
				break;
			if (fn && llabs(p->pts - (fifo_pts + (int64_t)fn * 1000 / 48)) > 50000) {
				fn = 0;			/* discontinuity: restart the FIFO at this packet */
				luxsound_reset(&snd);	/* and the bass filters, no thump from the old sound */
			}
			if (!fn)
				fifo_pts = p->pts;
			got = adec_run(&dec, p, fifo + 2 * fn, FIFO - fn);
			if (got > 0 && slive)
				luxsound_process(&snd, fifo + 2 * fn, got);
			fn += got;
			free(p);
		}
		pthread_mutex_lock(&r->mu);
		base = r->base;
		lat = r->lat_a;
		valid = r->clk_valid;
		r->a_queue_ms = (int)((aout_delay(&ao) + fn) * 1000 / 48000);
		r->st.audio_scpu = dec.scpu;
		if (!ao.null) {
			r->st.alsa_frames_written = previous_writes + ao.written;
			r->st.alsa_non_silent_writes = previous_non_silent + ao.non_silent_writes;
		}
		r->st.a_underruns = ao.xruns;
#ifndef LXRX_SIM
		if (dec.scpu && dec.va.jobs) {
			r->st.audio_dec_us = (int)(dec.va.us_total / dec.va.jobs);
			r->st.audio_dec_us_max = (int)dec.va.us_max;
		}
#endif
		pthread_mutex_unlock(&r->mu);
		now = lxrx_now_us();
		if (!fn || !valid) {
			/* nothing to play: keep the ring from running dry (an underrun restarts it late) */
			if (aout_delay(&ao) < 512)
				aout_write(&ao, silence, 256);
			else
				sleep_us(3000);
			continue;
		}
		due = fifo_pts + base + lat + (int64_t)r->o.audio_offset_ms * 1000;
		play = now + aout_delay(&ao) * 1000 / 48;	/* when a frame written now is heard */
		err = play - due;				/* > 0: late */
		if (err > 100000) {				/* far behind (a stall): skip ahead; less is
							 * caught up by the +-0.8 % resampling below */
			int64_t skip = err * 48 / 1000;

			if (skip >= fn) {
				pthread_mutex_lock(&r->mu);
				r->st.a_late++;
				pthread_mutex_unlock(&r->mu);
				fifo_pts += (int64_t)fn * 1000 / 48;
				fn = 0;
				continue;
			}
			memmove(fifo, fifo + 2 * skip, (size_t)(fn - skip) * 4);
			fn -= (int)skip;
			fifo_pts += skip * 1000 / 48;
			continue;
		}
		if (err < -40000) {				/* early: silence until it is time */
			int64_t gap = -err * 48 / 1000;

			aout_write(&ao, silence, gap < 256 ? (unsigned)(gap & ~7) + 8 : 256);
			continue;
		}
		n = fn < 256 ? (unsigned)fn & ~7u : 256;
		if (!n) {
			if (aout_delay(&ao) < 512)
				aout_write(&ao, silence, 8);
			else
				sleep_us(2000);
			continue;
		}
		/* small errors: every 4th period takes 264 (late) or 248 (early) frames for 256, nearest
		 * neighbour: at most 0.8 % speed change, 1/6 ms per correction */
		k = n;
		if (n == 256 && !(++adj & 3)) {
			if (err > 2000 && fn >= 264)
				k = 264;
			else if (err < -2000)
				k = 248;
		}
		{
			unsigned i, j;

			for (i = 0; i < n; i++) {
				j = i * k / n;
				out[2 * i] = fifo[2 * j];
				out[2 * i + 1] = fifo[2 * j + 1];
			}
		}
		memmove(fifo, fifo + 2 * k, (size_t)(fn - (int)k) * 4);
		fn -= (int)k;
		fifo_pts += (int64_t)k * 1000 / 48;
		k = n;
		if (aout_write(&ao, out, k))
			break;
	}
	pthread_mutex_lock(&r->mu);
	r->st.a_underruns = ao.xruns;
	if (!ao.null) {
		r->st.alsa_frames_written = previous_writes + ao.written;
		r->st.alsa_non_silent_writes = previous_non_silent + ao.non_silent_writes;
	}
	pthread_mutex_unlock(&r->mu);
	if (tempo != 100)
		fprintf(stderr, "lxrx: tempo %d %%: %u packets, %u passes short of a period, longest decoding "
			"pass %lld us, least sound ready %lld ms, %u underruns\n", tempo, tst.packets,
			tst.short_passes, (long long)tst.pass_max_us,
			tst.low == INT64_MAX ? -1LL : (long long)(tst.low * 1000 / 48000), ao.xruns);
	aout_close(&ao);
	adec_close(&dec);
	luxtempo_free(&tp);
	return NULL;
}

/* ---------------------------------------------------------------- remote, info line, HUD */
/* (Re)scan /dev/input: open event nodes we do not hold yet. Devices come and go (luxremote's
 * uinput devices are re-created when it restarts); a removed device's fd polls POLLERR/POLLHUP
 * forever, so dead fds are dropped in input_main (a spinning poll cost luxvol 87 % CPU). */
static void open_inputs(struct lxrx *r)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;

	while (d && (de = readdir(d)) && r->ninfd < 8) {
		char path[24];
		int i, have = 0;

		if (strncmp(de->d_name, "event", 5) || strlen(de->d_name) > 10)
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		for (i = 0; i < r->ninfd; i++)
			have |= !strcmp(r->inpath[i], path);
		if (have || (r->infd[r->ninfd] = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
			continue;
		if (luxpad_is_motion_sensor(r->infd[r->ninfd]))
			close(r->infd[r->ninfd]);	/* a controller's accelerometer: a flood of events for nobody */
		else
			snprintf(r->inpath[r->ninfd++], sizeof(r->inpath[0]), "%s", path);
	}
	if (d)
		closedir(d);
}

static void drop_input(struct lxrx *r, int i)
{
	close(r->infd[i]);
	r->ninfd--;
	r->infd[i] = r->infd[r->ninfd];
	memcpy(r->inpath[i], r->inpath[r->ninfd], sizeof(r->inpath[0]));
}

static void info_text(struct lxrx *r, char *o, size_t n)
{
	struct lxrx_stats s;

	lxrx_stats(r, &s);
	snprintf(o, n, "  \xc2\xb7  %s  \xc2\xb7  %s  \xc2\xb7  %d\xc3\x97%d  \xc2\xb7  %d fps  \xc2\xb7  %d ms",
		 r->o.label ? r->o.label : "", r->vcodec == LXRX_MJPEG ? "MJPEG" : "H.264", s.width, s.height,
		 (s.fps_x10 + 5) / 10, s.latency_ms);
}

static void *input_main(void *arg)
{
	struct lxrx *r = arg;
	int64_t last_hud = 0, info_drawn = 0, last_scan = lxrx_now_us();
	int drawn_hold = -2;

	while (!r->stop) {
		struct pollfd p[8];
		int i, n = r->ninfd, change;
		int64_t now;

		for (i = 0; i < n; i++) {
			p[i].fd = r->infd[i];
			p[i].events = POLLIN;
		}
		poll(p, (nfds_t)n, 50);
		now = lxrx_now_us();
		for (i = n - 1; i >= 0; i--)		/* removed devices: never poll them again */
			if (p[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				drop_input(r, i);
				p[i] = p[r->ninfd];
			}
		n = r->ninfd;
		if (now - last_scan >= 2000000 && !r->o.no_screen) {
			open_inputs(r);			/* new ones: picked up at the next round */
			last_scan = now;
		}
		if (!n)
			usleep(50000);
		for (i = 0; i < n; i++) {
			struct input_event ev;

			while (read(r->infd[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
				if (ev.type != EV_KEY)
					continue;
				if (r->o.local_keys) {
					if (ev.value == 1) emit(r, LXRX_EV_KEY, 0, ev.code);
					continue;
				}
				if (ev.code == KEY_BACK || ev.code == KEY_EXIT || ev.code == KEY_ESC) {
					if (ev.value == 1 && !r->back_down)
						r->back_down = now;
					else if (ev.value == 0)
						r->back_down = 0;
					r->info_until = now + 4000000;
				} else if (ev.value == 1 && (ev.code == KEY_OK || ev.code == KEY_ENTER || ev.code == KEY_SELECT)) {
					r->hud_on = !r->hud_on;
					last_hud = 0;
					if (!r->hud_on && r->vcodec == LXRX_H264 && lxs_foreground())
						lxui_hud(NULL);
				} else if (ev.value == 1 && ev.code != KEY_VOLUMEUP && ev.code != KEY_VOLUMEDOWN && ev.code != KEY_MUTE) {
					r->info_until = now + 4000000;
				}
				if (ev.value == 1)
					emit(r, LXRX_EV_KEY, 0, ev.code);
			}
		}
		change = r->o.no_screen ? 0 : lxs_poll();
		if (change < 0) {			/* someone took the screen: stop showing */
			r->screen_lost = 1;
			plane_off(r);
		} else if (change > 0) {
			r->screen_lost = 0;
			lxs_fill(0);
			drawn_hold = -2;
			info_drawn = 0;
		}
		if (r->back_down && now - r->back_down >= 1000000) {
			r->back_down = 0;
			emit(r, LXRX_EV_KEY, 0, KEY_STOP);	/* BACK held 1 s: stop casting */
		}
		/* the overlays live in the graphics layer: H.264 only (MJPEG frames use its memory) */
		if (r->vcodec != LXRX_H264 || !lxs_foreground() || r->o.no_screen)
			continue;
		{
			int hold = r->back_down ? (int)((now - r->back_down) / 1000) : -1;

			if (now < r->info_until) {
				if (hold != drawn_hold || now - info_drawn > 1000000) {
					char t[200];

					info_text(r, t, sizeof(t));
					lxui_info(t, hold < 0 ? 0 : hold);
					drawn_hold = hold;
					info_drawn = now;
				}
			} else if (info_drawn) {
				lxui_info(NULL, -1);
				info_drawn = 0;
				drawn_hold = -2;
			}
		}
		if (r->hud_on && now - last_hud >= 1000000) {
			struct lxrx_stats s;
			char t[256];

			lxrx_stats(r, &s);
			snprintf(t, sizeof(t), "%d.%d fps  \xc2\xb7  latency %d ms  \xc2\xb7  jitter %d ms\n"
				 "decode %d.%d ms  \xc2\xb7  %dx%d\nshown %u  dropped %u  errors %u\naudio %d ms  late %u  xruns %u\n%s",
				 s.fps_x10 / 10, s.fps_x10 % 10, s.latency_ms, s.jitter_ms, s.decode_us / 1000, s.decode_us / 100 % 10,
				 s.width, s.height, s.v_shown, s.v_dropped, s.v_errors, s.audio_queue_ms, s.a_late, s.a_underruns,
				 r->hud_text);
			lxui_hud(t);
			last_hud = now;
		}
	}
	return NULL;
}

/* ---------------------------------------------------------------- API */
#ifndef LXRX_SIM
static int busy_player(void)
{
	DIR *d = opendir("/proc");
	struct dirent *de;
	int busy = 0;

	while (d && (de = readdir(d)) && !busy) {
		char path[300], comm[64] = "";
		FILE *f;

		if (de->d_name[0] < '1' || de->d_name[0] > '9' || atoi(de->d_name) == getpid())
			continue;
		snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
		if ((f = fopen(path, "r"))) {
			if (fgets(comm, sizeof(comm), f))
				comm[strcspn(comm, "\n")] = 0;
			fclose(f);
		}
		busy = !strcmp(comm, "luxplay") || !strcmp(comm, "luxcast-rx");
	}
	if (d)
		closedir(d);
	return busy;
}
#endif

struct lxrx *lxrx_open(const struct lxrx_opts *o)
{
	struct lxrx *r = calloc(1, sizeof(*r));

	lxrx_error[0] = 0;
	if (!r)
		return NULL;
	if (o)
		r->o = *o;
	else
		lxrx_opts_default(&r->o);
	r->memfd = r->lockfd = -1;
	r->shown.slot = r->shown.buf = -1;
#ifndef LXRX_SIM
	r->lockfd = open("/run/lxrx.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (r->lockfd < 0 || flock(r->lockfd, LOCK_EX | LOCK_NB)) {
		snprintf(lxrx_error, sizeof(lxrx_error), "the video decoder is in use (another receiver)");
		goto fail;
	}
	if (busy_player()) {
		snprintf(lxrx_error, sizeof(lxrx_error), "the video decoder is in use (luxplay or luxcast-rx)");
		goto fail;
	}
#endif
	r->dec = calloc(1, sizeof(*r->dec));
	if (!r->dec || hw_map(r)) {
		snprintf(lxrx_error, sizeof(lxrx_error), "cannot map the hardware (/dev/mem, root needed)");
		goto fail;
	}
	memcpy(VIRT(COEF_PHYS), vplane_coef, sizeof(vplane_coef));
	pthread_mutex_init(&r->mu, NULL);
	pthread_mutex_init(&r->pl_mu, NULL);
	pthread_cond_init(&r->cv, NULL);
	pthread_cond_init(&r->dcv, NULL);
	r->lat_v = r->lat_a = 30000;
	if (!r->o.no_screen)
		open_inputs(r);
	r->pth_on = !pthread_create(&r->pth, NULL, presenter, r);
	r->ith_on = !pthread_create(&r->ith, NULL, input_main, r);
	r->dth_on = !pthread_create(&r->dth, NULL, decoder_main, r);
	return r;
fail:
	if (r->lockfd >= 0)
		close(r->lockfd);
	free(r->dec);
	free(r);
	return NULL;
}

void lxrx_audio_tempo(struct lxrx *r, int percent)
{
	pthread_mutex_lock(&r->mu);
	r->tempo = percent < 50 ? 50 : percent > 200 ? 200 : percent;
	pthread_mutex_unlock(&r->mu);
}

void lxrx_file_clock(struct lxrx *r, int enabled)
{
	pthread_mutex_lock(&r->mu);
	r->file_clock = !!enabled;
	pthread_mutex_unlock(&r->mu);
}

int lxrx_video_start(struct lxrx *r, int codec, int w, int h)
{
	int i;

	if (take_screen(r))
		return -1;
	pthread_mutex_lock(&r->mu);
	for (i = 0; i < r->qn; i++)
		give_back(r, &r->q[i]);
	r->qn = 0;
	pthread_mutex_unlock(&r->mu);
	if (r->vcodec == LXRX_H264 && codec != LXRX_H264) {
		plane_off(r);			/* the plane points into decoder memory */
		pthread_mutex_lock(&r->mu);
		if (r->shown.slot >= 0)
			give_back(r, &r->shown);
		r->shown.slot = -1;
		r->nrel = 0;
		pthread_mutex_unlock(&r->mu);
	}
	r->vcodec = codec;
	r->vw = w;
	r->vh = h;
	r->st.width = w;
	r->st.height = h;
	if (codec == LXRX_H264) {
		plane_off(r);			/* a new decoder layout: the old frames are gone */
		pthread_mutex_lock(&r->mu);
		r->shown.slot = -1;
		r->nrel = 0;
		vq_clear(r);			/* access units of the old stream */
		r->reinit = 1;			/* the decoder thread owns vfh264 */
		r->reinit_w = w;
		r->reinit_h = h;
		r->drain_requested = r->flushed = 0;
		pthread_cond_signal(&r->dcv);
		pthread_mutex_unlock(&r->mu);
		return 0;
	}
#ifdef HAVE_JPEG
	if (codec == LXRX_MJPEG) {
		r->fbn = 0;
		return w && h ? mjpeg_setup(r, (unsigned)w, (unsigned)h) : 0;
	}
#endif
	snprintf(lxrx_error, sizeof(lxrx_error), "video codec %d not supported", codec);
	return -1;
}

int lxrx_video_frame(struct lxrx *r, const uint8_t *data, size_t len, int64_t pts_us, int64_t arrival_us)
{
	int64_t arrival = arrival_us ? arrival_us : lxrx_now_us();

	pthread_mutex_lock(&r->mu);
	clk_add(r, pts_us, arrival, 0);
	r->st.v_in++;
	pthread_mutex_unlock(&r->mu);
	if (r->vcodec == LXRX_H264) {
		struct apkt *p;

		if (len + 0x200 > BS_SIZE || !(p = malloc(sizeof(*p) + len)))
			return -1;
		p->pts = pts_us;
		p->arrival = arrival;
		p->len = (uint32_t)len;
		memcpy(p->data, data, len);
		pthread_mutex_lock(&r->mu);
		p->key = (uint8_t)r->key_next;
		r->key_next = 0;
		if (r->vqn == VQMAX) {		/* 1.5 s behind: start over at the next key frame */
			vq_clear(r);
			r->reinit = 1;
			r->reinit_w = r->vw;
			r->reinit_h = r->vh;
			r->st.v_dropped += VQMAX;
			pthread_mutex_unlock(&r->mu);
			emit(r, LXRX_EV_DECODE_ERROR, pts_us, 0);
			pthread_mutex_lock(&r->mu);
		}
		r->vq[(r->vqh + r->vqn) % VQMAX] = p;
		r->vqn++;
		pthread_cond_signal(&r->dcv);
		pthread_mutex_unlock(&r->mu);
		return 0;
	}
#ifdef HAVE_JPEG
	if (r->vcodec == LXRX_MJPEG)
		return mjpeg_frame(r, data, len, pts_us);
#endif
	return -1;
}

/* Free slots in the queue of compressed frames. A source that reads a file (and so can wait)
 * holds back when few are left: a full queue is cleared and reported as a decode error. */
int lxrx_video_room(struct lxrx *r)
{
	int n;

	if (!r || r->vcodec != LXRX_H264)
		return VQMAX;
	pthread_mutex_lock(&r->mu);
	n = VQMAX - r->vqn;
	pthread_mutex_unlock(&r->mu);
	return n;
}

/* How far the decoder is behind, in ms: by how much the oldest queued access unit has passed the
 * time it should have gone to the decoder (0: on time, or nothing queued). A queue that only
 * grows means a picture that trails the sound by its length: a file source skips frames instead. */
int lxrx_video_backlog_ms(struct lxrx *r)
{
	int64_t late = 0;

	if (!r || r->vcodec != LXRX_H264)
		return 0;
	pthread_mutex_lock(&r->mu);
	if (r->vqn)
		late = lxrx_now_us() - (r->vq[r->vqh]->pts + r->base + r->lat_v - (r->hd_downscale ? 45000 : DECODE_LEAD));
	pthread_mutex_unlock(&r->mu);
	return late > 0 ? (int)(late / 1000) : 0;
}

/* Forget the queued access units: the source goes on with a key frame (an IDR needs none of them).
 * The next access unit is that key frame: also an I-picture that is not an IDR ends the wait of a
 * fresh decoder (dec_fresh) then; a file source calls this before the first frame of a session. */
void lxrx_video_resync(struct lxrx *r)
{
	if (!r || r->vcodec != LXRX_H264)
		return;
	pthread_mutex_lock(&r->mu);
	r->st.v_dropped += (uint32_t)r->vqn;
	vq_clear(r);
	r->key_next = 1;
	pthread_mutex_unlock(&r->mu);
}

int lxrx_video_drain(struct lxrx *r)
{
	if (!r || r->vcodec != LXRX_H264 || !r->dth_on || !r->pth_on)
		return -1;
	pthread_mutex_lock(&r->mu);
	if (!r->drain_requested) {
		r->drain_requested = 1;
		pthread_cond_signal(&r->dcv);
	}
	int done = r->flushed && !r->qn && !r->presenting;
	pthread_mutex_unlock(&r->mu);
	return done;
}

int lxrx_audio_start(struct lxrx *r, int codec, int rate, int channels, const uint8_t *cfg, size_t cfg_len)
{
	lxrx_audio_stop(r);
	if (channels < 1 || channels > 8 || rate < 8000 || rate > 96000 || cfg_len > sizeof(r->acfg))
		return -1;
	r->acodec = codec;
	r->arate = rate;
	r->achan = channels;
	r->acfg_len = cfg_len;
	if (cfg_len)
		memcpy(r->acfg, cfg, cfg_len);
	r->astop = 0;
	r->ath_on = !pthread_create(&r->ath, NULL, audio_main, r);
	return r->ath_on ? 0 : -1;
}

int lxrx_audio_frame(struct lxrx *r, const uint8_t *data, size_t len, int64_t pts_us, int64_t arrival_us)
{
	struct apkt *p;
	int64_t arrival = arrival_us ? arrival_us : lxrx_now_us();

	if (!r->ath_on || len > 65536)
		return -1;
	p = malloc(sizeof(*p) + len);
	if (!p)
		return -1;
	p->pts = pts_us;
	p->arrival = arrival;
	p->len = (uint32_t)len;
	memcpy(p->data, data, len);
	pthread_mutex_lock(&r->mu);
	clk_add(r, pts_us, arrival, 1);
	r->st.a_in++;
	if (r->aqn == AQMAX) {			/* audio thread stuck: drop the oldest */
		free(r->aq[r->aqh]);
		r->aqh = (r->aqh + 1) % AQMAX;
		r->aqn--;
		r->st.a_late++;
	}
	r->aq[(r->aqh + r->aqn) % AQMAX] = p;
	r->aqn++;
	pthread_mutex_unlock(&r->mu);
	return 0;
}

void lxrx_audio_stop(struct lxrx *r)
{
	struct apkt *p;

	if (!r->ath_on)
		return;
	r->astop = 1;
	pthread_join(r->ath, NULL);
	r->ath_on = 0;
	while ((p = aq_pop(r)))
		free(p);
	r->acodec = 0;
}

void lxrx_stats(struct lxrx *r, struct lxrx_stats *s)
{
	int64_t now = lxrx_now_us();
	int i, n = 0;

	pthread_mutex_lock(&r->mu);
	for (i = 0; i < FPS_N; i++)
		if (r->fps_t[i] && now - r->fps_t[i] <= 2000000)
			n++;
	r->st.fps_x10 = n * 10 / 2;
	r->st.audio_queue_ms = r->a_queue_ms;
	*s = r->st;
	pthread_mutex_unlock(&r->mu);
}

void lxrx_hud(struct lxrx *r, const char *text)
{
	snprintf(r->hud_text, sizeof(r->hud_text), "%s", text ? text : "");
}

void lxrx_close(struct lxrx *r)
{
	int i;

	if (!r)
		return;
	lxrx_audio_stop(r);
	pthread_mutex_lock(&r->mu);
	r->stop = 1;
	pthread_cond_broadcast(&r->cv);
	pthread_cond_broadcast(&r->dcv);
	pthread_mutex_unlock(&r->mu);
	if (r->dth_on)
		pthread_join(r->dth, NULL);
	if (r->pth_on)
		pthread_join(r->pth, NULL);
	if (r->ith_on)
		pthread_join(r->ith, NULL);
	plane_off(r);
	if (!r->o.no_screen && lxs_held()) {
		usleep(40000);			/* the plane is off at the next refresh */
#ifdef HAVE_JPEG
		if (r->gma_saved) {		/* MJPEG used the framebuffer memory: clear, layer back */
			lxs_fill(0);
			VP_WR(0x308, r->gma_alpha);
			vp_graphics(1);
		}
#endif
		lxs_fill(0);
		if (!r->o.hold_screen)
			lxs_release();
	}
	if (r->dec && r->vcodec == LXRX_H264)
		stop_engine(r);
	for (i = 0; i < r->ninfd; i++)
		close(r->infd[i]);
	for (i = 0; i < 3; i++)
		free(r->jrows[i]);
#ifndef LXRX_SIM
	/* Only the memory window is unmapped. The sys, ve and vp_de register pages (3 x 4 KiB) stay
	 * mapped, so every open/close cycle leaves three mappings behind; lxrx_open()'s failure path
	 * also keeps memfd and whatever hw_map() had mapped. Unmapping needs a device test. */
	if (r->mem && r->mem != MAP_FAILED)
		munmap(r->mem, MAP_END - MAP_PHYS);
	if (r->memfd >= 0)
		close(r->memfd);
	if (r->lockfd >= 0)
		close(r->lockfd);
#else
	free(r->mem);
#endif
	free(r->dec);
	free(r);
}
