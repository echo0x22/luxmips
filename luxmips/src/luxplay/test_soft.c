/* SPDX-License-Identifier: GPL-2.0-only */
/* Decode with the software player and write its first framebuffer for comparison. */
#define LUXPLAY_SOFTWARE
#define LUXPLAY_TEST_FB
#define main luxplay_main
#include "luxplay.c"
#undef main

int main(int argc, char **argv)
{
	static uint8_t buf[BS_SIZE];
	unsigned shown = 0;
	int64_t last_pts = INT64_MIN;

	if (argc < 2 || argc > 3 || mp4_open(argv[1]) || open_video())
		return 1;
	for (uint32_t i = 0; i <= mp.v.n; i++) {
		if (i == mp.v.n) {
			if (video_flush() < 0)
				return 1;
		} else {
			int len = mp4_sample(i, buf, sizeof(buf) - 0x1200, !i);
			if (len <= 0 || video_feed(buf, len, i) < 0)
				return 1;
		}
		struct vfh264_frame f;
		int r;
		while ((r = video_receive(&f)) > 0) {
			int64_t pts = vpts_ms(f.decode_index);
			if (pts < last_pts || video_show(&f) < 0)
				return 1;
			last_pts = pts;
			if (!shown && argc == 3) {
				FILE *out = fopen(argv[2], "wb");
				if (!out || fwrite(video_fb, 1, fb_size, out) != fb_size || fclose(out))
					return 1;
			}
			shown++;
			video_release(f.slot);
		}
		if (r < 0)
			return 1;
	}
	printf("CPU video, framebuffer in memory: %u/%u frames, final PTS %lld ms\n",
	       shown, mp.v.n, (long long)last_pts);
	return shown != mp.v.n;
}
