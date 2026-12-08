/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise the MIPS demuxer, decoder queues and fixed-point AAC without DMA or devices.
 * Build this in place of luxplay.c with the same libraries, run once per input MP4. */
#define main luxplay_main
#include "luxplay.c"
#undef main

static int map_allows(const char *entries)
{
	FILE *f = fmemopen((void *)entries, strlen(entries), "r");
	int ok = f && dma_window_free(f, MAP_PHYS, MAP_END);

	if (f)
		fclose(f);
	return ok;
}

/* Exercise Back while vf-play is alive but no longer reading the PCM pipe. */
static void *write_blocked_pcm(void *arg)
{
	static int16_t pcm[8192];

	(void)arg;
	while (!audio_out(pcm, 4096))
		;
	return NULL;
}

static int pcm_stop_test(void)
{
	int p[2];
	if (pipe2(p, O_NONBLOCK | O_CLOEXEC))
		return -1;
	au_s.fd = p[1];
	au_s.running = !pthread_create(&au_s.th, NULL, write_blocked_pcm, NULL);
	if (!au_s.running) {
		close(p[0]); close(p[1]);
		return -1;
	}
	usleep(100000);
	int64_t start = now_ms();
	alarm(2);
	audio_stop();
	alarm(0);
	close(p[0]);
	return now_ms() - start < 1000 ? 0 : -1;
}

int main(int argc, char **argv)
{
	static uint8_t buf[BS_SIZE];
	struct vfh264_config cfg = {
		.work_phys = WORK_PHYS, .work_size = COPY_PHYS - WORK_PHYS,
		.scale_en = 1, .hook = hook
	};
	uint32_t shown = 0, aac = 0, bad = 0;
	int last_slot = -1;

	if (!map_allows("00000000-046fffff : System RAM\n") ||
	    map_allows("00000000-046fffff : System RAM\n04c80000-07ffffff : System RAM\n") ||
	    map_allows("00000000-00000000 : System RAM\n") || map_allows(""))
		return 1;
	if (pcm_stop_test())
		return fprintf(stderr, "full PCM pipe did not stop\n"), 1;
	if (argc != 2 || mp4_open(argv[1]))
		return fprintf(stderr, "MP4 open failed\n"), 1;
	cfg.max_slots = display_slots();
	cfg.queue_virt = calloc(1, VFH264_QUEUE_BYTES);
	if (!cfg.queue_virt || vfh264_init(&dec, &cfg))
		return 1;
	uint32_t next = 0;
	while (next < mp.v.n || qn) {
		if (qn < QMAX - 1 && next < mp.v.n) {
			struct vfh264_picture pic;
			int len = mp4_sample(next, buf, sizeof(buf) - 0x1200, !next);
			int r = len > 0 ? vfh264_decode_au(&dec, buf, len, BS_PHYS, &pic) : VFH264_ERR_BITSTREAM;
			if (r || pic.slot < 0 || (uint64_t)(pic.slot + 1) * dec.frame_bytes > MAP_END - COPY_PHYS)
				return fprintf(stderr, "video sample %u: %s\n", next, vfh264_strerror(r)), 1;
			vfh264_picture_done(&dec, 0);
			if (++next == mp.v.n)
				vfh264_flush(&dec);
		}
		while (qn < QMAX && vfh264_get_output(&dec, &q[qn]))
			qn++;
		if (!qn || (qn < QMAX - 1 && next < mp.v.n))
			continue;
		if (last_slot >= 0)
			vfh264_release(&dec, last_slot);
		last_slot = q[0].slot;
		memmove(q, q + 1, (size_t)--qn * sizeof(q[0]));
		shown++;
		if (next == mp.v.n && qn < QMAX && vfh264_get_output(&dec, &q[qn]))
			qn++;
	}
	if (mp.a.n) {
		NeAACDecHandle h = aac_open();
		if (!h)
			return 1;
		for (uint32_t i = 0; i < mp.a.n; i++) {
			struct sample *s = &mp.a.s[i];
			uint8_t *data = readat(s->off, s->size);
			NeAACDecFrameInfo info;
			if (!data)
				return 1;
			NeAACDecDecode(h, &info, data, s->size);
			free(data);
			bad += !!info.error;
			aac += !!info.samples;
		}
		NeAACDecClose(h);
	}
	printf("%s: %u/%u video frames; AAC %u frames with PCM, %u errors\n", argv[1], shown, mp.v.n, aac, bad);
	return shown != mp.v.n || bad || (mp.a.n && !aac);
}
