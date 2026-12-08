/* SPDX-License-Identifier: GPL-2.0-only */
/* luxmiracast media path.
 *
 * RTP (payload type 33, MPEG-TS) on a UDP port -> small reorder buffer -> TS demux (PAT/PMT, one
 * H.264 PID, one audio PID) -> each video PES is one access unit -> vfh264 on the SoC decoder, whose
 * secondary scaler writes a vertically flipped copy (the panel is upside down) into a ring of three
 * display buffers -> the display engine's video plane shows it, flipped at the next vsync. Frames are
 * shown as soon as they are decoded: Wi-Fi Display streams (CBP / CHP) have no B frames, so decoding
 * order is display order and the decoder's own output queue (which waits for a full DPB, like the
 * vendor driver) is only drained.
 *
 * Loss: an RTP sequence gap or a TS continuity error inside a video PES drops that frame and every
 * following one up to the next IDR; an IDR request is raised for the RTSP side (rate limited).
 * Audio: LPCM (WFD private stream 1, big endian) or AAC ADTS (faad2, fixed point) -> 48 kHz stereo
 * -> `vf-play -` on a small pipe; or decoded and discarded (sound = 0).
 *
 * Physical memory (above Linux's mem=71M), same windows as luxplay: coefficients 0x057FF000,
 * bitstream 0x05800000 (2 MiB), decoder work 0x05A00000-0x06B00000 (17 MiB, 720p: up to 10 slots),
 * display copies 0x06B00000-0x07000000 (3 x 1280x720). 0x07000000-0x08000000 belongs to Linux
 * (mem=16M@112M). Only one of luxplay / luxmiracast may run. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "vfh264.h"
#include "vplane.h"
#include "vplane_coef.h"
#include "../luxcast/vplane_coef_sharp.h"
#include "neaacdec.h"
#include "media.h"
#include "../dma_window.h"

#define COEF_PHYS	0x057FF000u
#define BS_PHYS		0x05800000u
#define BS_SIZE		0x00200000u
#define WORK_PHYS	0x05A00000u
#define COPY_PHYS	0x06B00000u
#define MAP_PHYS	COEF_PHYS
#define MAP_END		0x07000000u
#define NCOPY		3
#define VIRT(p)		(mem + ((p) - MAP_PHYS))

static uint8_t *mem;
static volatile uint32_t *sys, *ve;
#define SYS(o)	sys[(o) / 4]
#define VE(o)	ve[(o) / 4]
#define H(o)	ve[(0x200 + (o)) / 4]

static struct vfh264 dec;
static struct vfh264_config dcfg;
static struct mc_media_cfg cfg;
static pthread_t th;
static volatile int stop_flag, running;
static int wake[2] = { -1, -1 };
static pthread_mutex_t st_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mc_media_stats st;

int64_t mc_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
int64_t mc_now_ms(void) { return mc_now_us() / 1000; }

/* ---------------------------------------------------------------- hardware ---- */
int mc_media_init(void)
{
#ifdef MC_HOST	/* protocol tests on the laptop: memory instead of hardware, the decoder "finishes" at once */
	sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	mem = mmap(NULL, MAP_END - MAP_PHYS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	return pipe2(wake, O_CLOEXEC | O_NONBLOCK);
#endif
	if (!lux_dma_window_free(MAP_PHYS, MAP_END)) {
		fprintf(stderr, "luxmiracast: decoder memory overlaps Linux RAM or cannot be verified\n");
		return -1;
	}
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);

	if (fd < 0)
		return -1;
	sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18800000);
	ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18802000);
	vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, VP_DE_PHYS);
	mem = mmap(NULL, MAP_END - MAP_PHYS, PROT_READ | PROT_WRITE, MAP_SHARED, fd, MAP_PHYS);
	close(fd);
	if ((void *)sys == MAP_FAILED || (void *)ve == MAP_FAILED || (void *)vp_de == MAP_FAILED || mem == MAP_FAILED)
		return -1;
	if (pipe2(wake, O_CLOEXEC | O_NONBLOCK))
		return -1;
	return 0;
}

int mc_media_wake_fd(void) { return wake[0]; }

static int cur_copy, plane_on;
static unsigned shown_w, shown_h;

static uint32_t copy_y(int k) { return COPY_PHYS + (uint32_t)k * dec.frame_bytes; }

static int hook(void *arg, const struct vfh264_picture *pic, struct vfh264_reg_write *w, int max)
{
	uint32_t y = copy_y(cur_copy);

	(void)arg;
	if (max < 4 || (uint64_t)NCOPY * dec.frame_bytes > MAP_END - COPY_PHYS)
		return 0;			/* decode() refuses to start this picture */
	w[0] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x30, y };			/* copy Y */
	w[1] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x34, y + dec.y_bytes };	/* copy CbCr */
	w[2] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x00, pic->width };		/* 1:1 width */
	w[3] = (struct vfh264_reg_write){ VFH264_REG_SCALER + 0x04, 0x18000000u };		/* vertical flip */
	return 4;
}

static void stop_engine(void)
{
	volatile uint8_t *rst = (volatile uint8_t *)&SYS(0x80);

	*rst = 0x02;
	usleep(50);
	*rst = 0x00;
	VE(0x00) = 1;
}

static void decoder_reset(void)
{
	memset(&dcfg, 0, sizeof(dcfg));
	dcfg.work_phys = WORK_PHYS;
	dcfg.work_size = COPY_PHYS - WORK_PHYS;
	dcfg.queue_virt = VIRT(WORK_PHYS);
	dcfg.scale_en = 1;
	dcfg.hook = hook;
	vfh264_init(&dec, &dcfg);
	memset(VIRT(WORK_PHYS), 0, 0x200000);
}

/* ---------------------------------------------------------------- IDR requests ---- */
static int waiting_idr = 1;
static int64_t last_idr_req_ms;
static volatile int idr_pending;

static void want_idr(void)
{
	int64_t now = mc_now_ms();

	if (now - last_idr_req_ms < 500)
		return;
	last_idr_req_ms = now;
	idr_pending = 1;
	pthread_mutex_lock(&st_lock);
	st.idr_requests++;
	pthread_mutex_unlock(&st_lock);
	if (write(wake[1], "i", 1) < 0) {
		/* full pipe: a request is already signalled */
	}
}

int mc_media_take_idr_request(void)
{
	char b[16];

	while (read(wake[0], b, sizeof(b)) > 0)
		;
	if (!idr_pending)
		return 0;
	idr_pending = 0;
	return 1;
}

/* ---------------------------------------------------------------- video ---- */
static uint8_t vbuf[1536 * 1024];
static struct pes { uint8_t *buf; uint32_t len, cap, expect; int active, corrupt; int64_t pts, t_first_us; } vp, ap;
static uint8_t abuf_pes[64 * 1024];

/* rolling one-second statistics */
static int64_t win_start_ms;
static uint32_t win_frames;
static uint64_t win_lat_sum;
static uint32_t win_lat_max, win_lat_n;

static int au_has_idr(const uint8_t *b, uint32_t n)
{
	uint32_t i;

	for (i = 0; i + 3 < n; i++)
		if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
			uint8_t t = b[i + 3] & 0x1f;

			if (t == 5)
				return 1;
			if (t == 1)
				return 0;		/* first slice is not IDR */
			i += 2;
		}
	return 0;
}

/* run one access unit on the hardware into copy buffer cur_copy; 0 shown, 1 no picture, <0 error */
static int decode_show(const uint8_t *au, uint32_t len, int64_t t_first_us, int64_t pts)
{
	struct vfh264_picture pic;
	struct vfh264_frame f;
	uint32_t st0, st1, cnt, y, c;
	int64_t t0, t_dec, t_in = mc_now_us();	/* t_in: the frame is complete */
	int r, k, done = 0, err;

	if (len + 0x200 > BS_SIZE)
		return -1;
	/* never write into the buffer the engine is scanning out (frames faster than vsync) */
	for (k = 0; k < 40 && plane_on && vp_active_y() == copy_y(cur_copy); k++)
		usleep(1000);
	memcpy(VIRT(BS_PHYS), au, len);
	memset(VIRT(BS_PHYS) + len, 0, 0x200);
	r = vfh264_decode_au(&dec, au, len, BS_PHYS, &pic);
	if (r == VFH264_ERR_NOPIC)
		return 1;
	if (r) {
		fprintf(stderr, "luxmiracast: decoder: %s\n", vfh264_strerror(r));
		return r;
	}
	if ((uint64_t)NCOPY * dec.frame_bytes > MAP_END - COPY_PHYS || pic.n_direct < 4) {
		fprintf(stderr, "luxmiracast: %ux%u is too large for the display buffers\n", pic.width, pic.height);
		vfh264_picture_done(&dec, 1);
		return -100;
	}
	for (k = 0; k < pic.n_direct; k++)
		VE(pic.direct[k].addr - 0x18802000u) = pic.direct[k].value;
	VE(0x00) = 1;
	VE(0x04) = 0;
	VE(0xc0) = (pic.queue_phys & 0x0fffff00u) | 0x10000000u;
	VE(0xc4) = pic.records;
	t0 = mc_now_ms();
	VE(0xc8) = 1;
#ifdef MC_HOST
	VE(0xcc) = 1;
	H(0x8c) = pic.mbs;
	H(0x88) = 0;
#endif
	/* 3.5-10 ms in hardware: poll with short sleeps instead of spinning a whole core */
	while (mc_now_ms() - t0 < 300) {
		if (VE(0xcc) & 1) {
			done = 1;
			break;
		}
		usleep(200);
	}
	st0 = H(0x88);
	VE(0xc0) = 0;
	H(0x88) = 7;
	VE(0xcc) = 1;
	st1 = H(0x88);
#ifdef MC_HOST
	st1 = 0;			/* the write of 7 acknowledges on the hardware; memory keeps it */
#endif
	cnt = H(0x8c) & 0xffff;
	err = !done || ((st0 | st1) & 2) || 2 * cnt < pic.mbs;
	if (err)
		stop_engine();
	vfh264_picture_done(&dec, err);
	while (vfh264_get_output(&dec, &f))	/* display does not use the output queue */
		vfh264_release(&dec, f.slot);
	if (err)
		return -50;
	t_dec = mc_now_us();

	y = copy_y(cur_copy);
	c = y + dec.y_bytes;
	{
		const struct vfh264_sps *s = &dec.sps[dec.active_sps];
		unsigned w = pic.width - s->crop_l - s->crop_r, h = pic.height - s->crop_t - s->crop_b;

		if (!plane_on || w != shown_w || h != shown_h) {
			unsigned dw = 1280, dh = 720;

			if (w * 720 > h * 1280)		/* letterbox / pillarbox */
				dh = h * 1280 / w & ~1u;
			else
				dw = w * 720 / h & ~1u;
			if (vp_coef_sharp_on())	/* the scaler's taps for this ratio (vplane_coef_sharp.h) */
				vp_coef_scaler(VIRT(COEF_PHYS), pic.width, h, dw, dh, 2);
			vp_show(y, c, COEF_PHYS, pic.width, h, (1280 - dw) / 2, (720 - dh) / 2, dw, dh);
			plane_on = 1;
			shown_w = w;
			shown_h = h;
			pthread_mutex_lock(&st_lock);
			st.width = (uint16_t)w;
			st.height = (uint16_t)h;
			pthread_mutex_unlock(&st_lock);
			fprintf(stderr, "luxmiracast: video %ux%u (coded %ux%u) -> %ux%u\n", w, h, pic.width, pic.height, dw, dh);
		} else {
			vp_flip(y, c);
		}
	}
	cur_copy = (cur_copy + 1) % NCOPY;
	{
		int64_t now = mc_now_us();
		uint32_t lat = (uint32_t)(now - t_first_us);

		win_frames++;
		win_lat_sum += lat;
		win_lat_n++;
		if (lat > win_lat_max)
			win_lat_max = lat;
		if (cfg.log_frames) {
			struct timespec rt;

			clock_gettime(CLOCK_REALTIME, &rt);
			/* F realtime_us_at_flip pts90k type first_packet->complete_us complete->decoded_us decoded->flip_us bytes */
			fprintf(stderr, "F %lld %lld %c%s %u %u %u %u\n",
				(long long)rt.tv_sec * 1000000 + rt.tv_nsec / 1000, (long long)pts, pic.type,
				pic.idr ? "I" : "", (unsigned)(t_in - t_first_us), (unsigned)(t_dec - t_in), (unsigned)(now - t_dec), len);
		}
	}
	return 0;
}

static void finish_video(void)
{
	int r;

	if (!vp.active)
		return;
	vp.active = 0;
	if (!vp.len)
		return;
	if (vp.corrupt) {
		waiting_idr = 1;
		want_idr();
		goto drop;
	}
	if (waiting_idr && !au_has_idr(vp.buf, vp.len)) {
		want_idr();
		goto drop;
	}
	r = decode_show(vp.buf, vp.len, vp.t_first_us, vp.pts);
	if (r < 0) {
		pthread_mutex_lock(&st_lock);
		st.decode_errors++;
		pthread_mutex_unlock(&st_lock);
		waiting_idr = 1;
		want_idr();
		return;
	}
	if (r == 0) {
		waiting_idr = 0;
		pthread_mutex_lock(&st_lock);
		st.frames++;
		pthread_mutex_unlock(&st_lock);
	}
	return;
drop:
	pthread_mutex_lock(&st_lock);
	st.dropped++;
	pthread_mutex_unlock(&st_lock);
}

/* ---------------------------------------------------------------- audio ---- */
#define ARING	64
static struct apkt { uint32_t len; int64_t pts; uint8_t *data; } aring[ARING];
static unsigned a_head, a_tail;			/* producer: media thread, consumer: audio thread */
static pthread_mutex_t a_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t a_cond = PTHREAD_COND_INITIALIZER;
static pthread_t ath;
static int a_running, a_stop, atype;
static pid_t a_pid = -1;
static int a_fd = -1;

static void audio_push(const uint8_t *d, uint32_t n, int64_t pts)
{
	uint8_t *copy;

	pthread_mutex_lock(&a_lock);
	if (a_head - a_tail >= ARING || !(copy = malloc(n))) {
		pthread_mutex_unlock(&a_lock);
		return;				/* audio thread behind: drop */
	}
	memcpy(copy, d, n);
	aring[a_head % ARING] = (struct apkt){ n, pts, copy };
	a_head++;
	pthread_cond_signal(&a_cond);
	pthread_mutex_unlock(&a_lock);
	pthread_mutex_lock(&st_lock);
	st.audio_pes++;
	pthread_mutex_unlock(&st_lock);
}

static void finish_audio(void)
{
	if (ap.active && ap.len && !ap.corrupt)
		audio_push(ap.buf, ap.len, ap.pts);
	ap.active = 0;
}

static void audio_out(const int16_t *pcm, uint32_t frames)
{
	const uint8_t *data = (const uint8_t *)pcm;
	size_t sent = 0, len = frames * 4;
	struct pollfd p = { a_fd, POLLOUT, 0 };

	while (a_fd >= 0 && sent < len) {
		ssize_t n;
		pthread_mutex_lock(&a_lock);
		int stopping = a_stop;
		pthread_mutex_unlock(&a_lock);
		if (stopping)
			break;
		n = write(a_fd, data + sent, len - sent);
		if (n > 0) {
			sent += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN && (poll(&p, 1, 20) >= 0 || errno == EINTR))
			continue;	/* let Back interrupt a full speaker pipe */
		close(a_fd);
		a_fd = -1;
	}
	if (sent) {
		pthread_mutex_lock(&st_lock);
		st.pcm_frames += sent / 4;
		pthread_mutex_unlock(&st_lock);
	}
}

static void audio_open(void)
{
	int p[2];
	char vol[16];
	const char *player = "/usr/local/bin/vf-play";
	sigset_t empty;

	if (!cfg.sound || access(player, X_OK) || pipe2(p, O_CLOEXEC))
		return;
	/* Leave the reader blocking: vf-play reads complete PCM chunks. */
	if (fcntl(p[1], F_SETFL, O_NONBLOCK) < 0) {
		close(p[0]);
		close(p[1]);
		return;
	}
	sigemptyset(&empty);
	snprintf(vol, sizeof(vol), "%d", cfg.volume);
	a_pid = fork();
	if (a_pid == 0) {
		close(p[1]);
		if (p[0] == STDIN_FILENO) {
			if (fcntl(STDIN_FILENO, F_SETFD, 0))
				_exit(127);
		} else {
			if (dup2(p[0], STDIN_FILENO) < 0)
				_exit(127);
			close(p[0]);
		}
		int null = open("/dev/null", O_WRONLY);
		if (null >= 0) {
			dup2(null, STDOUT_FILENO);
			dup2(null, STDERR_FILENO);
			if (null > STDERR_FILENO)
				close(null);
		}
		/* The media worker blocks all signals. vf-play handles TERM itself. */
		sigprocmask(SIG_SETMASK, &empty, NULL);
		if (cfg.volume >= 0)
			execl(player, "vf-play", "-v", vol, "-", (char *)NULL);
		else
			execl(player, "vf-play", "-", (char *)NULL);	/* system volume */
		_exit(127);
	}
	close(p[0]);
	if (a_pid < 0) {
		close(p[1]);
		return;
	}
	a_fd = p[1];
	fcntl(a_fd, F_SETPIPE_SZ, 8192);	/* ~43 ms */
}

static int audio_wait(int timeout_ms)
{
	int64_t end = mc_now_ms() + timeout_ms;

	do {
		pid_t pid = waitpid(a_pid, NULL, WNOHANG);
		if (pid == a_pid || (pid < 0 && errno == ECHILD))
			return 1;
		usleep(10000);
	} while (mc_now_ms() < end);
	return 0;
}

static void *audio_main(void *arg)
{
	NeAACDecHandle h = NULL;
	int16_t out[2 * 2048];
	uint32_t pos = 0, step = 1u << 16;	/* 16.16 resampler to 48 kHz */
	unsigned long rate = 0;
	int16_t prev_l = 0, prev_r = 0;

	(void)arg;
	audio_open();
	for (;;) {
		struct apkt pk;
		const uint8_t *d;
		uint32_t n;

		pthread_mutex_lock(&a_lock);
		while (a_head == a_tail && !a_stop)
			pthread_cond_wait(&a_cond, &a_lock);
		if (a_stop) {
			pthread_mutex_unlock(&a_lock);
			break;
		}
		pk = aring[a_tail % ARING];
		a_tail++;
		pthread_mutex_unlock(&a_lock);
		d = pk.data;
		n = pk.len;
		if (atype == MC_AUDIO_LPCM) {
			uint32_t i, frames;

			if (n >= 4 && d[0] == 0xa0) {	/* WFD LPCM header: sub_stream_id, frames, flags, format */
				d += 4;
				n -= 4;
			}
			frames = n / 4;
			while (frames) {
				uint32_t m = frames > 2048 ? 2048 : frames;

				for (i = 0; i < 2 * m; i++)
					out[i] = (int16_t)(d[2 * i] << 8 | d[2 * i + 1]);
				audio_out(out, m);
				d += 4 * m;
				frames -= m;
			}
		} else if (atype == MC_AUDIO_AAC) {
			while (n > 7) {
				NeAACDecFrameInfo info;
				int16_t *pcm;
				uint32_t frames, k = 0;

				if (!h) {
					unsigned char ch = 0;
					NeAACDecConfigurationPtr c;
					long used;

					h = NeAACDecOpen();
					c = NeAACDecGetCurrentConfiguration(h);
					c->outputFormat = FAAD_FMT_16BIT;
					c->downMatrix = 1;
					NeAACDecSetConfiguration(h, c);
					used = NeAACDecInit(h, (unsigned char *)d, n, &rate, &ch);
					if (used < 0 || !rate) {
						NeAACDecClose(h);
						h = NULL;
						break;
					}
					step = (uint32_t)(((uint64_t)rate << 16) / 48000);
					fprintf(stderr, "luxmiracast: AAC %lu Hz, %u ch\n", rate, ch);
					d += used;
					n -= (uint32_t)used;
				}
				pcm = NeAACDecDecode(h, &info, (unsigned char *)d, n);
				if (!info.bytesconsumed)
					break;
				d += info.bytesconsumed;
				n -= (uint32_t)info.bytesconsumed;
				if (info.error || !pcm || !info.channels || !info.samples)
					continue;
				frames = (uint32_t)(info.samples / info.channels);
				if (step == 1u << 16 && info.channels == 2) {
					audio_out(pcm, frames);
					continue;
				}
				while ((pos >> 16) < frames) {	/* linear interpolation, integer only */
					uint32_t q = pos >> 16, fr = pos & 0xffff;
					int16_t l1 = pcm[q * info.channels], r1 = pcm[q * info.channels + (info.channels > 1)];
					int16_t l0 = q ? pcm[(q - 1) * info.channels] : prev_l;
					int16_t r0 = q ? pcm[(q - 1) * info.channels + (info.channels > 1)] : prev_r;

					out[2 * k] = (int16_t)(l0 + (((int32_t)(l1 - l0) * (int32_t)fr) >> 16));
					out[2 * k + 1] = (int16_t)(r0 + (((int32_t)(r1 - r0) * (int32_t)fr) >> 16));
					pos += step;
					if (++k == 2048) {
						audio_out(out, k);
						k = 0;
					}
				}
				pos -= frames << 16;
				prev_l = pcm[(frames - 1) * info.channels];
				prev_r = pcm[(frames - 1) * info.channels + (info.channels > 1)];
				if (k)
					audio_out(out, k);
			}
		}
		free(pk.data);
	}
	if (h)
		NeAACDecClose(h);
	if (a_fd >= 0)
		close(a_fd);
	a_fd = -1;
	if (a_pid > 0 && !audio_wait(200)) {
		kill(a_pid, SIGTERM);
		if (!audio_wait(650)) {	/* allow companion mute and ALSA cleanup */
			kill(a_pid, SIGKILL);
			while (waitpid(a_pid, NULL, 0) < 0 && errno == EINTR)
				;
		}
	}
	a_pid = -1;
	return NULL;
}

static void audio_thread_start(void)
{
	if (a_running || atype == MC_AUDIO_NONE)
		return;
	a_stop = 0;
	a_head = a_tail = 0;
	a_running = !pthread_create(&ath, NULL, audio_main, NULL);
}

static void audio_thread_stop(void)
{
	if (!a_running)
		return;
	pthread_mutex_lock(&a_lock);
	a_stop = 1;
	pthread_cond_signal(&a_cond);
	pthread_mutex_unlock(&a_lock);
	pthread_join(ath, NULL);
	while (a_tail != a_head)
		free(aring[a_tail++ % ARING].data);
	a_running = 0;
}

/* ---------------------------------------------------------------- MPEG-TS ---- */
static int pmt_pid = -1, vpid = -1, apid = -1;
static int v_cc = -1, a_cc = -1;
static int rtp_loss;				/* packets lost just before the current RTP packet */
static int64_t pkt_t_us;			/* arrival time of the current RTP packet */

static void parse_pat(const uint8_t *p, int n)
{
	int off = 1 + p[0], len, i;

	if (off + 8 > n || p[off] != 0x00)
		return;
	len = ((p[off + 1] & 0x0f) << 8) | p[off + 2];
	for (i = off + 8; i + 4 <= off + 3 + len - 4 && i + 4 <= n; i += 4) {
		int prog = (p[i] << 8) | p[i + 1], pid = ((p[i + 2] & 0x1f) << 8) | p[i + 3];

		if (prog) {
			pmt_pid = pid;
			return;
		}
	}
}

static void parse_pmt(const uint8_t *p, int n)
{
	int off = 1 + p[0], len, i, end, pil;
	int nv = -1, na = -1, nat = MC_AUDIO_NONE;

	if (off + 12 > n || p[off] != 0x02)
		return;
	len = ((p[off + 1] & 0x0f) << 8) | p[off + 2];
	end = off + 3 + len - 4;
	if (end > n)
		end = n;
	pil = ((p[off + 10] & 0x0f) << 8) | p[off + 11];
	for (i = off + 12 + pil; i + 5 <= end; i += 5 + (((p[i + 3] & 0x0f) << 8) | p[i + 4])) {
		int type = p[i], pid = ((p[i + 1] & 0x1f) << 8) | p[i + 2];

		if (type == 0x1b && nv < 0)
			nv = pid;
		else if (cfg.video_only)
			continue;
		else if ((type == 0x0f || type == 0x11) && na < 0) {
			na = pid;
			nat = MC_AUDIO_AAC;
		} else if ((type == 0x83 || type == 0x80) && na < 0) {
			na = pid;
			nat = MC_AUDIO_LPCM;
		}
	}
	if (nv != vpid || na != apid || nat != atype) {
		fprintf(stderr, "luxmiracast: PMT video pid 0x%x, audio pid 0x%x (%s)\n", nv, na,
			nat == MC_AUDIO_AAC ? "AAC" : nat == MC_AUDIO_LPCM ? "LPCM" : "none");
		if (na != apid || nat != atype) {
			audio_thread_stop();
			atype = nat;
			apid = na;
			pthread_mutex_lock(&st_lock);
			strcpy(st.audio, nat == MC_AUDIO_AAC ? "AAC" : nat == MC_AUDIO_LPCM ? "LPCM" : "none");
			pthread_mutex_unlock(&st_lock);
			audio_thread_start();
		}
		vpid = nv;
	}
}

/* PES start in a payload unit; returns the offset of the elementary data or -1 */
static int pes_start(struct pes *s, const uint8_t *p, int n)
{
	int hl;
	uint32_t plen;

	if (n < 9 || p[0] || p[1] || p[2] != 1)
		return -1;
	plen = (uint32_t)(p[4] << 8 | p[5]);
	hl = 9 + p[8];
	if (hl > n)
		return -1;
	s->pts = -1;
	if ((p[7] & 0x80) && n >= 14)
		s->pts = ((int64_t)(p[9] & 0x0e) << 29) | (p[10] << 22) | ((p[11] & 0xfe) << 14) | (p[12] << 7) | (p[13] >> 1);
	s->expect = plen ? plen - 3 - p[8] : 0;
	s->len = 0;
	s->active = 1;
	s->corrupt = 0;
	s->t_first_us = pkt_t_us;
	return hl;
}

static void pes_append(struct pes *s, const uint8_t *p, int n)
{
	if (s->len + (uint32_t)n > s->cap) {
		s->corrupt = 1;			/* oversized: drop it */
		return;
	}
	memcpy(s->buf + s->len, p, (size_t)n);
	s->len += (uint32_t)n;
}

static void ts_packet(const uint8_t *p)
{
	int pusi, pid, afc, cc, off = 4, stuffed = 0, n;
	const uint8_t *pl;

	if (p[0] != 0x47)
		return;
	pusi = p[1] & 0x40;
	pid = ((p[1] & 0x1f) << 8) | p[2];
	afc = (p[3] >> 4) & 3;
	cc = p[3] & 15;
	if (afc & 2) {
		int al = p[4], need = 1;

		if (al > 0) {			/* flags + fields; anything beyond that is stuffing */
			uint8_t fl = p[5];

			need += (fl & 0x10 ? 6 : 0) + (fl & 0x08 ? 6 : 0) + (fl & 0x04 ? 1 : 0);
			if ((fl & 0x02) && 4 + need < 188)
				need += 1 + p[5 + need];
			if ((fl & 0x01) && 4 + need < 188)
				need += 1 + p[5 + need];
			stuffed = al > need;
		}
		off = 5 + al;
	}
	if (!(afc & 1) || off >= 188)
		return;
	pl = p + off;
	n = 188 - off;
	if (pid == 0) {
		if (pusi)
			parse_pat(pl, n);
	} else if (pid == pmt_pid) {
		if (pusi)
			parse_pmt(pl, n);
	} else if (pid == vpid) {
		int disc = v_cc >= 0 && cc != ((v_cc + 1) & 15) && cc != v_cc;

		if (v_cc >= 0 && cc == v_cc)
			return;			/* duplicate */
		v_cc = cc;
		if (disc || rtp_loss > 1) {
			vp.corrupt = 1;
			if (!pusi && !vp.active) {	/* the start of a frame was lost */
				waiting_idr = 1;
				want_idr();
			}
		}
		if (pusi) {
			int h;

			if (vp.active)
				finish_video();
			h = pes_start(&vp, pl, n);
			if (h >= 0)
				pes_append(&vp, pl + h, n - h);
		} else if (vp.active) {
			pes_append(&vp, pl, n);
		}
		if (vp.active && ((vp.expect && vp.len >= vp.expect) || (cfg.early_au && stuffed)))
			finish_video();
	} else if (pid == apid) {
		int disc = a_cc >= 0 && cc != ((a_cc + 1) & 15) && cc != a_cc;

		if (a_cc >= 0 && cc == a_cc)
			return;
		a_cc = cc;
		if (disc)
			ap.corrupt = 1;
		if (pusi) {
			int h;

			if (ap.active)
				finish_audio();
			h = pes_start(&ap, pl, n);
			if (h >= 0)
				pes_append(&ap, pl + h, n - h);
		} else if (ap.active) {
			pes_append(&ap, pl, n);
		}
		if (ap.active && ap.expect && ap.len >= ap.expect)
			finish_audio();
	}
}

/* ---------------------------------------------------------------- RTP ---- */
#define HOLD	96
#define HOLD_US	45000
static struct held { int used; uint16_t seq; int64_t t_us; uint16_t len; uint8_t d[1500]; } hold[HOLD];
static int have_seq;
static uint16_t exp_seq;

static void rtp_payload(const uint8_t *d, int n, int64_t t_us)
{
	int i;

	pkt_t_us = t_us;
	for (i = 0; i + 188 <= n; i += 188)
		ts_packet(d + i);
	rtp_loss = 0;
}

/* strip the RTP header; returns payload offset or -1 */
static int rtp_header(const uint8_t *d, int n, uint16_t *seq)
{
	int off;

	if (n < 12 || (d[0] >> 6) != 2)
		return -1;
	off = 12 + 4 * (d[0] & 15);
	if (d[0] & 0x10) {
		if (off + 4 > n)
			return -1;
		off += 4 + 4 * (d[off + 2] << 8 | d[off + 3]);
	}
	if (off > n)
		return -1;
	*seq = (uint16_t)(d[2] << 8 | d[3]);
	return off;
}

static void drain_hold(void)
{
	int again = 1, i;

	while (again) {
		again = 0;
		for (i = 0; i < HOLD; i++)
			if (hold[i].used && hold[i].seq == exp_seq) {
				uint16_t s;
				int off = rtp_header(hold[i].d, hold[i].len, &s);

				hold[i].used = 0;
				if (off >= 0)
					rtp_payload(hold[i].d + off, hold[i].len - off, hold[i].t_us);
				exp_seq++;
				again = 1;
			}
	}
}

/* give up on the missing packets: continue at the oldest held one */
static void skip_gap(void)
{
	int i, best = -1;
	int16_t bd = 0x7fff;

	for (i = 0; i < HOLD; i++)
		if (hold[i].used) {
			int16_t dd = (int16_t)(hold[i].seq - exp_seq);

			if (dd < bd) {
				bd = dd;
				best = i;
			}
		}
	if (best < 0)
		return;
	pthread_mutex_lock(&st_lock);
	st.lost_packets += (uint32_t)bd;
	pthread_mutex_unlock(&st_lock);
	rtp_loss = bd;
	exp_seq = hold[best].seq;
	drain_hold();
}

static void rtp_packet(const uint8_t *d, int n, int64_t t_us)
{
	uint16_t seq;
	int off = rtp_header(d, n, &seq), i, nheld = 0;
	int16_t diff;

	if (off < 0)
		return;
	pthread_mutex_lock(&st_lock);
	st.packets++;
	st.bytes += (uint64_t)n;
	st.last_rx_ms = t_us / 1000;
	pthread_mutex_unlock(&st_lock);
	if (!have_seq) {
		have_seq = 1;
		exp_seq = seq;
	}
	diff = (int16_t)(seq - exp_seq);
	if (diff == 0) {
		rtp_payload(d + off, n - off, t_us);
		exp_seq++;
		drain_hold();
		return;
	}
	if (diff < 0) {
		if (diff < -1000) {		/* source restarted its numbering */
			memset(hold, 0, sizeof(hold));
			exp_seq = seq + 1;
			rtp_loss = 2;
			rtp_payload(d + off, n - off, t_us);
		}
		return;				/* late duplicate */
	}
	for (i = 0; i < HOLD; i++)
		nheld += hold[i].used;
	if (nheld >= HOLD)
		skip_gap();
	for (i = 0; i < HOLD; i++)
		if (!hold[i].used && n <= (int)sizeof(hold[i].d)) {
			hold[i].used = 1;
			hold[i].seq = seq;
			hold[i].t_us = t_us;
			hold[i].len = (uint16_t)n;
			memcpy(hold[i].d, d, (size_t)n);
			break;
		}
	if ((int16_t)(seq - exp_seq) > 0 && nheld + 1 >= HOLD)
		skip_gap();
}

static void hold_timeout(int64_t now)
{
	int i;

	for (i = 0; i < HOLD; i++)
		if (hold[i].used && now - hold[i].t_us > HOLD_US) {
			skip_gap();
			return;
		}
}

/* ---------------------------------------------------------------- thread ---- */
static void *media_main(void *arg)
{
	int fd = (int)(intptr_t)arg, i;
	enum { B = 16 };
	static uint8_t bufs[B][1600];
	struct mmsghdr mm[B];
	struct iovec iov[B];

	memset(mm, 0, sizeof(mm));
	for (i = 0; i < B; i++) {
		iov[i].iov_base = bufs[i];
		iov[i].iov_len = sizeof(bufs[i]);
		mm[i].msg_hdr.msg_iov = &iov[i];
		mm[i].msg_hdr.msg_iovlen = 1;
	}
	win_start_ms = mc_now_ms();
	while (!stop_flag) {
		int n = recvmmsg(fd, mm, B, MSG_WAITFORONE, NULL);
		int64_t now = mc_now_us();

		for (i = 0; i < n; i++)
			rtp_packet(bufs[i], (int)mm[i].msg_len, now);
		hold_timeout(now);
		if (now / 1000 - win_start_ms >= 1000) {
			int64_t dt = now / 1000 - win_start_ms;

			pthread_mutex_lock(&st_lock);
			st.fps_x10 = (uint32_t)(win_frames * 10000 / dt);
			st.lat_us_avg = win_lat_n ? (uint32_t)(win_lat_sum / win_lat_n) : 0;
			st.lat_us_max = win_lat_max;
			pthread_mutex_unlock(&st_lock);
			win_start_ms = now / 1000;
			win_frames = 0;
			win_lat_sum = 0;
			win_lat_max = 0;
			win_lat_n = 0;
		}
	}
	close(fd);
	return NULL;
}

int mc_media_start(const struct mc_media_cfg *c)
{
	struct sockaddr_in a;
	struct timeval tv = { 0, 50000 };
	int fd, one = 1, sz = 2 << 20;

	if (running)
		return -1;
	cfg = *c;
	fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &sz, sizeof(sz)))
		setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz));
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)cfg.rtp_port);
	if (bind(fd, (struct sockaddr *)&a, sizeof(a))) {
		close(fd);
		return -1;
	}
	memset(&st, 0, sizeof(st));
	strcpy(st.audio, "none");
	memcpy(VIRT(COEF_PHYS), vplane_coef, sizeof(vplane_coef));
	decoder_reset();
	vp = (struct pes){ .buf = vbuf, .cap = sizeof(vbuf) };
	ap = (struct pes){ .buf = abuf_pes, .cap = sizeof(abuf_pes) };
	pmt_pid = vpid = apid = -1;
	v_cc = a_cc = -1;
	atype = MC_AUDIO_NONE;
	have_seq = 0;
	memset(hold, 0, sizeof(hold));
	waiting_idr = 1;
	last_idr_req_ms = mc_now_ms();	/* give the source a moment to send its first IDR */
	cur_copy = 0;
	plane_on = 0;
	shown_w = shown_h = 0;
	stop_flag = 0;
	{	/* signals go to the main thread only (the audio thread inherits this) */
		sigset_t all, old;
		int r;

		sigfillset(&all);
		pthread_sigmask(SIG_BLOCK, &all, &old);
		r = pthread_create(&th, NULL, media_main, (void *)(intptr_t)fd);
		pthread_sigmask(SIG_SETMASK, &old, NULL);
		if (r) {
			close(fd);
			return -1;
		}
	}
	running = 1;
	st.active = 1;
	return 0;
}

void mc_media_stop(void)
{
	if (!running)
		return;
	stop_flag = 1;
	pthread_join(th, NULL);
	audio_thread_stop();
	running = 0;
	if (plane_on)
		vp_off();
	plane_on = 0;
	pthread_mutex_lock(&st_lock);
	st.active = 0;
	pthread_mutex_unlock(&st_lock);
}

void mc_media_get_stats(struct mc_media_stats *s)
{
	pthread_mutex_lock(&st_lock);
	*s = st;
	pthread_mutex_unlock(&st_lock);
}
