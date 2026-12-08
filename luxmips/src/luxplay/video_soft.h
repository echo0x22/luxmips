/* SPDX-License-Identifier: GPL-2.0-only */
/* Local H.264 playback using the Linux CPU and the ordinary graphics framebuffer. */
#include <linux/fb.h>
#include <sys/cachectl.h>
#include <libavutil/mem.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>

static AVCodecContext *video_codec;
static AVFrame *video_frames[QMAX + 1]; /* ready queue plus the last frame shown */
static struct SwsContext *video_scaler;
static uint8_t *video_fb;
static unsigned fb_width, fb_height, fb_stride;
static size_t fb_size;
static uint8_t *rgb_buffer;
static int64_t decode_ms, convert_ms, copy_ms;
static unsigned paint_count;
#ifdef LUXPLAY_TEST_FB
static unsigned test_decode_delay_us, test_skips;
#endif
#ifndef LUXPLAY_TEST_FB
struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE _IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE _IO(13, 4)
static struct fb_var_screeninfo original_mode;
static int video_fb_fd = -1, mode_changed, mapping_cached;

static void restore_fb(void)
{
	if (video_fb && video_fb != MAP_FAILED)
		munmap(video_fb, fb_size);
	if (mode_changed) {
		struct hcfb_scale unity = { original_mode.xres, original_mode.yres,
					    original_mode.xres, original_mode.yres };
		ioctl(video_fb_fd, HCFBIOSET_SCALE, &unity);
		original_mode.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		ioctl(video_fb_fd, FBIOPUT_VSCREENINFO, &original_mode);
	}
	if (video_fb_fd >= 0)
		close(video_fb_fd);
}
#endif

static int open_video(void)
{
	const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	if (!codec || !(video_codec = avcodec_alloc_context3(codec)))
		return -1;
	video_codec->thread_count = 1;	/* only one Linux CPU */
	video_codec->max_pixels = 1920 * 1088;
	if (avcodec_open2(video_codec, codec, NULL) < 0)
		return -1;
	for (unsigned i = 0; i < QMAX + 1; i++)
		if (!(video_frames[i] = av_frame_alloc()))
			return -1;
#ifdef LUXPLAY_TEST_FB
	fb_width = 640; fb_height = 360; fb_stride = fb_width * 4;
	fb_size = (size_t)fb_stride * fb_height;
	video_fb = calloc(1, fb_size);
	if (!video_fb)
		return -1;
#else
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	video_fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (video_fb_fd < 0 || ioctl(video_fb_fd, FBIOGET_VSCREENINFO, &original_mode))
		return perror("luxplay: framebuffer"), -1;
	atexit(restore_fb);
	var = original_mode;
	if (var.xres == 1280 && var.yres == 720) {
		/* Linux fbdev scales the 640x360 graphics layer to the panel, as for ClassiCube. */
		struct hcfb_scale scale = { 640, 360, 1280, 720 };
		var.xres = var.xres_virtual = 640;
		var.yres = var.yres_virtual = 360;
		var.xoffset = var.yoffset = 0;
		var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(video_fb_fd, FBIOPUT_VSCREENINFO, &var))
			return perror("luxplay: setting framebuffer geometry"), -1;
		mode_changed = 1;
		if (ioctl(video_fb_fd, HCFBIOSET_SCALE, &scale))
			return perror("luxplay: framebuffer scale"), -1;
	}
	if (ioctl(video_fb_fd, FBIOGET_VSCREENINFO, &var) || ioctl(video_fb_fd, FBIOGET_FSCREENINFO, &fix))
		return perror("luxplay: framebuffer geometry"), -1;
	if (var.bits_per_pixel != 32 || var.red.offset != 16 || var.green.offset != 8 ||
	    var.blue.offset || var.xoffset || var.yoffset || !var.xres || !var.yres ||
	    var.xres > 1920 || var.yres > 1080 || var.xres * 4 > fix.line_length ||
	    (uint64_t)fix.line_length * var.yres > fix.smem_len)
		return fprintf(stderr, "luxplay: unsupported framebuffer geometry\n"), -1;
	fb_width = var.xres; fb_height = var.yres; fb_stride = fix.line_length;
	fb_size = (size_t)fb_stride * fb_height;
	mapping_cached = !ioctl(video_fb_fd, HCFBIOSET_MMAP_CACHE, 1);
	video_fb = mmap(NULL, fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, video_fb_fd, 0);
	ioctl(video_fb_fd, HCFBIOSET_MMAP_CACHE, 0);
	if (video_fb == MAP_FAILED)
		return perror("luxplay: framebuffer mapping"), -1;
#endif
	rgb_buffer = av_mallocz(fb_size);
	if (!rgb_buffer)
		return -1;
	for (unsigned y = 0; y < fb_height; y++) {
		uint32_t *row = (uint32_t *)(rgb_buffer + (size_t)y * fb_stride);
		for (unsigned x = 0; x < fb_width; x++)
			row[x] = 0xff000000u;
	}
	return 0;
}

static void video_release(int slot) { av_frame_unref(video_frames[slot]); }

static void video_reset(void)
{
	avcodec_flush_buffers(video_codec);
	for (unsigned i = 0; i < QMAX + 1; i++)
		video_release(i);
}

static int video_feed(uint8_t *au, int len, uint32_t index)
{
	AVPacket pkt = { .data = au, .size = len, .pts = index, .dts = AV_NOPTS_VALUE };

	memset(au + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
	int64_t t0 = now_ms();
#ifdef LUXPLAY_TEST_FB
	if (test_decode_delay_us)
		usleep(test_decode_delay_us);
#endif
	int r = avcodec_send_packet(video_codec, &pkt);
	decode_ms += now_ms() - t0;
	return r;
}

static int video_flush(void) { return avcodec_send_packet(video_codec, NULL); }

static int video_receive(struct vfh264_frame *out)
{
	for (unsigned i = 0; i < QMAX + 1; i++) {
		AVFrame *f = video_frames[i];
		if (f->buf[0])
			continue;
		int64_t t0 = now_ms();
		int err = avcodec_receive_frame(video_codec, f);
		decode_ms += now_ms() - t0;
		if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
			return 0;
		if (err < 0 || f->pts < 0 || f->pts >= mp.v.n)
			return -1;
		out->decode_index = (uint32_t)f->pts;
		out->slot = (int)i;
		return 1;
	}
	return 0;
}

/* The panel is upside down: write framebuffer scanlines in descending address order. */
static int video_show(const struct vfh264_frame *out)
{
	AVFrame *f = video_frames[out->slot];
	unsigned w = fb_width, h = fb_height;
	if (f->width <= 0 || f->height <= 0)
		return -1;
	if ((uint64_t)f->width * h > (uint64_t)f->height * w)
		h = (unsigned)((uint64_t)f->height * w / f->width);
	else
		w = (unsigned)((uint64_t)f->width * h / f->height);
	if (!w || !h)
		return -1;
	int64_t start = now_ms();
	video_scaler = sws_getCachedContext(video_scaler, f->width, f->height, f->format,
		w, h, AV_PIX_FMT_BGRA, SWS_POINT, NULL, NULL, NULL);
	if (!video_scaler)
		return -1;
	unsigned x = (fb_width - w) / 2, y = (fb_height - h) / 2;
	uint8_t *dst[4] = { rgb_buffer + (size_t)(fb_height - 1 - y) * fb_stride + x * 4 };
	int stride[4] = { -(int)fb_stride };
	if (sws_scale(video_scaler, (const uint8_t *const *)f->data, f->linesize,
		      0, f->height, dst, stride) != (int)h)
		return -1;
	int64_t copied = now_ms();
	convert_ms += copied - start;
	memcpy(video_fb, rgb_buffer, fb_size);
#ifndef LUXPLAY_TEST_FB
	if (mapping_cached)
		cacheflush(video_fb, (int)fb_size, DCACHE);
#endif
	copy_ms += now_ms() - copied;
	paint_count++;
	return 0;
}
