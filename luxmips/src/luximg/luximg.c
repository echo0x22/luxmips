/* SPDX-License-Identifier: GPL-2.0-only */
/* luximg: fast, isolated multi-format image decoder for LuxMIPS (MIPS 74Kc DSP R2).
 *
 * Usage: luximg <input_file> <output_limg> [max_w] [max_h]
 *
 * Decodes JPEG (baseline + progressive + EXIF auto-rotation via libjpeg-turbo),
 * PNG (streaming row-by-row downscale via libpng16), WebP (static + animated via
 * libwebpdecoder + libwebpdemux), GIF (LZW), BMP (1..32-bit + RLE8), QOI, TGA,
 * PPM/PGM/PBM, ICO/CUR, plus embedded JPEG previews from HEIC/HEIF/RAW containers.
 *
 * Output (.limg, written atomically via .part -> rename):
 *   32-byte header: "LIMG", out_w, out_h, orig_w, orig_h, fmt[12]
 *   followed by out_w * out_h * 4 bytes of little-endian ARGB32 (0xAARRGGBB).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <jpeglib.h>
#include <png.h>
#include <webp/decode.h>
#include <webp/demux.h>

#define MAX_FILE_BYTES (32U * 1024U * 1024U)
#define MAX_DIM        16384U

struct limg_hdr {
	char magic[4];
	uint32_t out_w;
	uint32_t out_h;
	uint32_t orig_w;
	uint32_t orig_h;
	char fmt[12];
};

struct img {
	uint32_t *px;
	uint32_t w, h;
	uint32_t orig_w, orig_h;
	char fmt[12];
};

static uint16_t rd16le(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint16_t rd16be(const uint8_t *p) { return ((uint16_t)p[0] << 8) | (uint16_t)p[1]; }
static uint32_t rd32le(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t rd32be(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void fit_dims(uint32_t sw, uint32_t sh, uint32_t max_w, uint32_t max_h,
                     uint32_t *ow, uint32_t *oh)
{
	uint32_t w = sw, h = sh;
	if (w > max_w) { h = (uint32_t)((uint64_t)h * max_w / w); w = max_w; }
	if (h > max_h) { w = (uint32_t)((uint64_t)w * max_h / h); h = max_h; }
	if (!w) w = 1;
	if (!h) h = 1;
	*ow = w;
	*oh = h;
}

/* Crisp integer bilinear downscaler (pure integer, zero FPU). */
static int scale_bilinear(struct img *im, uint32_t max_w, uint32_t max_h)
{
	if (!im->px || !im->w || !im->h) return -1;
	if (im->w <= max_w && im->h <= max_h) return 0;

	uint32_t dw, dh;
	fit_dims(im->w, im->h, max_w, max_h, &dw, &dh);
	uint32_t *dst = malloc((size_t)dw * dh * 4);
	if (!dst) return -1;

	uint32_t sw = im->w, sh = im->h;
	uint32_t *sx_i = malloc(dw * sizeof(uint32_t));
	uint32_t *sx_f = malloc(dw * sizeof(uint32_t));
	if (!sx_i || !sx_f) { free(sx_i); free(sx_f); free(dst); return -1; }

	for (uint32_t x = 0; x < dw; x++) {
		uint64_t fx = ((uint64_t)x * (sw - 1) << 8) / (dw > 1 ? dw - 1 : 1);
		sx_i[x] = (uint32_t)(fx >> 8);
		sx_f[x] = (uint32_t)(fx & 0xFF);
	}

	for (uint32_t y = 0; y < dh; y++) {
		uint64_t fy = ((uint64_t)y * (sh - 1) << 8) / (dh > 1 ? dh - 1 : 1);
		uint32_t y0 = (uint32_t)(fy >> 8);
		uint32_t wy = (uint32_t)(fy & 0xFF);
		uint32_t y1 = y0 + 1 < sh ? y0 + 1 : y0;
		const uint32_t *r0 = im->px + (size_t)y0 * sw;
		const uint32_t *r1 = im->px + (size_t)y1 * sw;
		uint32_t *out = dst + (size_t)y * dw;
		uint32_t iy = 256 - wy;

		for (uint32_t x = 0; x < dw; x++) {
			uint32_t x0 = sx_i[x];
			uint32_t wx = sx_f[x];
			uint32_t x1 = x0 + 1 < sw ? x0 + 1 : x0;
			uint32_t ix = 256 - wx;

			uint32_t c00 = r0[x0], c10 = r0[x1], c01 = r1[x0], c11 = r1[x1];
			uint32_t w00 = (ix * iy) >> 8;
			uint32_t w10 = (wx * iy) >> 8;
			uint32_t w01 = (ix * wy) >> 8;
			uint32_t w11 = (wx * wy) >> 8;

			uint32_t a = (((c00 >> 24) & 0xFF) * w00 + ((c10 >> 24) & 0xFF) * w10 +
			              ((c01 >> 24) & 0xFF) * w01 + ((c11 >> 24) & 0xFF) * w11) >> 8;
			uint32_t r = (((c00 >> 16) & 0xFF) * w00 + ((c10 >> 16) & 0xFF) * w10 +
			              ((c01 >> 16) & 0xFF) * w01 + ((c11 >> 16) & 0xFF) * w11) >> 8;
			uint32_t g = (((c00 >> 8)  & 0xFF) * w00 + ((c10 >> 8)  & 0xFF) * w10 +
			              ((c01 >> 8)  & 0xFF) * w01 + ((c11 >> 8)  & 0xFF) * w11) >> 8;
			uint32_t b = ((c00 & 0xFF) * w00 + (c10 & 0xFF) * w10 +
			              (c01 & 0xFF) * w01 + (c11 & 0xFF) * w11) >> 8;
			out[x] = (a << 24) | (r << 16) | (g << 8) | b;
		}
	}

	free(sx_i);
	free(sx_f);
	free(im->px);
	im->px = dst;
	im->w = dw;
	im->h = dh;
	return 0;
}

/* Parse EXIF Orientation tag (1..8) from JPEG APP1 segments. */
static int jpeg_exif_orientation(const uint8_t *data, size_t len)
{
	size_t off = 2;
	while (off + 4 <= len && data[off] == 0xFF) {
		uint8_t marker = data[off + 1];
		if (marker == 0xDA || marker == 0xD9) break;
		if (marker == 0xFF) { off++; continue; }
		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) { off += 2; continue; }
		uint16_t slen = rd16be(data + off + 2);
		if (slen < 2 || off + 2 + slen > len) break;
		if (marker == 0xE1 && slen >= 16 && !memcmp(data + off + 4, "Exif\0\0", 6)) {
			const uint8_t *t = data + off + 10;
			size_t tlen = slen - 8;
			if (tlen < 8) break;
			int be = (t[0] == 'M' && t[1] == 'M');
			int le = (t[0] == 'I' && t[1] == 'I');
			if (!be && !le) break;
			uint32_t ifd = be ? rd32be(t + 4) : rd32le(t + 4);
			if (ifd + 2 > tlen) break;
			uint16_t entries = be ? rd16be(t + ifd) : rd16le(t + ifd);
			for (uint16_t i = 0; i < entries; i++) {
				size_t eo = ifd + 2 + (size_t)i * 12;
				if (eo + 12 > tlen) break;
				uint16_t tag = be ? rd16be(t + eo) : rd16le(t + eo);
				if (tag == 0x0112) {
					uint16_t val = be ? rd16be(t + eo + 8) : rd16le(t + eo + 8);
					if (val >= 1 && val <= 8) return (int)val;
				}
			}
		}
		off += 2 + slen;
	}
	return 1;
}

static void apply_orientation(struct img *im, int orient)
{
	if (orient <= 1 || orient > 8 || !im->px) return;
	uint32_t sw = im->w, sh = im->h;
	uint32_t dw = (orient >= 5) ? sh : sw;
	uint32_t dh = (orient >= 5) ? sw : sh;
	uint32_t *dst = malloc((size_t)dw * dh * 4);
	if (!dst) return;

	for (uint32_t y = 0; y < sh; y++) {
		for (uint32_t x = 0; x < sw; x++) {
			uint32_t dx = x, dy = y;
			switch (orient) {
			case 2: dx = sw - 1 - x; dy = y; break;
			case 3: dx = sw - 1 - x; dy = sh - 1 - y; break;
			case 4: dx = x;          dy = sh - 1 - y; break;
			case 5: dx = y;          dy = x; break;
			case 6: dx = sh - 1 - y; dy = x; break;
			case 7: dx = sh - 1 - y; dy = sw - 1 - x; break;
			case 8: dx = y;          dy = sw - 1 - x; break;
			}
			dst[(size_t)dy * dw + dx] = im->px[(size_t)y * sw + x];
		}
	}
	free(im->px);
	im->px = dst;
	im->w = dw;
	im->h = dh;
	if (orient >= 5) {
		uint32_t tmp = im->orig_w;
		im->orig_w = im->orig_h;
		im->orig_h = tmp;
	}
}

/* ------------------------------------------------------------------ JPEG */
struct jerr {
	struct jpeg_error_mgr pub;
	jmp_buf jb;
};

static void jerr_exit(j_common_ptr cinfo)
{
	struct jerr *e = (struct jerr *)cinfo->err;
	longjmp(e->jb, 1);
}

static void jerr_nop(j_common_ptr cinfo) { (void)cinfo; }

static int decode_jpeg(struct img *im, const uint8_t *data, size_t len,
                       uint32_t max_w, uint32_t max_h, const char *fmt_override)
{
	struct jpeg_decompress_struct cinfo;
	struct jerr jerr;
	uint8_t *row = NULL;
	uint32_t *px = NULL;

	cinfo.err = jpeg_std_error(&jerr.pub);
	jerr.pub.error_exit = jerr_exit;
	jerr.pub.output_message = jerr_nop;
	if (setjmp(jerr.jb)) {
		free(row);
		free(px);
		jpeg_destroy_decompress(&cinfo);
		return -1;
	}

	int orient = jpeg_exif_orientation(data, len);
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, data, (unsigned long)len);
	if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
		jpeg_destroy_decompress(&cinfo);
		return -1;
	}
	if (!cinfo.image_width || !cinfo.image_height ||
	    cinfo.image_width > MAX_DIM || cinfo.image_height > MAX_DIM) {
		jpeg_destroy_decompress(&cinfo);
		return -1;
	}
	im->orig_w = cinfo.image_width;
	im->orig_h = cinfo.image_height;

	/* Pick libjpeg-turbo DCT scale_num/8 so decoded image is just >= target size. */
	uint32_t tw = (orient >= 5) ? max_h : max_w;
	uint32_t th = (orient >= 5) ? max_w : max_h;
	unsigned num = 8;
	for (unsigned n = 1; n <= 8; n++) {
		uint32_t sw = (cinfo.image_width * n + 7) / 8;
		uint32_t sh = (cinfo.image_height * n + 7) / 8;
		if (sw >= tw || sh >= th) { num = n; break; }
	}
	cinfo.scale_num = num;
	cinfo.scale_denom = 8;
	cinfo.dct_method = JDCT_IFAST;
	cinfo.out_color_space = JCS_RGB;

	jpeg_start_decompress(&cinfo);
	uint32_t w = cinfo.output_width, h = cinfo.output_height;
	if (!w || !h || (uint64_t)w * h > 4096U * 4096U) {
		jpeg_destroy_decompress(&cinfo);
		return -1;
	}

	px = malloc((size_t)w * h * 4);
	row = malloc((size_t)w * 3);
	if (!px || !row) {
		free(row); free(px);
		jpeg_destroy_decompress(&cinfo);
		return -1;
	}

	while (cinfo.output_scanline < h) {
		uint32_t y = cinfo.output_scanline;
		JSAMPROW rp[1] = { row };
		jpeg_read_scanlines(&cinfo, rp, 1);
		uint32_t *dst = px + (size_t)y * w;
		const uint8_t *s = row;
		for (uint32_t x = 0; x < w; x++, s += 3)
			dst[x] = 0xFF000000U | ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
	}
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	free(row);

	im->px = px;
	im->w = w;
	im->h = h;
	snprintf(im->fmt, sizeof(im->fmt), "%s", fmt_override ? fmt_override : "JPEG");
	apply_orientation(im, orient);
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ PNG */
struct png_mem { const uint8_t *data; size_t len, pos; };
static void png_read_cb(png_structp p, png_bytep out, png_size_t n)
{
	struct png_mem *m = (struct png_mem *)png_get_io_ptr(p);
	if (m->pos + n > m->len) png_error(p, "eof");
	memcpy(out, m->data + m->pos, n);
	m->pos += n;
}

static int decode_png(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	png_structp pp = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	if (!pp) return -1;
	png_infop ip = png_create_info_struct(pp);
	if (!ip) { png_destroy_read_struct(&pp, NULL, NULL); return -1; }

	uint8_t *row = NULL;
	uint32_t *px = NULL;
	if (setjmp(png_jmpbuf(pp))) {
		free(row); free(px);
		png_destroy_read_struct(&pp, &ip, NULL);
		return -1;
	}

	struct png_mem mem = { data, len, 0 };
	png_set_read_fn(pp, &mem, png_read_cb);
	png_read_info(pp, ip);

	uint32_t sw = png_get_image_width(pp, ip);
	uint32_t sh = png_get_image_height(pp, ip);
	int ctype = png_get_color_type(pp, ip);
	int depth = png_get_bit_depth(pp, ip);
	if (!sw || !sh || sw > MAX_DIM || sh > MAX_DIM) {
		png_destroy_read_struct(&pp, &ip, NULL);
		return -1;
	}
	im->orig_w = sw;
	im->orig_h = sh;

	if (depth == 16) png_set_strip_16(pp);
	if (ctype == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(pp);
	if (ctype == PNG_COLOR_TYPE_GRAY && depth < 8) png_set_expand_gray_1_2_4_to_8(pp);
	if (png_get_valid(pp, ip, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(pp);
	if (ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_GRAY_ALPHA)
		png_set_gray_to_rgb(pp);
	if (!(ctype & PNG_COLOR_MASK_ALPHA))
		png_set_filler(pp, 0xFF, PNG_FILLER_AFTER);
	int passes = png_set_interlace_handling(pp);
	png_read_update_info(pp, ip);

	/* Non-interlaced large PNG: stream row-by-row directly into target size! */
	uint32_t dw, dh;
	fit_dims(sw, sh, max_w, max_h, &dw, &dh);

	if (passes == 1 && (sw > max_w || sh > max_h)) {
		px = calloc((size_t)dw * dh, 4);
		row = malloc((size_t)sw * 4);
		if (!px || !row) { free(row); free(px); png_destroy_read_struct(&pp, &ip, NULL); return -1; }

		uint32_t next_dy = 0;
		for (uint32_t sy = 0; sy < sh; sy++) {
			png_read_row(pp, row, NULL);
			while (next_dy < dh && ((uint64_t)next_dy * sh / dh) == sy) {
				uint32_t *out = px + (size_t)next_dy * dw;
				for (uint32_t dx = 0; dx < dw; dx++) {
					uint32_t sx = (uint32_t)((uint64_t)dx * sw / dw);
					const uint8_t *s = row + (size_t)sx * 4;
					out[dx] = ((uint32_t)s[3] << 24) | ((uint32_t)s[0] << 16) |
					          ((uint32_t)s[1] << 8) | s[2];
				}
				next_dy++;
			}
		}
		free(row);
		png_destroy_read_struct(&pp, &ip, NULL);
		im->px = px; im->w = dw; im->h = dh;
		snprintf(im->fmt, sizeof(im->fmt), "PNG");
		return 0;
	}

	/* Small or interlaced PNG: decode full buffer (bounded to 4096x4096) then scale. */
	if ((uint64_t)sw * sh > 4096U * 4096U) {
		png_destroy_read_struct(&pp, &ip, NULL);
		return -1;
	}
	px = malloc((size_t)sw * sh * 4);
	png_bytep *rows = malloc((size_t)sh * sizeof(png_bytep));
	if (!px || !rows) { free(rows); free(px); png_destroy_read_struct(&pp, &ip, NULL); return -1; }
	for (uint32_t y = 0; y < sh; y++) rows[y] = (png_bytep)(px + (size_t)y * sw);
	png_read_image(pp, rows);
	free(rows);
	png_destroy_read_struct(&pp, &ip, NULL);

	for (size_t i = 0; i < (size_t)sw * sh; i++) {
		uint8_t *s = (uint8_t *)&px[i];
		px[i] = ((uint32_t)s[3] << 24) | ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
	}
	im->px = px; im->w = sw; im->h = sh;
	snprintf(im->fmt, sizeof(im->fmt), "PNG");
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ WebP */
static int decode_webp(struct img *im, const uint8_t *data, size_t len,
                       uint32_t max_w, uint32_t max_h)
{
	WebPBitstreamFeatures feat;
	if (WebPGetFeatures(data, len, &feat) != VP8_STATUS_OK) return -1;
	if (feat.width <= 0 || feat.height <= 0 ||
	    (uint32_t)feat.width > MAX_DIM || (uint32_t)feat.height > MAX_DIM)
		return -1;

	const uint8_t *frame_data = data;
	size_t frame_len = len;
	WebPDemuxer *demux = NULL;
	WebPIterator iter;
	int has_iter = 0;
	if (feat.has_animation) {
		WebPData wd = { data, len };
		demux = WebPDemux(&wd);
		if (demux && WebPDemuxGetFrame(demux, 1, &iter)) {
			has_iter = 1;
			frame_data = iter.fragment.bytes;
			frame_len = iter.fragment.size;
		}
	}

	uint32_t orig_w = (uint32_t)(has_iter ? iter.width : feat.width);
	uint32_t orig_h = (uint32_t)(has_iter ? iter.height : feat.height);
	uint32_t dw, dh;
	fit_dims(orig_w, orig_h, max_w, max_h, &dw, &dh);

	WebPDecoderConfig cfg;
	if (!WebPInitDecoderConfig(&cfg)) {
		if (has_iter) WebPDemuxReleaseIterator(&iter);
		if (demux) WebPDemuxDelete(demux);
		return -1;
	}
	uint32_t *px = malloc((size_t)dw * dh * 4);
	if (!px) {
		if (has_iter) WebPDemuxReleaseIterator(&iter);
		if (demux) WebPDemuxDelete(demux);
		return -1;
	}
	cfg.options.use_scaling = (dw != orig_w || dh != orig_h) ? 1 : 0;
	cfg.options.scaled_width = (int)dw;
	cfg.options.scaled_height = (int)dh;
	cfg.output.colorspace = MODE_BGRA;
	cfg.output.is_external_memory = 1;
	cfg.output.u.RGBA.rgba = (uint8_t *)px;
	cfg.output.u.RGBA.stride = (int)(dw * 4);
	cfg.output.u.RGBA.size = (size_t)dw * dh * 4;

	VP8StatusCode st = WebPDecode(frame_data, frame_len, &cfg);
	WebPFreeDecBuffer(&cfg.output);
	if (has_iter) WebPDemuxReleaseIterator(&iter);
	if (demux) WebPDemuxDelete(demux);
	if (st != VP8_STATUS_OK) { free(px); return -1; }

	im->px = px;
	im->w = dw;
	im->h = dh;
	im->orig_w = (uint32_t)feat.width;
	im->orig_h = (uint32_t)feat.height;
	snprintf(im->fmt, sizeof(im->fmt), "WebP");
	return 0;
}

/* ------------------------------------------------------------------ GIF (first frame, pure C LZW) */
static int decode_gif(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 14 || (memcmp(data, "GIF87a", 6) && memcmp(data, "GIF89a", 6))) return -1;
	uint32_t gw = rd16le(data + 6), gh = rd16le(data + 8);
	if (!gw || !gh || gw > 4096 || gh > 4096 || (uint64_t)gw * gh > 4096U * 4096U) return -1;

	uint8_t packed = data[10];
	size_t pos = 13;
	uint32_t gct[256] = {0};
	if (packed & 0x80) {
		size_t n = 1u << ((packed & 7) + 1);
		if (pos + n * 3 > len) return -1;
		for (size_t i = 0; i < n; i++)
			gct[i] = 0xFF000000U | ((uint32_t)data[pos + i * 3] << 16) |
			         ((uint32_t)data[pos + i * 3 + 1] << 8) | data[pos + i * 3 + 2];
		pos += n * 3;
	}

	int trans_idx = -1;
	while (pos < len) {
		uint8_t b = data[pos++];
		if (b == 0x3B) return -1; /* trailer before any image */
		if (b == 0x21) { /* extension */
			if (pos >= len) return -1;
			uint8_t label = data[pos++];
			if (label == 0xF9 && pos + 5 <= len && data[pos] == 4) {
				if (data[pos + 1] & 1) trans_idx = data[pos + 4];
			}
			while (pos < len) {
				uint8_t sz = data[pos++];
				if (!sz) break;
				pos += sz;
			}
			continue;
		}
		if (b != 0x2C) continue;
		if (pos + 9 > len) return -1;
		uint32_t fx = rd16le(data + pos), fy = rd16le(data + pos + 2);
		uint32_t fw = rd16le(data + pos + 4), fh = rd16le(data + pos + 6);
		uint8_t lp = data[pos + 8];
		pos += 9;
		if (!fw || !fh || fx + fw > gw || fy + fh > gh) return -1;

		uint32_t lct[256];
		const uint32_t *ct = gct;
		if (lp & 0x80) {
			size_t n = 1u << ((lp & 7) + 1);
			if (pos + n * 3 > len) return -1;
			for (size_t i = 0; i < n; i++)
				lct[i] = 0xFF000000U | ((uint32_t)data[pos + i * 3] << 16) |
				         ((uint32_t)data[pos + i * 3 + 1] << 8) | data[pos + i * 3 + 2];
			pos += n * 3;
			ct = lct;
		}
		if (pos >= len) return -1;
		int min_code = data[pos++];
		if (min_code < 2 || min_code > 8) return -1;

		/* Gather sub-blocks into a contiguous bitstream */
		size_t bcap = 0, blen = 0;
		for (size_t p = pos; p < len;) {
			uint8_t sz = data[p++];
			if (!sz || p + sz > len) break;
			bcap += sz; p += sz;
		}
		uint8_t *bs = malloc(bcap + 4);
		uint32_t *px = calloc((size_t)gw * gh, 4);
		if (!bs || !px) { free(bs); free(px); return -1; }
		for (size_t p = pos; p < len;) {
			uint8_t sz = data[p++];
			if (!sz || p + sz > len) break;
			memcpy(bs + blen, data + p, sz);
			blen += sz; p += sz;
		}

		/* LZW decode */
		int clear_code = 1 << min_code, eoi_code = clear_code + 1;
		int code_size = min_code + 1, next_code = eoi_code + 1;
		int16_t prefix[4096];
		uint8_t suffix[4096], stack[4096];
		for (int i = 0; i < clear_code; i++) { prefix[i] = -1; suffix[i] = (uint8_t)i; }

		uint32_t bitbuf = 0;
		int bits = 0;
		size_t bi = 0;
		int old_code = -1;
		uint8_t first_char = 0;
		size_t total = (size_t)fw * fh, oi = 0;
		int interlace = (lp & 0x40) != 0;
		static const int istart[4] = {0, 4, 2, 1}, istep[4] = {8, 8, 4, 2};
		int pass = 0, iy = 0;

		while (oi < total) {
			while (bits < code_size && bi < blen) {
				bitbuf |= (uint32_t)bs[bi++] << bits;
				bits += 8;
			}
			if (bits < code_size) break;
			int code = (int)(bitbuf & ((1u << code_size) - 1));
			bitbuf >>= code_size;
			bits -= code_size;

			if (code == clear_code) {
				code_size = min_code + 1;
				next_code = eoi_code + 1;
				old_code = -1;
				continue;
			}
			if (code == eoi_code) break;

			int in_code = code, sp = 0;
			if (code >= next_code) {
				if (old_code < 0) break;
				stack[sp++] = first_char;
				code = old_code;
			}
			while (code >= clear_code && sp < 4096) {
				stack[sp++] = suffix[code];
				code = prefix[code];
			}
			if (code < 0 || code >= 4096 || sp >= 4096) break;
			first_char = suffix[code];
			stack[sp++] = first_char;

			if (old_code >= 0 && next_code < 4096) {
				prefix[next_code] = (int16_t)old_code;
				suffix[next_code] = first_char;
				next_code++;
				if (next_code == (1 << code_size) && code_size < 12) code_size++;
			}
			old_code = in_code;

			while (sp > 0 && oi < total) {
				uint8_t idx = stack[--sp];
				uint32_t lx = (uint32_t)(oi % fw);
				uint32_t ly;
				if (!interlace) {
					ly = (uint32_t)(oi / fw);
				} else {
					ly = (uint32_t)iy;
					if (lx + 1 == fw) {
						iy += istep[pass];
						while (iy >= (int)fh && pass < 3) { pass++; iy = istart[pass]; }
					}
				}
				if (ly < fh && (int)idx != trans_idx)
					px[(size_t)(fy + ly) * gw + (fx + lx)] = ct[idx];
				oi++;
			}
		}
		free(bs);
		im->px = px; im->w = gw; im->h = gh;
		im->orig_w = gw; im->orig_h = gh;
		snprintf(im->fmt, sizeof(im->fmt), "GIF");
		return scale_bilinear(im, max_w, max_h);
	}
	return -1;
}

/* ------------------------------------------------------------------ BMP */
static int decode_bmp(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 54 || data[0] != 'B' || data[1] != 'M') return -1;
	uint32_t off = rd32le(data + 10);
	uint32_t hdr = rd32le(data + 14);
	if (hdr < 40 || off >= len) return -1;
	int32_t sw = (int32_t)rd32le(data + 18);
	int32_t sh_s = (int32_t)rd32le(data + 22);
	uint32_t sh = sh_s < 0 ? (uint32_t)(-sh_s) : (uint32_t)sh_s;
	uint16_t bpp = rd16le(data + 28);
	uint32_t comp = rd32le(data + 30);
	if (sw <= 0 || !sh || (uint32_t)sw > 4096 || sh > 4096 ||
	    (uint64_t)sw * sh > 4096U * 4096U)
		return -1;
	if (comp != 0 && comp != 1 && comp != 3) return -1;

	uint32_t pal[256] = {0};
	if (bpp <= 8) {
		uint32_t nclr = rd32le(data + 46);
		if (!nclr || nclr > 256) nclr = 1u << bpp;
		size_t po = 14 + hdr;
		for (uint32_t i = 0; i < nclr && po + i * 4 + 4 <= len; i++) {
			const uint8_t *p = data + po + i * 4;
			pal[i] = 0xFF000000U | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
		}
	}

	uint32_t *px = calloc((size_t)sw * sh, 4);
	if (!px) return -1;

	if (comp == 1 && bpp == 8) { /* BI_RLE8 */
		uint32_t x = 0, y = 0;
		size_t p = off;
		while (p + 1 < len && y < sh) {
			uint8_t c = data[p++], v = data[p++];
			if (c > 0) {
				uint32_t dy = sh_s < 0 ? y : sh - 1 - y;
				for (uint8_t i = 0; i < c && x < (uint32_t)sw; i++, x++)
					px[(size_t)dy * (uint32_t)sw + x] = pal[v];
			} else if (v == 0) { x = 0; y++; }
			else if (v == 1) break;
			else if (v == 2) { if (p + 2 > len) break; x += data[p++]; y += data[p++]; }
			else {
				uint32_t dy = sh_s < 0 ? y : sh - 1 - y;
				for (uint8_t i = 0; i < v && p < len && x < (uint32_t)sw; i++, x++)
					px[(size_t)dy * (uint32_t)sw + x] = pal[data[p++]];
				if (v & 1) p++;
			}
		}
	} else {
		uint64_t stride = (((uint64_t)(uint32_t)sw * bpp + 31) / 32) * 4;
		if (off + stride * sh > len) { free(px); return -1; }
		for (uint32_t y = 0; y < sh; y++) {
			uint32_t sy = sh_s < 0 ? y : sh - 1 - y;
			const uint8_t *row = data + off + sy * stride;
			uint32_t *dst = px + (size_t)y * (uint32_t)sw;
			for (uint32_t x = 0; x < (uint32_t)sw; x++) {
				if (bpp == 24) {
					const uint8_t *s = row + x * 3;
					dst[x] = 0xFF000000U | ((uint32_t)s[2] << 16) | ((uint32_t)s[1] << 8) | s[0];
				} else if (bpp == 32) {
					const uint8_t *s = row + x * 4;
					dst[x] = 0xFF000000U | ((uint32_t)s[2] << 16) | ((uint32_t)s[1] << 8) | s[0];
				} else if (bpp == 16) {
					uint16_t v = rd16le(row + x * 2);
					uint32_t r = ((v >> 10) & 31) * 255 / 31;
					uint32_t g = ((v >> 5)  & 31) * 255 / 31;
					uint32_t b = (v & 31) * 255 / 31;
					dst[x] = 0xFF000000U | (r << 16) | (g << 8) | b;
				} else if (bpp == 8) {
					dst[x] = pal[row[x]];
				} else if (bpp == 4) {
					uint8_t idx = (x & 1) ? (row[x >> 1] & 0xF) : (row[x >> 1] >> 4);
					dst[x] = pal[idx];
				} else if (bpp == 1) {
					uint8_t idx = (row[x >> 3] >> (7 - (x & 7))) & 1;
					dst[x] = pal[idx];
				}
			}
		}
	}
	im->px = px; im->w = (uint32_t)sw; im->h = sh;
	im->orig_w = (uint32_t)sw; im->orig_h = sh;
	snprintf(im->fmt, sizeof(im->fmt), "BMP");
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ QOI */
static int decode_qoi(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 22 || memcmp(data, "qoif", 4)) return -1;
	uint32_t w = rd32be(data + 4), h = rd32be(data + 8);
	if (!w || !h || w > 4096 || h > 4096 || (uint64_t)w * h > 4096U * 4096U) return -1;
	uint32_t *px = malloc((size_t)w * h * 4);
	if (!px) return -1;

	uint8_t idx[64][4];
	memset(idx, 0, sizeof(idx));
	uint8_t r = 0, g = 0, b = 0, a = 255;
	size_t p = 14, end = len - 8, total = (size_t)w * h;
	int run = 0;

	for (size_t i = 0; i < total; i++) {
		if (run > 0) {
			run--;
		} else if (p < end) {
			uint8_t b1 = data[p++];
			if (b1 == 0xFE && p + 3 <= end) {
				r = data[p++]; g = data[p++]; b = data[p++];
			} else if (b1 == 0xFF && p + 4 <= end) {
				r = data[p++]; g = data[p++]; b = data[p++]; a = data[p++];
			} else if ((b1 & 0xC0) == 0x00) {
				r = idx[b1][0]; g = idx[b1][1]; b = idx[b1][2]; a = idx[b1][3];
			} else if ((b1 & 0xC0) == 0x40) {
				r += (uint8_t)(((b1 >> 4) & 3) - 2);
				g += (uint8_t)(((b1 >> 2) & 3) - 2);
				b += (uint8_t)((b1 & 3) - 2);
			} else if ((b1 & 0xC0) == 0x80 && p < end) {
				uint8_t b2 = data[p++];
				int vg = (b1 & 0x3F) - 32;
				r += (uint8_t)(vg - 8 + ((b2 >> 4) & 0xF));
				g += (uint8_t)vg;
				b += (uint8_t)(vg - 8 + (b2 & 0xF));
			} else if ((b1 & 0xC0) == 0xC0) {
				run = b1 & 0x3F;
			}
			unsigned hpos = (r * 3u + g * 5u + b * 7u + a * 11u) & 63u;
			idx[hpos][0] = r; idx[hpos][1] = g; idx[hpos][2] = b; idx[hpos][3] = a;
		}
		px[i] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
	}
	im->px = px; im->w = w; im->h = h;
	im->orig_w = w; im->orig_h = h;
	snprintf(im->fmt, sizeof(im->fmt), "QOI");
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ PPM / PGM / PBM */
static int pnm_next_int(const uint8_t *d, size_t len, size_t *pos)
{
	while (*pos < len) {
		uint8_t c = d[*pos];
		if (c == '#') { while (*pos < len && d[*pos] != '\n') (*pos)++; }
		else if (c <= ' ') (*pos)++;
		else break;
	}
	if (*pos >= len || d[*pos] < '0' || d[*pos] > '9') return -1;
	int v = 0;
	while (*pos < len && d[*pos] >= '0' && d[*pos] <= '9') {
		v = v * 10 + (d[*pos] - '0');
		(*pos)++;
	}
	return v;
}

static int decode_pnm(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 7 || data[0] != 'P' || data[1] < '1' || data[1] > '6') return -1;
	int kind = data[1] - '0';
	size_t pos = 2;
	int w = pnm_next_int(data, len, &pos);
	int h = pnm_next_int(data, len, &pos);
	int mv = (kind == 1 || kind == 4) ? 1 : pnm_next_int(data, len, &pos);
	if (w <= 0 || h <= 0 || mv <= 0 || mv > 65535 || w > 4096 || h > 4096) return -1;
	if (pos < len && data[pos] <= ' ') pos++;

	uint32_t *px = malloc((size_t)w * (size_t)h * 4);
	if (!px) return -1;
	size_t n = (size_t)w * (size_t)h;

	if (kind == 6) {
		if (pos + n * 3 > len) { free(px); return -1; }
		for (size_t i = 0; i < n; i++) {
			const uint8_t *s = data + pos + i * 3;
			px[i] = 0xFF000000U | ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
		}
	} else if (kind == 5) {
		if (pos + n > len) { free(px); return -1; }
		for (size_t i = 0; i < n; i++) {
			uint32_t g = data[pos + i];
			px[i] = 0xFF000000U | (g << 16) | (g << 8) | g;
		}
	} else if (kind == 4) {
		size_t rb = (size_t)(w + 7) / 8;
		if (pos + rb * (size_t)h > len) { free(px); return -1; }
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int bit = (data[pos + (size_t)y * rb + (size_t)(x >> 3)] >> (7 - (x & 7))) & 1;
				px[(size_t)y * (size_t)w + (size_t)x] = bit ? 0xFF000000U : 0xFFFFFFFFU;
			}
	} else if (kind == 3) {
		for (size_t i = 0; i < n; i++) {
			int r = pnm_next_int(data, len, &pos);
			int g = pnm_next_int(data, len, &pos);
			int b = pnm_next_int(data, len, &pos);
			if (r < 0 || g < 0 || b < 0) { free(px); return -1; }
			px[i] = 0xFF000000U | ((uint32_t)(r * 255 / mv) << 16) |
			        ((uint32_t)(g * 255 / mv) << 8) | (uint32_t)(b * 255 / mv);
		}
	} else {
		for (size_t i = 0; i < n; i++) {
			int g = pnm_next_int(data, len, &pos);
			if (g < 0) { free(px); return -1; }
			uint32_t v = (kind == 1) ? (g ? 0u : 255u) : (uint32_t)(g * 255 / mv);
			px[i] = 0xFF000000U | (v << 16) | (v << 8) | v;
		}
	}
	im->px = px; im->w = (uint32_t)w; im->h = (uint32_t)h;
	im->orig_w = (uint32_t)w; im->orig_h = (uint32_t)h;
	snprintf(im->fmt, sizeof(im->fmt), kind == 3 || kind == 6 ? "PPM" : (kind == 2 || kind == 5 ? "PGM" : "PBM"));
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ TGA */
static uint32_t tga_px(const uint8_t *s, int bpp)
{
	if (bpp == 32) return ((uint32_t)s[3] << 24) | ((uint32_t)s[2] << 16) | ((uint32_t)s[1] << 8) | s[0];
	if (bpp == 24) return 0xFF000000U | ((uint32_t)s[2] << 16) | ((uint32_t)s[1] << 8) | s[0];
	if (bpp == 16) {
		uint16_t v = rd16le(s);
		return 0xFF000000U | ((((v >> 10) & 31) * 255 / 31) << 16) |
		       ((((v >> 5) & 31) * 255 / 31) << 8) | ((v & 31) * 255 / 31);
	}
	uint32_t g = s[0];
	return 0xFF000000U | (g << 16) | (g << 8) | g;
}

static int decode_tga(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 18) return -1;
	uint8_t idlen = data[0], cmap = data[1], itype = data[2];
	uint16_t w = rd16le(data + 12), h = rd16le(data + 14);
	uint8_t bpp = data[16], desc = data[17];
	if (cmap != 0 || (itype != 2 && itype != 3 && itype != 10 && itype != 11)) return -1;
	if (!w || !h || w > 4096 || h > 4096) return -1;
	if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return -1;

	size_t bpp_b = bpp / 8;
	size_t pos = 18 + idlen;
	if (pos >= len) return -1;

	uint32_t *px = malloc((size_t)w * h * 4);
	if (!px) return -1;
	size_t total = (size_t)w * h, oi = 0;

	if (itype == 2 || itype == 3) {
		if (pos + total * bpp_b > len) { free(px); return -1; }
		for (size_t i = 0; i < total; i++)
			px[i] = tga_px(data + pos + i * bpp_b, bpp);
	} else {
		while (oi < total && pos < len) {
			uint8_t hdr = data[pos++];
			size_t cnt = (hdr & 0x7F) + 1;
			if (hdr & 0x80) {
				if (pos + bpp_b > len) break;
				uint32_t c = tga_px(data + pos, bpp);
				pos += bpp_b;
				for (size_t i = 0; i < cnt && oi < total; i++) px[oi++] = c;
			} else {
				for (size_t i = 0; i < cnt && oi < total && pos + bpp_b <= len; i++) {
					px[oi++] = tga_px(data + pos, bpp);
					pos += bpp_b;
				}
			}
		}
	}
	/* Flip vertically if origin is bottom-left (bit 5 == 0) */
	if (!(desc & 0x20)) {
		for (uint32_t y = 0; y < h / 2; y++) {
			uint32_t *a = px + (size_t)y * w;
			uint32_t *b = px + (size_t)(h - 1 - y) * w;
			for (uint32_t x = 0; x < w; x++) { uint32_t t = a[x]; a[x] = b[x]; b[x] = t; }
		}
	}
	im->px = px; im->w = w; im->h = h;
	im->orig_w = w; im->orig_h = h;
	snprintf(im->fmt, sizeof(im->fmt), "TGA");
	return scale_bilinear(im, max_w, max_h);
}

/* ------------------------------------------------------------------ ICO / CUR */
static int decode_ico(struct img *im, const uint8_t *data, size_t len,
                      uint32_t max_w, uint32_t max_h)
{
	if (len < 22 || rd16le(data) != 0) return -1;
	uint16_t type = rd16le(data + 2), cnt = rd16le(data + 4);
	if ((type != 1 && type != 2) || !cnt || 6 + (size_t)cnt * 16 > len) return -1;
	int best = -1;
	uint32_t best_area = 0;
	for (uint16_t i = 0; i < cnt; i++) {
		const uint8_t *e = data + 6 + (size_t)i * 16;
		uint32_t w = e[0] ? e[0] : 256, h = e[1] ? e[1] : 256;
		uint32_t sz = rd32le(e + 8), off = rd32le(e + 12);
		if (off + sz <= len && w * h > best_area) { best_area = w * h; best = i; }
	}
	if (best < 0) return -1;
	const uint8_t *e = data + 6 + (size_t)best * 16;
	uint32_t sz = rd32le(e + 8), off = rd32le(e + 12);
	if (sz >= 8 && !memcmp(data + off, "\x89PNG\r\n\x1a\n", 8)) {
		if (decode_png(im, data + off, sz, max_w, max_h) == 0) {
			snprintf(im->fmt, sizeof(im->fmt), "ICO");
			return 0;
		}
	}
	return -1;
}

/* ------------------------------------------------------------------ Embedded JPEG preview (HEIC/RAW) */
static int decode_embedded_jpeg(struct img *im, const uint8_t *data, size_t len,
                                uint32_t max_w, uint32_t max_h, const char *fmt)
{
	size_t scan_lim = len < 8U * 1024U * 1024U ? len : 8U * 1024U * 1024U;
	size_t best_off = 0, best_len = 0;
	for (size_t i = 4; i + 4 < scan_lim; i++) {
		if (data[i] == 0xFF && data[i + 1] == 0xD8 && data[i + 2] == 0xFF &&
		    (data[i + 3] == 0xE0 || data[i + 3] == 0xE1 || data[i + 3] == 0xDB || data[i + 3] == 0xC0)) {
			for (size_t j = i + 4; j + 1 < scan_lim; j++) {
				if (data[j] == 0xFF && data[j + 1] == 0xD9) {
					size_t jlen = j + 2 - i;
					if (jlen >= 4096 && jlen > best_len) {
						best_off = i; best_len = jlen;
					}
					i = j + 1;
					break;
				}
			}
		}
	}
	if (best_len >= 4096)
		return decode_jpeg(im, data + best_off, best_len, max_w, max_h, fmt);
	return -1;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: luximg <input> <output.limg> [max_w] [max_h]\n");
		return 2;
	}
	const char *inpath = argv[1];
	const char *outpath = argv[2];
	uint32_t max_w = argc >= 4 ? (uint32_t)atoi(argv[3]) : 1280;
	uint32_t max_h = argc >= 5 ? (uint32_t)atoi(argv[4]) : 720;
	if (max_w < 16 || max_w > 1920) max_w = 1280;
	if (max_h < 16 || max_h > 1080) max_h = 720;

	int fd = open(inpath, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return 1;
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 8 ||
	    (uint64_t)st.st_size > MAX_FILE_BYTES) {
		close(fd);
		return 1;
	}
	size_t len = (size_t)st.st_size, got = 0;
	uint8_t *data = malloc(len);
	if (!data) { close(fd); return 1; }
	while (got < len) {
		ssize_t n = read(fd, data + got, len - got);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) { free(data); close(fd); return 1; }
		got += (size_t)n;
	}
	close(fd);

	struct img im;
	memset(&im, 0, sizeof(im));
	int rc = -1;
	if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8)
		rc = decode_jpeg(&im, data, len, max_w, max_h, NULL);
	else if (len >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8))
		rc = decode_png(&im, data, len, max_w, max_h);
	else if (len >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4))
		rc = decode_webp(&im, data, len, max_w, max_h);
	else if (len >= 6 && (!memcmp(data, "GIF87a", 6) || !memcmp(data, "GIF89a", 6)))
		rc = decode_gif(&im, data, len, max_w, max_h);
	else if (len >= 54 && data[0] == 'B' && data[1] == 'M')
		rc = decode_bmp(&im, data, len, max_w, max_h);
	else if (len >= 22 && !memcmp(data, "qoif", 4))
		rc = decode_qoi(&im, data, len, max_w, max_h);
	else if (len >= 7 && data[0] == 'P' && data[1] >= '1' && data[1] <= '6')
		rc = decode_pnm(&im, data, len, max_w, max_h);
	else if (len >= 22 && rd16le(data) == 0 && (rd16le(data + 2) == 1 || rd16le(data + 2) == 2)) {
		rc = decode_ico(&im, data, len, max_w, max_h);
		if (rc != 0) {
			const char *dot = strrchr(inpath, '.');
			if (dot && !strcasecmp(dot, ".tga"))
				rc = decode_tga(&im, data, len, max_w, max_h);
		}
	}
	else if (len >= 12 && !memcmp(data + 4, "ftyp", 4))
		rc = decode_embedded_jpeg(&im, data, len, max_w, max_h, "HEIF");
	else if (len >= 8 && ((!memcmp(data, "II*\0", 4)) || (!memcmp(data, "MM\0*", 4))))
		rc = decode_embedded_jpeg(&im, data, len, max_w, max_h, "RAW");
	else {
		/* Try TGA as last resort (TGA has no fixed header magic). */
		const char *dot = strrchr(inpath, '.');
		if (dot && !strcasecmp(dot, ".tga"))
			rc = decode_tga(&im, data, len, max_w, max_h);
	}
	free(data);

	if (rc != 0 || !im.px || !im.w || !im.h) {
		free(im.px);
		return 1;
	}

	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.part", outpath);
	int ofd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (ofd < 0) { free(im.px); return 1; }

	struct limg_hdr hdr;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, "LIMG", 4);
	hdr.out_w = im.w;
	hdr.out_h = im.h;
	hdr.orig_w = im.orig_w;
	hdr.orig_h = im.orig_h;
	snprintf(hdr.fmt, sizeof(hdr.fmt), "%s", im.fmt);

	size_t pbytes = (size_t)im.w * im.h * 4;
	ssize_t w1 = write(ofd, &hdr, sizeof(hdr));
	size_t w2 = 0;
	const uint8_t *bp = (const uint8_t *)im.px;
	while (w1 == (ssize_t)sizeof(hdr) && w2 < pbytes) {
		ssize_t n = write(ofd, bp + w2, pbytes - w2);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) break;
		w2 += (size_t)n;
	}
	close(ofd);
	free(im.px);
	if (w1 != (ssize_t)sizeof(hdr) || w2 != pbytes) {
		unlink(tmp);
		return 1;
	}
	if (rename(tmp, outpath) < 0) {
		unlink(tmp);
		return 1;
	}
	return 0;
}
