/* SPDX-License-Identifier: GPL-2.0-only */
/* Feed local samples to the same hardware receiver and ALSA path as LuxCast. */
#include "../luxcast/lxrx.h"
#include "../luxcast/lxui.h"
#include "../luxcast/lxscreen.h"

static atomic_int rx_pause, rx_seek, rx_failed, rx_stop;
static atomic_int rx_shown;
/* The controls over the picture (lxui_player): UP shows them, DOWN hides them, a pause or a seek
 * shows them for a while; BACK hides them first and stops the film only when they are away. */
static atomic_uint rx_osd_until;		/* lxrx_now_us() / 1000; 0 = hidden (32 bits: no libatomic) */
/* Speed: UP once shows the controls, UP again picks the speed (LEFT/RIGHT), DOWN or BACK leaves
 * that. A new speed restarts the session at the same place, timestamps scaled, sound kept at its
 * pitch by the receiver (lxrx_audio_tempo). */
static atomic_int rx_speed_mode, rx_speed_cur = 100, rx_speed_req;
static const int rx_speeds[] = {50, 75, 100, 125, 150, 200};
#define RX_OSD_MS 5000
static int rx_osd_visible(uint32_t now_ms)
{
	uint32_t until = atomic_load(&rx_osd_until);

	return until && (int32_t)(until - now_ms) > 0;
}

static void rx_event(void *arg, const struct lxrx_event *ev)
{
	uint32_t now;

	(void)arg;
	if (ev->type == LXRX_EV_DECODE_ERROR)
		atomic_store(&rx_failed, 1);
	if (ev->type == LXRX_EV_SHOWN)
		atomic_store(&rx_shown, 1);
	if (ev->type != LXRX_EV_KEY)
		return;
	now = (uint32_t)(lxrx_now_us() / 1000);
	if (atomic_load(&rx_speed_mode)) {
		int n = (int)(sizeof(rx_speeds) / sizeof(rx_speeds[0])), i = 0;
		int cur = atomic_load(&rx_speed_req) ? atomic_load(&rx_speed_req) : atomic_load(&rx_speed_cur);

		while (i < n - 1 && rx_speeds[i] < cur) i++;
		if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
			i += ev->key == KEY_RIGHT ? 1 : -1;
			if (i < 0) i = 0;
			if (i > n - 1) i = n - 1;
			atomic_store(&rx_speed_req, rx_speeds[i]);
		} else if (ev->key == KEY_DOWN || ev->key == KEY_BACK || ev->key == KEY_EXIT || ev->key == KEY_ESC) {
			atomic_store(&rx_speed_mode, 0);
		} else if (ev->key == KEY_STOP) {
			atomic_store(&rx_stop, 1);
		} else if (ev->key == KEY_SPACE || ev->key == KEY_PLAYPAUSE || ev->key == KEY_OK || ev->key == KEY_ENTER) {
			atomic_store(&rx_speed_mode, 0);
		}
		atomic_store(&rx_osd_until, (now + RX_OSD_MS) | 1);
		return;
	}
	if (ev->key == KEY_BACK || ev->key == KEY_EXIT || ev->key == KEY_ESC) {
		if (rx_osd_visible(now))
			atomic_store(&rx_osd_until, 0);
		else
			atomic_store(&rx_stop, 1);
	} else if (ev->key == KEY_STOP) {
		atomic_store(&rx_stop, 1);
	} else if (ev->key == KEY_SPACE || ev->key == KEY_PLAYPAUSE || ev->key == KEY_OK || ev->key == KEY_ENTER) {
		atomic_fetch_xor(&rx_pause, 1);
		atomic_store(&rx_osd_until, (now + RX_OSD_MS) | 1);
	} else if (ev->key == KEY_LEFT || ev->key == KEY_RIGHT) {
		atomic_fetch_add(&rx_seek, ev->key == KEY_LEFT ? -10000 : 10000);
		atomic_store(&rx_osd_until, (now + RX_OSD_MS) | 1);
	} else if (ev->key == KEY_UP) {
		if (rx_osd_visible(now))
			atomic_store(&rx_speed_mode, 1);	/* the controls are up: UP again = speed */
		atomic_store(&rx_osd_until, (now + RX_OSD_MS) | 1);
	} else if (ev->key == KEY_DOWN) {
		atomic_store(&rx_osd_until, 0);
	}
}

static int rx_osd_drawn;		/* 0 = nothing on screen (also after a new session took it) */
static const char *rx_osd_title;

/* draw or clear the controls; called from the feeding loop, at most twice a second */
static void rx_osd_tick(int paused, int64_t pos_ms, int64_t dur_ms)
{
	static int64_t last;
	static int last_paused = -1;
	int64_t now = lxrx_now_us();
	int show = paused || rx_osd_visible((uint32_t)(now / 1000));
	struct lxui_player u;

	if (!show) {
		if (rx_osd_drawn && lxs_foreground())
			lxui_player(NULL);
		rx_osd_drawn = 0;
		return;
	}
	static int last_mode = -1, last_speed;
	int mode = atomic_load(&rx_speed_mode), speed = atomic_load(&rx_speed_req) ? atomic_load(&rx_speed_req) : atomic_load(&rx_speed_cur);
	char speed_text[64];

	if (rx_osd_drawn && paused == last_paused && mode == last_mode && speed == last_speed && now - last < 500000)
		return;
	if (!lxs_foreground())
		return;
	memset(&u, 0, sizeof(u));
	u.brand = lxui_text("ui.player.video");
	u.title = rx_osd_title;
	snprintf(speed_text, sizeof(speed_text), mode ? "%s  \xE2\x80\xB9 %d.%02d\xC3\x97 \xE2\x80\xBA" : "%s %d.%02d\xC3\x97",
		 lxui_text("ui.player.speed"), speed / 100, speed % 100);
	u.state = mode || speed != 100 ? speed_text : paused ? lxui_text("ui.player.paused") : NULL;
	u.pos_ms = pos_ms < 0 ? 0 : (int)pos_ms;
	u.dur_ms = dur_ms > 0 ? (int)dur_ms : 0;
	u.buf_ms = u.pos_ms;
	u.paused = paused;
	if (mode) {
		u.keys[0] = "< >";
		u.keys[1] = lxui_text("ui.player.speed");
		u.keys[2] = "BACK";
		u.keys[3] = lxui_text("ui.player.done");
	} else {
		u.keys[0] = "OK";
		u.keys[1] = paused ? lxui_text("ui.player.play") : lxui_text("ui.player.pause");
		u.keys[2] = "< >";
		u.keys[3] = lxui_text("ui.player.seek");
		u.keys[4] = "UP";
		u.keys[5] = lxui_text("ui.player.speed");
		u.keys[6] = "BACK";
		u.keys[7] = lxui_text("ui.player.stop");
	}
	lxui_player(&u);
	rx_osd_drawn = 1;
	last = now;
	last_paused = paused;
	last_mode = mode;
	last_speed = speed;
}

static int rx_preflight(void)
{
#ifndef LXRX_SIM
	FILE *iomem = fopen("/proc/iomem", "r");
	if (!iomem || !dma_window_free(iomem, MAP_PHYS, MAP_END))
		return fprintf(stderr, "luxplay-rx: cannot reserve video buffers\n"), -1;
	rewind(iomem);
	if (!dma_window_free(iomem, VFRT_STAGE0_PHYS, MAP_PHYS))
		setenv("VFRT_AUDIO", "0", 1);
	fclose(iomem);
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0)
		return -1;
	volatile uint32_t *s = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x18800000);
	close(fd);
	if ((void *)s == MAP_FAILED)
		return -1;
	int gated = (s[0x60/4] & (1u << 13)) || (s[0x64/4] & 2) || (s[0x80/4] & 2);
	munmap((void *)s, 4096);
	if (gated)
		return fprintf(stderr, "luxplay-rx: video engine gated or held in reset\n"), -1;
#endif
	return 0;
}

static int64_t sample_us(int64_t ticks, uint32_t hz)
{
	return ticks / hz * 1000000 + ticks % hz * 1000000 / hz;
}

/* What skipping video sample i would cost the pictures after it:
 *   0  I or P: later pictures are predicted from it, it cannot go;
 *   1  B used as a reference: only B-frames are predicted from it, but vfh264 cannot lose it
 *      (the next P-frame fails with "bitstream error"), so it stays;
 *   2  not a reference (nal_ref_idc == 0): can always go.
 * Read from the first slice header of the sample: [S 7.3.3] first_mb_in_slice, slice_type. */
static unsigned ue_bits(const uint8_t *p, unsigned nbits, unsigned *bit)
{
	unsigned zeros = 0, v = 0;

	while (*bit < nbits && !((p[*bit >> 3] >> (7 - (*bit & 7))) & 1)) { zeros++; (*bit)++; }
	(*bit)++;
	for (unsigned k = 0; k < zeros && *bit < nbits; k++, (*bit)++)
		v = v << 1 | ((p[*bit >> 3] >> (7 - (*bit & 7))) & 1);
	return (1u << zeros) - 1 + v;
}

static int mp4_sample_class(uint32_t i)
{
	if (i >= mp.v.n || mp.v.s[i].key || !mp.nal_len || mp.nal_len > 4)
		return 0;
	uint64_t base = mp.v.s[i].off;
	uint32_t sz = mp.v.s[i].size;
	uint32_t o = 0;
	uint8_t hdr[8];
	for (int n = 0; n < 8 && o + mp.nal_len + 4 <= sz; n++) {
		if (mp_pread(hdr, mp.nal_len + 4, base + o) != (ssize_t)(mp.nal_len + 4))
			return 0;
		uint32_t nl = 0;
		for (uint32_t q = 0; q < mp.nal_len; q++)
			nl = (nl << 8) | hdr[q];
		uint8_t nal = hdr[mp.nal_len];
		uint8_t ntype = nal & 0x1fu;
		uint8_t nri = (nal >> 5) & 3u;
		if (ntype >= 1 && ntype <= 5) {
			unsigned bit = 0, type;

			if (ntype == 5)
				return 0;
			if (nri == 0)
				return 2;
			ue_bits(hdr + mp.nal_len + 1, 24, &bit);		/* first_mb_in_slice */
			type = ue_bits(hdr + mp.nal_len + 1, 24, &bit);
			return bit <= 24 && type % 5 == 1 ? 1 : 0;	/* B */
		}
		if (!nl || nl > sz - (o + mp.nal_len))
			return 0;
		o += mp.nal_len + nl;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static uint8_t au[BS_SIZE - 0x1000];
	struct lxrx_opts opts;
	struct lxrx_stats st = {0};
	uint32_t vi = 0, ai = 0, first = 0;
	int failed = 0, paused = 0, seek_pending = 0, logged = 0, played_to_end = 0;
	int speed = 100;	/* percent: media time runs speed/100 as fast as the wall clock */
	if (getenv("LUXPLAY_SPEED")) {	/* tests: start at this speed */
		speed = atoi(getenv("LUXPLAY_SPEED"));
		speed = speed < 50 ? 50 : speed > 200 ? 200 : speed;
		atomic_store(&rx_speed_cur, speed);
	}
	int64_t position_ms = getenv("LUXPLAY_START_MS") ? atoll(getenv("LUXPLAY_START_MS")) : 0;	/* tests: start here,
							 * as a seek or a new speed does */
#define SC(us) ((int64_t)(us) * 100 / speed)		/* media time -> wall time */
#define UNSC(us) ((int64_t)(us) * speed / 100)		/* wall time -> media time */
	long rate = 0;
	unsigned char channels = 0;
	int64_t origin = 0, epoch, pause_time = 0, last_pts = 0;
	const char *log = getenv("LUXPLAY_LOG");
	const int trace = getenv("LUXPLAY_TRACE") != NULL;	/* every frame fed or skipped, on stderr */

	if (argc == 3 && !strcmp(argv[1], "--probe")) {
		if (mp4_open(argv[2])) {
			printf("probe: mp4_open failed\n");
			return 1;
		}
		printf("probe: %ux%u v=%u a=%u v0=%llu a0=%llu size=%llu ps_len=%u\n",
		       mp.w, mp.h, mp.v.n, mp.a.n,
		       mp.v.n ? (unsigned long long)mp.v.s[0].off : 0ULL,
		       mp.a.n ? (unsigned long long)mp.a.s[0].off : 0ULL,
		       (unsigned long long)mp.file_size, mp.ps_len);
		uint32_t keys = 0, first_gop = 0;
		for (uint32_t k = 0; k < mp.v.n; k++) {
			if (mp.v.s[k].key) {
				if (keys == 1) first_gop = k;
				keys++;
			}
		}
		printf("probe: keyframes=%u first_gop=%u v_ts=%u a_ts=%u\n", keys, first_gop, mp.v.timescale, mp.a.timescale);
		for (uint32_t k = 0; k < 8 && k < mp.v.n; k++)
			printf("  v[%u] off=%llu sz=%u dts=%lld cts=%lld key=%u\n", k,
			       (unsigned long long)mp.v.s[k].off, mp.v.s[k].size,
			       (long long)sample_us(mp.v.s[k].dts, mp.v.timescale),
			       (long long)sample_us(mp.v.s[k].cts, mp.v.timescale), mp.v.s[k].key);
		for (uint32_t k = 0; k < 8 && k < mp.a.n; k++)
			printf("  a[%u] off=%llu sz=%u dts=%lld\n", k,
			       (unsigned long long)mp.a.s[k].off, mp.a.s[k].size,
			       (long long)sample_us(mp.a.s[k].dts, mp.a.timescale));
		if (mp.is_mtp) {
			uint8_t *tmp = malloc(524288);
			int64_t t0 = lxrx_now_us();
			size_t tot = 0;
			for (int j = 0; j < 8; j++) {
				ssize_t g = mtp_stream_pread_ex(&mp.mtp, tmp, 524288, mp.v.s[0].off + (uint64_t)j * 524288, 524288, 0);
				if (g <= 0) { printf("  bench err at %d: %zd\n", j, g); break; }
				tot += (size_t)g;
			}
			int64_t dt = lxrx_now_us() - t0;
			printf("  bench 4MB: got=%zu bytes in %lld ms (%lld KB/s)\n",
			       tot, (long long)(dt / 1000), dt > 0 ? (long long)((int64_t)tot * 1000 / dt) : 0LL);
			free(tmp);
		}
		return 0;
	}
	if (argc != 2)
		return fprintf(stderr, "usage: luxplay-rx FILE.mp4\n"), 1;
	progress_fd = open(log ? log : "/var/log/luxplay-last.log", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
	playback_stage("opening local MP4 for receiver");
	{
		const char *name = getenv("LUXPLAY_TITLE");	/* the menu's name for a phone's file */
		const char *slash = strrchr(argv[1], '/');

		rx_osd_title = name && *name ? name : slash ? slash + 1 : argv[1];
	}
	if (mp4_open(argv[1]) || rx_preflight())
		return 1;
	if (mp.is_mtp)
		mtp_stream_enable_prefetch(&mp.mtp);
	{
		char meta[160];
		snprintf(meta, sizeof(meta), "mp4 %ux%u v=%u a=%u size=%llu",
		         mp.w, mp.h, mp.v.n, mp.a.n, (unsigned long long)mp.file_size);
		playback_stage(meta);
	}
	if (mp.a.n && !(getenv("LUXPLAY_NULL_AUDIO") && atoi(getenv("LUXPLAY_NULL_AUDIO")))) {
		unsigned long hz = 0;
		NeAACDecHandle h = NeAACDecOpen();
		if (h) {
			if (NeAACDecInit2(h, mp.asc, mp.asc_len, &hz, &channels) >= 0)
				rate = (long)hz;
			NeAACDecClose(h);
		}
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_signal); signal(SIGINT, on_signal); signal(SIGHUP, on_signal);
	lxrx_opts_default(&opts);
	/* From a phone: 700 ms of latency in the receiver and 350 ms of lead in the feeder below. The
	 * receiver's queue of compressed frames then spans 1.1 s (66 of its 90 slots at 60 fps, about
	 * 10 MB of a 9.5 MB/s film). 1000 + 900 ms was never reached by the old 512 KiB reader; with
	 * 2 MiB blocks it was, overflowed the queue in 2 s and ended the film as a decode error. */
	opts.latency_ms = mp.is_mtp ? 700 : 120;
	opts.local_keys = 1;
	opts.event = rx_event;
	opts.label = "Local Media";
	uint32_t v_skipped = 0, slips = 0, resyncs = 0;
	int drop_to_key = 0, after_resync = 0;
	int64_t catchup_ms = 0;
	const int force_level = getenv("LUXPLAY_SKIP_LEVEL") ? atoi(getenv("LUXPLAY_SKIP_LEVEL")) : -1;	/* tests */
	int64_t slipped_us = 0;
open_session:
	playback_stage("opening receiver");
	struct lxrx *rx = lxrx_open(&opts);
	if (!rx)
		return fprintf(stderr, "luxplay-rx: %s\n", lxrx_error), 1;

	lxrx_file_clock(rx, 1);
	lxrx_audio_tempo(rx, speed);
	catchup_ms = position_ms;	/* frames before this are decoded, not watched: never a reason to jump */
	rx_osd_drawn = 0;		/* a new session cleared the screen */
	first = vi = keyframe_at(position_ms);
	for (ai = 0; ai + 1 < mp.a.n &&
	     sample_us(mp.a.s[ai + 1].cts, mp.a.timescale) <= position_ms * 1000; ai++)
		;
	/* Advance timestamps monotonically across seeks. Locally known presentation times
	 * remove network jitter from the receiver's arrival-clock estimate. */
	if (lxrx_video_start(rx, LXRX_H264, mp.w, mp.h) ||
	    (rate && lxrx_audio_start(rx, LXRX_AAC, rate, channels, mp.asc, mp.asc_len))) {
		failed = 1;
		goto done;
	}
	playback_stage("receiver ready to accept local samples");
	/* The ALSA/companion worker starts asynchronously. Leave room for its cold start
	 * before the first sample is due; timestamps for both tracks share this origin.
	 * Note: lxrx already adds opts.latency_ms on top of pts, so don't double-add it here. */
	epoch = lxrx_now_us() + (rate ? 120000 : 0);
	origin = epoch - SC(position_ms * 1000);
	last_pts = epoch;
	while (!quit && !atomic_load(&rx_stop) && !atomic_load(&rx_failed)) {
		int seek = atomic_exchange(&rx_seek, 0);
		int pause = atomic_exchange(&rx_pause, 0);
		int want = atomic_exchange(&rx_speed_req, 0);

		if (want && want != speed) {	/* a new speed: the same place, a new session */
			if (!paused)
				position_ms = UNSC(lxrx_now_us() - origin - opts.latency_ms * 1000LL) / 1000;
			if (position_ms < 0) position_ms = 0;
			speed = want;
			atomic_store(&rx_speed_cur, speed);
			if (!paused) {
				lxrx_close(rx);
				goto open_session;
			}
			seek_pending = 1;
		}
		if (pause || seek) {
			int64_t now = lxrx_now_us();
			if (!paused)
				position_ms = UNSC(now - origin) / 1000;
			if (seek) {
				position_ms += seek;
				if (position_ms < 0) position_ms = 0;
				int64_t end = vpts_ms(mp.v.n - 1);
				if (position_ms > end) position_ms = end;
				seek_pending = 1;
			}
			if (pause && !paused) {
				pause_time = now;
				paused = 1;
				lxrx_audio_stop(rx);
				playback_stage("receiver paused");
			} else if (pause) {
				paused = 0;
				origin += now - pause_time + (rate ? 180000 : 0);
				if (!seek_pending && rate &&
				    lxrx_audio_start(rx, LXRX_AAC, rate, channels, mp.asc, mp.asc_len)) {
					failed = 1;
					break;
				}
				playback_stage("receiver resumed");
			}
			if (!paused && seek_pending) {
				/* Decoder, presenter and their buffers must finish the old stream before a seek. */
				lxrx_close(rx);
				seek_pending = 0;
				goto open_session;
			}
		}
		{
			int64_t at = paused ? position_ms : UNSC(lxrx_now_us() - origin - opts.latency_ms * 1000LL) / 1000;

			rx_osd_tick(paused, at < position_ms ? position_ms : at, vpts_ms(mp.v.n - 1));
		}
		if (paused) { usleep(10000); continue; }
		if (!logged && atomic_load(&rx_shown)) {
			playback_stage("first receiver frame presented");
			logged = 1;
		}
		if (vi == mp.v.n && (!rate || ai == mp.a.n)) {
			int drained = lxrx_video_drain(rx);
			if (drained < 0 || lxrx_now_us() > last_pts + 3000000) { failed = 1; break; }
			if (drained && lxrx_now_us() >= last_pts + (opts.latency_ms + 80) * 1000LL) {
				played_to_end = 1;
				break;
			}
			usleep(5000);
			continue;
		}
		int64_t now = lxrx_now_us();
		int64_t vd = vi < mp.v.n ? SC(sample_us(mp.v.s[vi].dts, mp.v.timescale)) : INT64_MAX;
		int64_t ad = rate && ai < mp.a.n ? SC(sample_us(mp.a.s[ai].dts, mp.a.timescale)) : INT64_MAX;
		/* Feed video and audio in strict file/DTS order, so reads from a phone stay sequential
		 * (anything else costs a transaction, ~9 ms each), and keep a lead into the receiver's
		 * queues of compressed samples: with its latency, the cushion for a slow block. */
		int video = vd <= ad;
		int64_t lead = mp.is_mtp ? 350000 : 100000;
		int64_t wait = origin + (video ? vd : ad) - now - lead;
		if (wait > 0) {
			usleep((useconds_t)(wait > 10000 ? 10000 : wait));
			continue;
		}
		/* The source could not keep up (a phone slower than the film): the receiver would throw
		 * away every audio packet that reaches it after its time (77 % of them in one run, heard
		 * as broken sound). Hold the film instead: once a sample is this late, the whole timeline
		 * moves by the delay, a short pause with clean sound on both sides of it. */
		{
			int64_t late = now - (origin + (video ? vd : ad));
			int64_t limit = (int64_t)opts.latency_ms * 1000 - 300000;

			if (limit < 60000) limit = 60000;
			if (late > limit && vi > first + 1) {
				origin += late;
				slipped_us += late;
				slips++;
			}
		}
		if (video) {
			/* The decoder is behind (the CPU is shared with the reader): wait rather than fill
			 * its queue, which it would clear and report as a decode error, ending the film. */
			int room = lxrx_video_room(rx), backlog = lxrx_video_backlog_ms(rx);

			if (room < 6) {
				usleep(2000);
				continue;
			}
			/* A decoder that is behind shows every frame late: the picture trails the sound, by
			 * 2.5 s once its queue is full (1080p60 from a phone: decoder and display manage about
			 * 32 frames a second next to the USB reads). Slightly behind, the non-reference frames
			 * go (below: 30 of 60 a second); 300 ms behind, everything up to the next key frame
			 * goes: a still picture for part of a second, and sound and picture together again. */
			if (drop_to_key || (backlog > 300 && !mp.v.s[vi].key && vi > first + 1 && vpts_ms(vi) > catchup_ms)) {
				if (!drop_to_key) {
					lxrx_video_resync(rx);
					drop_to_key = 1;
					resyncs++;
				}
				if (!mp.v.s[vi].key) {
					vi++;
					v_skipped++;
					continue;
				}
				drop_to_key = 0;
				after_resync = 1;
			}
			uint32_t i = vi++;
			/* the first frame, and the key frame after a resync (the decoder starts over and needs
			 * the parameter sets again: without them every frame was a "bitstream error") */
			int force_ps = (i == first) || after_resync;
			after_resync = 0;
			/* When the lead shrinks (from a phone: under 120 of its 350 ms) or the decoder falls
			 * behind, pictures that nothing later needs (nal_ref_idc == 0) are not decoded: their
			 * bytes are still read, the file is interleaved, but the copies and the decoder's time
			 * are saved. (B-frames that other B-frames are predicted from cannot go the same way:
			 * vfh264 answers the next P-frame with "bitstream error" and waits for an IDR.) */
			int64_t skip_thresh = mp.is_mtp ? 120000 : -150000;
			int level = origin + vd < now + skip_thresh || room < 16 || backlog > 40 ||
				    vpts_ms(i) < catchup_ms;	/* before the place we came back to */

			if (force_level >= 0) level = force_level;
			if (!force_ps && level && mp4_sample_class(i) == 2) {
				if (trace)
					fprintf(stderr, "v[%u] skipped (not a reference)\n", i);
				v_skipped++;
				continue;
			}
			int64_t pts = origin + SC(sample_us(mp.v.s[i].cts, mp.v.timescale));
			if (last_pts < pts) last_pts = pts;
			int len = mp4_sample(i, au, sizeof(au) - 512, force_ps);
			if (trace)
				fprintf(stderr, "v[%u] off=%llu size=%u key=%u len=%d pts=%lld ms room=%d: %02x %02x %02x %02x %02x %02x\n", i,
					(unsigned long long)mp.v.s[i].off, mp.v.s[i].size, mp.v.s[i].key, len, (long long)(pts / 1000), room,
					au[0], au[1], au[2], au[3], au[4], au[5]);
			if (i == first) {
				playback_stage("submitting receiver IDR");
				lxrx_video_resync(rx);	/* the key frame at a later place may be no IDR (open GOP) */
			}
			if (len <= 0 || lxrx_video_frame(rx, au, len, pts, pts) < 0) { failed = 1; break; }
		} else {
			uint32_t i = ai++;
			int64_t pts = origin + SC(sample_us(mp.a.s[i].cts, mp.a.timescale));
			if (last_pts < pts) last_pts = pts;
			uint8_t *data = readat(mp.a.s[i].off, mp.a.s[i].size);
			if (!data || lxrx_audio_frame(rx, data, mp.a.s[i].size, pts, pts) < 0) failed = 1;
			free(data);
			if (failed) break;
		}
	}
done:
	playback_stage("closing receiver");
	if (rx_osd_drawn && lxs_foreground())
		lxui_player(NULL);
	lxrx_audio_stop(rx);
	lxrx_stats(rx, &st);
	lxrx_close(rx);
	failed |= atomic_load(&rx_failed) || (played_to_end && (!st.v_shown || st.v_errors));
	fprintf(stderr, "luxplay-rx: %u frames shown, %u dropped; %u submitted, %u decode errors; "
		"audio %u packets, %u late, %u underruns; final PTS %lld ms (skip=%u dec=%dus); "
		"held %u times, %lld ms; picture behind sound %d ms (worst %d), %u jumps to a key frame\n",
		st.v_shown, st.v_dropped, st.v_in, st.v_errors,
		st.a_in, st.a_late, st.a_underruns,
		(long long)((st.last_shown_pts - origin) / 1000), v_skipped, st.decode_us,
		slips, (long long)(slipped_us / 1000), st.v_lag_ms, st.v_lag_max_ms, resyncs);
	{
		char msg[256];
		snprintf(msg, sizeof(msg), "%s (shown=%u drop=%u skip=%u in=%u err=%u dec=%dus a=%u late=%u und=%u held=%u/%lldms vlag=%d/%dms jumps=%u lxrx='%s')",
		         failed ? "receiver failed" : "receiver complete",
		         st.v_shown, st.v_dropped, v_skipped, st.v_in, st.v_errors, st.decode_us,
		         st.a_in, st.a_late, st.a_underruns, slips, (long long)(slipped_us / 1000),
		         st.v_lag_ms, st.v_lag_max_ms, resyncs, lxrx_error);
		playback_stage(msg);
	}
	return failed;
}
