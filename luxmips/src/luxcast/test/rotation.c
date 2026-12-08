/* SPDX-License-Identifier: GPL-2.0-only */
/* Simulated DE register inspection, with the production decoder and presenter threads. */
#ifndef LXRX_SIM
#error "offline regression requires the simulated hardware"
#endif
#include "../lxrx.c"

static struct lxrx *rx;
static unsigned shown[3], frame_mask[3];
static int bad_geometry;
enum { PER_PHASE = 10, FRAMES = 3 * PER_PHASE, INTERVAL = 50000 };

static unsigned decoded[3], layout_changes;
static int segment = -1, bad_layout;
int __real_vfh264_decode_au(struct vfh264 *, const uint8_t *, size_t, uint32_t, struct vfh264_picture *);

/* Check the first IDR even when the real-time presenter skips a late frame. */
int __wrap_vfh264_decode_au(struct vfh264 *d, const uint8_t *au, size_t len,
			    uint32_t phys, struct vfh264_picture *pic)
{
	int rc = __real_vfh264_decode_au(d, au, len, phys, pic);
	if (rc == VFH264_ERR_NOSLOT && pic->width) layout_changes++;
	if (rc != VFH264_OK) return rc;
	if (pic->idr) segment++;
	if (segment < 0 || segment >= 3) abort();
	unsigned w = segment == 1 ? 1280 : 720, h = segment == 1 ? 720 : 1280;
	if (pic->width != w || pic->height != h || pic->y_phys < WORK_PHYS ||
	    pic->c_phys != pic->y_phys + d->y_bytes || pic->y_phys + d->frame_bytes > COPY_PHYS ||
	    (uint64_t)(pic->slot+1) * d->frame_bytes > MAP_END-COPY_PHYS) bad_layout = 1;
	decoded[segment]++;
	return rc;
}

static void observed(void *arg, const struct lxrx_event *e)
{
	if (e->type != LXRX_EV_SHOWN) return;
	int phase = (int)(e->pts_us / (PER_PHASE * INTERVAL));
	if (phase < 0 || phase >= 3) abort();
	unsigned width = phase == 1 ? 1280 : 720, height = phase == 1 ? 720 : 1280;
	unsigned dw = phase == 1 ? LXS_W : (width * LXS_H / height) & ~1u;
	unsigned dh = phase == 1 ? (height * LXS_W / width) & ~1u : LXS_H;
	unsigned x = (LXS_W - dw) / 2, y = (LXS_H - dh) / 2;
	pthread_mutex_lock(&rx->pl_mu);
	uint32_t luma = VP_RD(0x164), chroma = VP_RD(0x16c);
	if (!rx->plane_on || luma < COPY_PHYS || chroma != luma + vp_plane_size(width, height) ||
	    (uint64_t)chroma + vp_plane_size(width, height / 2) > MAP_END ||
	    ((VP_RD(0x178) >> 16) & 0x1ff) != vp_wmb(width) || VP_RD(0x17c) != ((height << 16) | width) ||
	    VP_RD(0x180) != ((x << 16) | (x + dw - 1)) ||
	    VP_RD(0x184) != ((y << 16) | (y + dh - 1)) ||
	    VP_RD(0x964) != VP_RD(0x164)) bad_geometry = 1;
	pthread_mutex_unlock(&rx->pl_mu);
	shown[phase]++;
	frame_mask[phase] |= 1u << (e->pts_us / INTERVAL % PER_PHASE);
}

int main(int argc, char **argv)
{
	if (argc != 2) return 2;
	FILE *f = fopen(argv[1], "rb");
	if (!f) return 2;
	long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
	uint8_t *data = size > 0 && size <= 16*1024*1024 && !fseek(f, 0, SEEK_SET) ? malloc(size) : NULL;
	int complete = data && fread(data, 1, size, f) == (size_t)size;
	fclose(f);
	if (!complete) return 2;
	uint32_t offsets[FRAMES+1];
	if (vfh264_split_au(data, size, offsets, FRAMES) != FRAMES) return 2;
	offsets[FRAMES] = size;
	struct lxrx_opts opts;
	lxrx_opts_default(&opts);
	opts.sync = 0;
	opts.latency_ms = 0;
	opts.event = observed;
	rx = lxrx_open(&opts);
	if (!rx || lxrx_video_start(rx, LXRX_H264, 0, 0)) return 2;
	int64_t start = lxrx_now_us();
	for (int i = 0; i < FRAMES; i++) {
		int64_t pts = i * INTERVAL;
		int64_t delay = start + pts - lxrx_now_us();
		if (delay > 0) usleep(delay);
		const uint8_t *au = data + offsets[i];
		size_t len = offsets[i+1] - offsets[i];
		if (i == 2 * PER_PHASE) {
			/* The final rotation delivers parameter sets in their own packet. */
			size_t split = 0;
			while (split + 4 < len &&
			       !(au[split] == 0 && au[split+1] == 0 && au[split+2] == 1 &&
			         (au[split+3] & 31) == 5)) split++;
			if (!split || split + 4 >= len || lxrx_video_frame(rx, au, split, pts, 0)) return 2;
			au += split;
			len -= split;
		}
		if (lxrx_video_frame(rx, au, len, pts, 0)) return 2;
	}
	free(data);
	int64_t end = lxrx_now_us() + 5000000;
	int drained;
	while (!(drained = lxrx_video_drain(rx)) && lxrx_now_us() < end) usleep(2000);
	lxrx_close(rx);
	printf("portrait=%u landscape=%u portrait=%u, bad geometry=%d\n",
	       shown[0], shown[1], shown[2], bad_geometry);
	for (int i = 0; i < 3; i++) {
		/* All pictures decoded, with sustained presentation in every orientation. */
		if (decoded[i] != PER_PHASE || !(frame_mask[i] & 0x380) || shown[i] < 6) {
			fprintf(stderr, "phase %d shown-picture mask 0x%x\n", i, frame_mask[i]);
			return 1;
		}
	}
	printf("decoded=%u/%u/%u, scanout retirements=%u, bad allocation=%d\n",
	       decoded[0], decoded[1], decoded[2], layout_changes, bad_layout);
	return drained != 1 || bad_geometry || bad_layout || layout_changes != 2;
}
