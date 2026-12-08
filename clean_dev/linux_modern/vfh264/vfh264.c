/* vfh264 - command-queue generator for the HC16xx / D3100 hardware H.264 decoder.  See vfh264.h.
 *
 * Everything that ends up in the queue mirrors what the vendor driver (libviddrv_h264dec.a, a JM
 * derivative) programs, as recorded by the emulation harness (register traces,
 * *.writes.csv).  Where the vendor deviates from the H.264 spec (stale register fields, its own DPB
 * size and frame-buffer count rules) the vendor wins; README.md lists every such case.
 * Tags in comments: [V] vendor behaviour read from disassembly / traces, [S] H.264 spec, [JM] JM
 * reference decoder behaviour that the vendor inherited. */
#include <string.h>

#include "vfh264.h"

#define MIN(a, b)	((a) < (b) ? (a) : (b))	/* arguments are evaluated twice */
#define MAX(a, b)	((a) > (b) ? (a) : (b))

static uint32_t umin(uint32_t a, uint32_t b) { return a < b ? a : b; }

/* H.264 core register offsets (low 16 bits of the KSEG1 address, as used in queue records) */
enum {
	R_SPS = 0x2200, R_PPS = 0x2204, R_SHS1 = 0x2208, R_SHS2 = 0x220c, R_PWT1 = 0x2210, R_PWT2 = 0x2214,
	R_SCALE = 0x2218, R_QP = 0x221c, R_VLD_BADDR = 0x2230, R_VLD_OFFSET = 0x2234, R_VLD_LEN = 0x2238,
	R_VBV_END = 0x223c, R_REFLIST = 0x2240, R_BUF_CFG = 0x2244, R_BUF_DATA = 0x2248, R_CUR_BUF = 0x224c,
	R_MBCOL = 0x2250, R_MBNEIGH = 0x2254, R_CTRL = 0x2280, R_START = 0x2284, R_STATE = 0x2288,
	R_MBCNT = 0x228c, R_MB_OTHRD = 0x22e8,
};

enum { SL_P = 0, SL_B = 1, SL_I = 2, SL_SP = 3, SL_SI = 4 };

/* ------------------------------------------------------------------------------------------------
 * bit reader on RBSP (emulation-prevention bytes removed first).  The vendor parser reads the escaped
 * bytes instead and skips them on the fly, so the slice-header bit count it programs is a raw count:
 * raw_bits() */

struct br {
	const uint8_t *p;
	uint32_t bits, pos;
	int err;
};

static uint32_t br_u(struct br *b, int n)
{
	uint32_t v = 0;

	while (n--) {
		if (b->pos >= b->bits) {
			b->err = 1;
			return v << (n + 1);
		}
		v = (v << 1) | ((b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
		b->pos++;
	}
	return v;
}

static uint32_t br_ue(struct br *b)
{
	int z = 0;

	while (!br_u(b, 1)) {
		if (++z > 31 || b->err) {
			b->err = 1;
			return 0;
		}
	}
	return z ? (uint32_t)((1ull << z) - 1 + br_u(b, z)) : 0;
}

static int32_t br_se(struct br *b)
{
	uint32_t k = br_ue(b);

	return (k & 1) ? (int32_t)((k + 1) >> 1) : -(int32_t)(k >> 1);
}

/* EBSP -> RBSP, the vendor's rule [V viddec_h264_vbv.c:621]: a 03 after exactly two zero bytes is dropped */
static uint32_t unescape(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t max)
{
	uint32_t i, o = 0, z = 0;

	for (i = 0; i < n && o < max; i++) {
		if (z == 2 && src[i] == 3) {
			z = 0;
			continue;
		}
		dst[o++] = src[i];
		z = src[i] ? 0 : z + 1;
	}
	return o;
}

/* RBSP bit count -> bit count in the escaped bytes p[0..n) [V viddec_h264_vlc.c GetBits, GetVLCSymbol]:
 * the vendor's reader adds 8 for every emulation-prevention byte it skips, i.e. for every one in front of
 * the byte that holds the last of the bits (one right behind that byte is not read) */
static uint32_t raw_bits(const uint8_t *p, uint32_t n, uint32_t bits)
{
	uint32_t i, o = 0, z = 0, raw = bits;

	for (i = 0; i < n && bits && o <= (bits - 1) >> 3; i++) {
		if (z == 2 && p[i] == 3) {		/* the rule of unescape() */
			raw += 8;
			z = 0;
			continue;
		}
		z = p[i] ? 0 : z + 1;
		o++;
	}
	return raw;
}

/* bit position of the rbsp_stop_one_bit (for more_rbsp_data) */
static uint32_t stop_bit_pos(const uint8_t *p, uint32_t n)
{
	int b;

	while (n && !p[n - 1])
		n--;
	if (!n)
		return 0;
	for (b = 0; !(p[n - 1] & (1 << b)); b++)
		;
	return (n - 1) * 8 + 7 - b;
}

/* ------------------------------------------------------------------------------------------------
 * scaling lists */

static const uint8_t zz4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const uint8_t zz8[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};
/* [S Table 7-3/7-4] default matrices, raster order */
static const uint8_t def4_intra[16] = { 6, 13, 20, 28, 13, 20, 28, 32, 20, 28, 32, 37, 28, 32, 37, 42 };
static const uint8_t def4_inter[16] = { 10, 14, 20, 24, 14, 20, 24, 27, 20, 24, 27, 30, 24, 27, 30, 34 };
static const uint8_t def8_intra[64] = {
	6, 10, 13, 16, 18, 23, 25, 27, 10, 11, 16, 18, 23, 25, 27, 29, 13, 16, 18, 23, 25, 27, 29, 31, 16, 18, 23, 25, 27, 29, 31, 33,
	18, 23, 25, 27, 29, 31, 33, 36, 23, 25, 27, 29, 31, 33, 36, 38, 25, 27, 29, 31, 33, 36, 38, 40, 27, 29, 31, 33, 36, 38, 40, 42,
};
static const uint8_t def8_inter[64] = {
	9, 13, 15, 17, 19, 21, 22, 24, 13, 13, 17, 19, 21, 22, 24, 25, 15, 17, 19, 21, 22, 24, 25, 27, 17, 19, 21, 22, 24, 25, 27, 28,
	19, 21, 22, 24, 25, 27, 28, 30, 21, 22, 24, 25, 27, 28, 30, 32, 22, 24, 25, 27, 28, 30, 32, 33, 24, 25, 27, 28, 30, 32, 33, 35,
};

/* [JM Scaling_List] values stored in raster order, use_default when the first delta gives 0 */
static void scaling_list(struct br *b, uint8_t *list, int n, uint8_t *use_default)
{
	int j, last = 8, next = 8;

	*use_default = 0;
	for (j = 0; j < n; j++) {
		int pos = n == 16 ? zz4[j] : zz8[j];

		if (next) {
			next = (last + br_se(b) + 256) % 256;
			*use_default = pos == 0 && next == 0;
		}
		list[pos] = (uint8_t)(next ? next : last);
		last = list[pos];
	}
}

static void scaling_lists(struct br *b, int n, uint8_t *present, uint8_t *use_default, uint8_t (*sl4)[16], uint8_t (*sl8)[64])
{
	int i;

	for (i = 0; i < n; i++) {
		present[i] = (uint8_t)br_u(b, 1);
		if (present[i]) {
			if (i < 6)
				scaling_list(b, sl4[i], 16, &use_default[i]);
			else
				scaling_list(b, sl8[i - 6], 64, &use_default[i]);
		}
	}
}

/* ------------------------------------------------------------------------------------------------
 * SPS / PPS */

static void skip_hrd(struct br *b)
{
	uint32_t n = br_ue(b), i;

	br_u(b, 8);
	for (i = 0; i <= n && i < 32; i++) {
		br_ue(b);
		br_ue(b);
		br_u(b, 1);
	}
	br_u(b, 20);
}

static int parse_sps(struct vfh264 *d, const uint8_t *rb, uint32_t n)
{
	struct br b = { rb, n * 8, 8, 0 };	/* skip NAL header byte */
	struct vfh264_sps s;
	uint32_t id, i, cw, ch;

	memset(&s, 0, sizeof(s));
	s.profile_idc = (uint8_t)br_u(&b, 8);
	br_u(&b, 8);
	s.level_idc = (uint8_t)br_u(&b, 8);
	id = br_ue(&b);
	if (id >= 32)
		return VFH264_ERR_BITSTREAM;
	s.chroma_format_idc = 1;
	if (s.profile_idc == 100 || s.profile_idc == 110 || s.profile_idc == 122 || s.profile_idc == 244 || s.profile_idc == 44 ||
	    s.profile_idc == 83 || s.profile_idc == 86 || s.profile_idc == 118 || s.profile_idc == 128 || s.profile_idc == 138 ||
	    s.profile_idc == 139 || s.profile_idc == 134 || s.profile_idc == 135) {
		/* 4:2:2 / 4:4:4 stop here: 4:4:4 carries 12 scaling lists, the tables hold 8 */
		s.chroma_format_idc = (uint8_t)umin(br_ue(&b), 4);
		if (s.chroma_format_idc > 1)
			return VFH264_ERR_UNSUPPORTED;
		if (br_ue(&b) || br_ue(&b))		/* bit_depth_luma/chroma_minus8 */
			return VFH264_ERR_UNSUPPORTED;
		br_u(&b, 1);				/* qpprime_y_zero_transform_bypass */
		s.scaling_present = (uint8_t)br_u(&b, 1);
		if (s.scaling_present)
			scaling_lists(&b, 8, s.list_present, s.use_default, s.sl4, s.sl8);
	}
	i = br_ue(&b);					/* [S 7.4.2.1.1] both log2 fields: minus4 in 0..12 */
	if (i > 12)
		return VFH264_ERR_BITSTREAM;
	s.log2_max_frame_num = (uint8_t)(i + 4);
	s.poc_type = (uint8_t)br_ue(&b);
	if (s.poc_type == 0) {
		i = br_ue(&b);
		if (i > 12)
			return VFH264_ERR_BITSTREAM;
		s.log2_max_poc_lsb = (uint8_t)(i + 4);
	} else if (s.poc_type == 1) {
		s.delta_pic_order_always_zero = (uint8_t)br_u(&b, 1);
		s.offset_for_non_ref_pic = br_se(&b);
		s.offset_for_top_to_bottom_field = br_se(&b);
		s.num_ref_frames_in_poc_cycle = (uint16_t)br_ue(&b);
		if (s.num_ref_frames_in_poc_cycle > 255)
			return VFH264_ERR_BITSTREAM;
		for (i = 0; i < s.num_ref_frames_in_poc_cycle; i++)
			s.offset_for_ref_frame[i] = br_se(&b);
	} else if (s.poc_type != 2) {
		return VFH264_ERR_BITSTREAM;
	}
	s.max_num_ref_frames = (uint8_t)umin(br_ue(&b), 16);
	s.gaps_allowed = (uint8_t)br_u(&b, 1);
	s.width_mbs = (uint16_t)(umin(br_ue(&b), 0xfffe) + 1);	/* never wraps to 0; > 128 is refused below */
	s.height_map_units = (uint16_t)(umin(br_ue(&b), 0xfffe) + 1);
	s.frame_mbs_only = (uint8_t)br_u(&b, 1);
	if (!s.frame_mbs_only)
		s.mbaff = (uint8_t)br_u(&b, 1);
	s.direct_8x8 = (uint8_t)br_u(&b, 1);
	cw = s.chroma_format_idc ? 2 : 1;
	ch = (s.chroma_format_idc ? 2 : 1) * (2 - s.frame_mbs_only);
	if (br_u(&b, 1)) {
		s.crop_l = (uint16_t)(umin(br_ue(&b), 0x3fff) * cw);
		s.crop_r = (uint16_t)(umin(br_ue(&b), 0x3fff) * cw);
		s.crop_t = (uint16_t)(umin(br_ue(&b), 0x3fff) * ch);
		s.crop_b = (uint16_t)(umin(br_ue(&b), 0x3fff) * ch);
	}
	if (br_u(&b, 1)) {				/* VUI: only bitstream_restriction is used */
		if (br_u(&b, 1) && br_u(&b, 8) == 255)
			br_u(&b, 32);
		if (br_u(&b, 1))
			br_u(&b, 1);
		if (br_u(&b, 1)) {
			br_u(&b, 4);
			if (br_u(&b, 1))
				br_u(&b, 24);
		}
		if (br_u(&b, 1)) {
			br_ue(&b);
			br_ue(&b);
		}
		if (br_u(&b, 1)) {
			br_u(&b, 32);
			br_u(&b, 32);
			br_u(&b, 1);
		}
		i = br_u(&b, 1);
		if (i)
			skip_hrd(&b);
		cw = br_u(&b, 1);
		if (cw)
			skip_hrd(&b);
		if (i || cw)
			br_u(&b, 1);
		br_u(&b, 1);				/* pic_struct_present_flag */
		s.restriction = (uint8_t)br_u(&b, 1);
		if (s.restriction) {
			br_u(&b, 1);
			br_ue(&b);
			br_ue(&b);
			br_ue(&b);
			br_ue(&b);
			s.num_reorder_frames = (uint8_t)umin(br_ue(&b), 16);
			s.max_dec_frame_buffering = (uint8_t)umin(br_ue(&b), 16);
		}
		if (b.err)				/* truncated VUI: ignore it */
			s.restriction = 0;
		b.err = 0;
	}
	if (b.err)
		return VFH264_ERR_BITSTREAM;
	if (s.width_mbs > 128 || s.height_map_units * (2 - s.frame_mbs_only) > 128)
		return VFH264_ERR_UNSUPPORTED;
	/* [S 7.4.2.1.1] the cropping window keeps at least one sample (callers divide by its size) */
	if (s.crop_l + s.crop_r >= s.width_mbs * 16 || s.crop_t + s.crop_b >= s.height_map_units * (2 - s.frame_mbs_only) * 16)
		return VFH264_ERR_BITSTREAM;
	s.valid = 1;
	d->sps[id] = s;
	return VFH264_OK;
}

static int parse_pps(struct vfh264 *d, const uint8_t *rb, uint32_t n)
{
	struct br b = { rb, n * 8, 8, 0 };
	struct vfh264_pps p;
	uint32_t id, stop = stop_bit_pos(rb, n);

	memset(&p, 0, sizeof(p));
	id = br_ue(&b);
	p.sps_id = (uint8_t)br_ue(&b);
	if (id >= 256 || p.sps_id >= 32)
		return VFH264_ERR_BITSTREAM;
	p.entropy = (uint8_t)br_u(&b, 1);
	p.bottom_field_pic_order = (uint8_t)br_u(&b, 1);
	if (br_ue(&b))					/* num_slice_groups_minus1: FMO */
		return VFH264_ERR_UNSUPPORTED;
	p.l0_default = (uint8_t)umin(br_ue(&b), 31);
	p.l1_default = (uint8_t)umin(br_ue(&b), 31);
	p.weighted_pred = (uint8_t)br_u(&b, 1);
	p.weighted_bipred = (uint8_t)br_u(&b, 2);
	p.pic_init_qp = (int8_t)(26 + br_se(&b));
	br_se(&b);					/* pic_init_qs */
	p.chroma_qp_offset = (int8_t)br_se(&b);
	p.second_chroma_qp_offset = p.chroma_qp_offset;
	p.deblocking_control = (uint8_t)br_u(&b, 1);
	p.constrained_intra = (uint8_t)br_u(&b, 1);
	p.redundant_pic_cnt_present = (uint8_t)br_u(&b, 1);
	if (b.pos < stop) {				/* more_rbsp_data() */
		p.transform_8x8 = (uint8_t)br_u(&b, 1);
		p.scaling_present = (uint8_t)br_u(&b, 1);
		if (p.scaling_present) {
			const struct vfh264_sps *s = &d->sps[p.sps_id];

			scaling_lists(&b, 6 + ((s->valid && s->chroma_format_idc == 3) ? 6 : 2) * p.transform_8x8,
				      p.list_present, p.use_default, p.sl4, p.sl8);
		}
		p.second_chroma_qp_offset = (int8_t)br_se(&b);
	}
	if (b.err)
		return VFH264_ERR_BITSTREAM;
	p.valid = 1;
	d->pps[id] = p;
	return VFH264_OK;
}

/* [JM assign_quant_params, V dyDckkElqENeHkRRkanHftRaISBZZRjD] the 8 matrices the vendor programs;
 * returns 1 when neither SPS nor PPS carries matrices (one "flat" write). */
static int build_qmatrix(const struct vfh264_sps *s, const struct vfh264_pps *p, const uint8_t *m[8])
{
	int i;

	if (!s->scaling_present && !p->scaling_present)
		return 1;
	if (s->scaling_present) {
		for (i = 0; i < 8; i++) {
			if (i < 6) {
				if (!s->list_present[i])	/* fall-back rule A */
					m[i] = i == 0 ? def4_intra : i == 3 ? def4_inter : m[i - 1];
				else
					m[i] = s->use_default[i] ? (i < 3 ? def4_intra : def4_inter) : s->sl4[i];
			} else {
				if (!s->list_present[i])
					m[i] = i == 6 ? def8_intra : def8_inter;
				else
					m[i] = s->use_default[i] ? (i == 6 ? def8_intra : def8_inter) : s->sl8[i - 6];
			}
		}
	}
	if (p->scaling_present) {
		for (i = 0; i < 8; i++) {
			if (i < 6) {
				if (!p->list_present[i]) {	/* fall-back rule B */
					if (i == 0) {
						if (!s->scaling_present)
							m[i] = def4_intra;
					} else if (i == 3) {
						if (!s->scaling_present)
							m[i] = def4_inter;
					} else {
						m[i] = m[i - 1];
					}
				} else {
					m[i] = p->use_default[i] ? (i < 3 ? def4_intra : def4_inter) : p->sl4[i];
				}
			} else {
				if (!p->list_present[i]) {
					if (!s->scaling_present)
						m[i] = i == 6 ? def8_intra : def8_inter;
				} else {
					m[i] = p->use_default[i] ? (i == 6 ? def8_intra : def8_inter) : p->sl8[i - 6];
				}
			}
		}
	}
	return 0;
}

/* ------------------------------------------------------------------------------------------------
 * slice header */

struct mod_op {
	uint8_t idc;
	uint32_t val;
};

struct slice {
	uint8_t nal_type, nal_ref_idc, idr, type, field_pic, bottom_field;
	uint32_t first_mb, pps_id, frame_num, poc_lsb;
	int32_t delta_poc_bottom, delta_poc[2];
	uint8_t direct_spatial, override_present, override_flag;
	uint32_t num_ref_idx[2];
	uint8_t mod_flag[2], mod_n[2];
	struct mod_op mod[2][34];
	uint8_t apply_weights, pwt_parsed;
	uint32_t pwt1;
	uint16_t pwt_n;
	uint32_t pwt[194];
	uint8_t no_output_prior, long_term_ref, adaptive, mmco_n;
	struct { uint8_t op; uint32_t a, b; } mmco[40];
	uint8_t cabac_init_idc;
	int32_t qp;
	uint8_t disable_deblocking;
	int8_t alpha_div2, beta_div2;
	uint32_t header_bits;		/* RBSP bits after the NAL header byte */
};

/* [V pred_weight_table, viddec_h264_header.c:1140] the vendor's write-port table: entry =
 * exist<<31 | waddr<<16 | (offset & 0xff)<<8 | (weight & 0xff); waddr: list0 luma i, list0 chroma
 * 32+2i(+1), list1 luma 96+i, list1 chroma 128+2i(+1).  Weights/offsets clamped to [-128, 128]. */
static void pwt_entry(struct slice *sl, int exist, uint32_t waddr, int32_t w, int32_t o)
{
	w = MIN(MAX(w, -128), 128);
	o = MIN(MAX(o, -128), 128);
	if (sl->pwt_n < 193)
		sl->pwt[sl->pwt_n++] = (exist ? 0x80000000u : 0) | (waddr & 0xff) << 16 | ((uint32_t)o & 0xff) << 8 | ((uint32_t)w & 0xff);
}

static void pred_weight_table(struct br *b, struct slice *sl, const struct vfh264_sps *s, uint32_t *pwt1)
{
	uint32_t lwd, cwd = 0, i, list, c;

	lwd = br_ue(b) & 0xff;
	*pwt1 = (*pwt1 & 0x8fffffffu) | (lwd & 7) << 28;
	if (s->chroma_format_idc) {
		cwd = br_ue(b) & 0xff;
		*pwt1 = (*pwt1 & 0xf8ffffffu) | (cwd & 7) << 24;
	}
	sl->pwt_n = 0;
	for (list = 0; list < (sl->type == SL_B ? 2u : 1u); list++) {
		uint32_t lbase = list ? 96 : 0, cbase = list ? 128 : 32;

		for (i = 0; i < sl->num_ref_idx[list]; i++) {
			if (br_u(b, 1)) {
				int32_t w = br_se(b), o = br_se(b);

				pwt_entry(sl, 1, lbase + i, w, o);
			} else {
				pwt_entry(sl, 0, lbase + i, 1 << umin(lwd, 8), 0);
			}
			if (s->chroma_format_idc) {
				int f = (int)br_u(b, 1);

				for (c = 0; c < 2; c++) {
					if (f) {
						int32_t w = br_se(b), o = br_se(b);

						pwt_entry(sl, 1, cbase + 2 * i + c, w, o);
					} else {
						pwt_entry(sl, 0, cbase + 2 * i + c, 1 << umin(cwd, 8), 0);
					}
				}
			}
		}
	}
}

static int parse_slice(struct vfh264 *d, const uint8_t *rb, uint32_t n, struct slice *sl, uint32_t *pwt1)
{
	struct br b = { rb, n * 8, 8, 0 };
	const struct vfh264_sps *s;
	const struct vfh264_pps *p;
	uint32_t t, list;

	sl->nal_type = rb[0] & 0x1f;
	sl->nal_ref_idc = (rb[0] >> 5) & 3;
	sl->idr = sl->nal_type == 5;
	sl->first_mb = br_ue(&b);
	t = br_ue(&b);
	if (t > 9)
		return VFH264_ERR_BITSTREAM;
	sl->type = (uint8_t)(t % 5);
	if (sl->type == SL_SP || sl->type == SL_SI)
		return VFH264_ERR_UNSUPPORTED;		/* Extended profile */
	sl->pps_id = br_ue(&b);
	if (sl->pps_id >= 256 || !d->pps[sl->pps_id].valid)
		return VFH264_ERR_BITSTREAM;
	p = &d->pps[sl->pps_id];
	s = &d->sps[p->sps_id];
	if (!s->valid)
		return VFH264_ERR_BITSTREAM;
	sl->frame_num = br_u(&b, s->log2_max_frame_num);
	sl->field_pic = sl->bottom_field = 0;
	if (!s->frame_mbs_only) {
		sl->field_pic = (uint8_t)br_u(&b, 1);
		if (sl->field_pic)
			return VFH264_ERR_UNSUPPORTED;	/* field pictures (PAFF) not implemented */
	}
	if (sl->idr)
		br_ue(&b);				/* idr_pic_id */
	sl->poc_lsb = 0;
	sl->delta_poc_bottom = sl->delta_poc[0] = sl->delta_poc[1] = 0;
	if (s->poc_type == 0) {
		sl->poc_lsb = br_u(&b, s->log2_max_poc_lsb);
		if (p->bottom_field_pic_order && !sl->field_pic)
			sl->delta_poc_bottom = br_se(&b);
	}
	if (s->poc_type == 1 && !s->delta_pic_order_always_zero) {
		sl->delta_poc[0] = br_se(&b);
		if (p->bottom_field_pic_order && !sl->field_pic)
			sl->delta_poc[1] = br_se(&b);
	}
	if (p->redundant_pic_cnt_present && br_ue(&b))
		return 1;				/* redundant coded slice */
	if (sl->type == SL_B)
		sl->direct_spatial = (uint8_t)br_u(&b, 1);
	/* [JM] defaults first, override only for P/B */
	sl->num_ref_idx[0] = p->l0_default + 1u;
	sl->num_ref_idx[1] = p->l1_default + 1u;
	sl->override_present = sl->type == SL_P || sl->type == SL_B;
	sl->override_flag = 0;
	if (sl->override_present) {
		sl->override_flag = (uint8_t)br_u(&b, 1);
		if (sl->override_flag) {
			sl->num_ref_idx[0] = br_ue(&b) + 1;
			if (sl->type == SL_B)
				sl->num_ref_idx[1] = br_ue(&b) + 1;
		}
	}
	if (sl->num_ref_idx[0] > 32 || sl->num_ref_idx[1] > 32)
		return VFH264_ERR_BITSTREAM;
	/* ref_pic_list_modification */
	sl->mod_flag[0] = sl->mod_flag[1] = sl->mod_n[0] = sl->mod_n[1] = 0;
	for (list = 0; list < 2; list++) {
		if (sl->type == SL_I || (list == 1 && sl->type != SL_B))
			continue;
		sl->mod_flag[list] = (uint8_t)br_u(&b, 1);
		if (!sl->mod_flag[list])
			continue;
		for (;;) {
			uint32_t idc = br_ue(&b);

			if (idc == 3 || b.err)
				break;
			if (idc > 3 || sl->mod_n[list] >= 33)
				return VFH264_ERR_BITSTREAM;
			sl->mod[list][sl->mod_n[list]].idc = (uint8_t)idc;
			sl->mod[list][sl->mod_n[list]++].val = br_ue(&b);
		}
	}
	sl->apply_weights = 0;
	sl->pwt_parsed = 0;
	sl->pwt_n = 0;
	if ((p->weighted_pred && sl->type == SL_P) || (p->weighted_bipred == 1 && sl->type == SL_B)) {
		pred_weight_table(&b, sl, s, pwt1);
		sl->pwt_parsed = 1;
	}
	/* [JM] apply_weights is also set for implicit bi-prediction (table then empty: one 0 write) */
	sl->apply_weights = (p->weighted_pred && sl->type == SL_P) || (p->weighted_bipred > 0 && sl->type == SL_B);
	sl->no_output_prior = sl->long_term_ref = sl->adaptive = sl->mmco_n = 0;
	if (sl->nal_ref_idc) {
		if (sl->idr) {
			sl->no_output_prior = (uint8_t)br_u(&b, 1);
			sl->long_term_ref = (uint8_t)br_u(&b, 1);
		} else {
			sl->adaptive = (uint8_t)br_u(&b, 1);
			while (sl->adaptive) {
				uint32_t op = br_ue(&b), a = 0, c = 0;

				if (op == 0 || b.err)
					break;
				if (op > 6 || sl->mmco_n >= 40)
					return VFH264_ERR_BITSTREAM;
				if (op == 1 || op == 3)
					a = br_ue(&b);		/* difference_of_pic_nums_minus1 */
				if (op == 2)
					a = br_ue(&b);		/* long_term_pic_num */
				if (op == 3 || op == 6)
					c = br_ue(&b);		/* long_term_frame_idx */
				if (op == 4)
					a = br_ue(&b);		/* max_long_term_frame_idx_plus1 */
				sl->mmco[sl->mmco_n].op = (uint8_t)op;
				sl->mmco[sl->mmco_n].a = a;
				sl->mmco[sl->mmco_n++].b = c;
			}
		}
	}
	sl->cabac_init_idc = 0;
	if (p->entropy && sl->type != SL_I)
		sl->cabac_init_idc = (uint8_t)br_ue(&b);
	sl->qp = p->pic_init_qp + br_se(&b);
	sl->disable_deblocking = 0;
	sl->alpha_div2 = sl->beta_div2 = 0;
	if (p->deblocking_control) {
		sl->disable_deblocking = (uint8_t)br_ue(&b);
		if (sl->disable_deblocking != 1) {
			sl->alpha_div2 = (int8_t)br_se(&b);
			sl->beta_div2 = (int8_t)br_se(&b);
		}
	}
	if (b.err)
		return VFH264_ERR_BITSTREAM;
	sl->header_bits = b.pos - 8;			/* counted after the NAL header byte, RBSP */
	return VFH264_OK;
}

/* ------------------------------------------------------------------------------------------------
 * queue */

static void emit(struct vfh264 *d, uint32_t op, uint32_t reg, uint32_t be, uint32_t value)
{
	if (d->qn >= VFH264_QUEUE_BYTES / 8) {
		d->q_overflow = 1;
		return;
	}
	d->q[2 * d->qn] = value;
	d->q[2 * d->qn + 1] = op << 20 | (reg & 0xffff) << 4 | be;
	d->qn++;
}

static void wr(struct vfh264 *d, uint32_t reg, uint32_t value)
{
	emit(d, 1, reg, 0xf, value);
}

static void wr_buf(struct vfh264 *d, int slot, int sub, uint32_t value)
{
	wr(d, R_BUF_CFG, 0x80000000u | (uint32_t)(slot & 0x1f) << 8 | (uint32_t)sub);
	wr(d, R_BUF_DATA, value);
}

/* ------------------------------------------------------------------------------------------------
 * layout: frame-buffer count and sizes [V WWrBvwtFBLUlZVuTpFTaRjoaFRURtnuB, viddec_h264.c:3231;
 * MzyOehVxKsszPlpOZswiFndfgfOaXIpw, viddec_h264_fbmgr.c:793; lYddNHbyZnoSReleHdzItnTqJmfjERbC] */

static const uint32_t level_limits[][3] = {	/* level_idc, MaxFS, MaxDPB bytes (vendor table) */
	{ 10, 99, 152064 }, { 11, 396, 345600 }, { 12, 396, 912384 }, { 13, 396, 912384 }, { 20, 396, 912384 },
	{ 21, 792, 1824768 }, { 22, 1620, 3110400 }, { 30, 1620, 3110400 }, { 31, 3600, 6912000 },
	{ 32, 5120, 7864320 }, { 40, 8192, 12582912 }, { 41, 8192, 12582912 }, { 42, 8704, 13369344 },
	{ 50, 22080, 42393600 }, { 51, 36864, 70778880 },
};

/* the vendor's DPB size: level limit, then min() with max_dec_frame_buffering (VUI) or num_ref_frames */
static int vendor_dpb_size(const struct vfh264_sps *s)
{
	uint32_t w = s->width_mbs, h = s->height_map_units * (2u - s->frame_mbs_only), fs = w * h, i;
	int size = 16, v;

	for (i = 0; i < sizeof(level_limits) / sizeof(level_limits[0]); i++) {
		if (level_limits[i][0] < s->level_idc || level_limits[i][1] < fs || 8 * level_limits[i][1] < w * w ||
		    8 * level_limits[i][1] < h * h)
			continue;
		size = (int)(level_limits[i][2] / (fs * 384));
		break;
	}
	size = MIN(size, 16);
	v = s->restriction ? s->max_dec_frame_buffering : s->max_num_ref_frames;
	v = MAX(v, 1);
	return MIN(size, v);
}

static int setup_layout(struct vfh264 *d, const struct vfh264_sps *s)
{
	uint32_t w = s->width_mbs, h = s->height_map_units * (2u - s->frame_mbs_only), mbs = w * h;
	uint32_t hb2 = (h + 1) / 2, pix = w * 16 * h * 16, base, avail;
	int dpb = vendor_dpb_size(s), extra = d->cfg.extra_fb ? d->cfg.extra_fb : 3, n;

	if (pix < 414721)
		extra += 6;
	else if (pix < 921601)
		extra += 3;
	n = dpb + extra;
	if (d->cfg.max_slots)
		n = MIN(n, d->cfg.max_slots);
	n = MIN(n, VFH264_MAX_SLOTS);
	d->y_bytes = w * 512 * hb2;
	d->frame_bytes = d->y_bytes + w * 512 * ((hb2 + 1) / 2);
	if (s->direct_8x8 && pix >= 921601 && !(w * 16 == 1904 && h * 16 == 976))
		d->mbcol_per_frame = (mbs + 384) * 32;
	else
		d->mbcol_per_frame = (mbs + 192) * 64;
	d->queue_phys = d->cfg.work_phys;
	d->neigh_phys = d->queue_phys + VFH264_QUEUE_BYTES;
	base = (d->neigh_phys + VFH264_NEIGH_BYTES + 0xfff) & ~0xfffu;
	avail = d->cfg.work_phys + d->cfg.work_size - base;
	/* shrink to what fits; at least DPB + current + one displayed frame */
	while (n > dpb + 2 && ((d->mbcol_per_frame * (uint32_t)n + 0xfff) & ~0xfffu) + d->frame_bytes * (uint32_t)n > avail)
		n--;
	if (((d->mbcol_per_frame * (uint32_t)n + 0xfff) & ~0xfffu) + d->frame_bytes * (uint32_t)n > avail)
		return VFH264_ERR_NOMEM;
	d->nslots = (uint8_t)n;
	d->mbcol_phys = base;
	base = (base + d->mbcol_per_frame * (uint32_t)n + 0xfff) & ~0xfffu;
	for (n = 0; n < d->nslots; n++) {
		d->slot_y[n] = base + (uint32_t)n * d->frame_bytes;
		d->slot_c[n] = d->slot_y[n] + d->y_bytes;
	}
	d->dpb_size = (uint8_t)dpb;
	/* [V init_dpb, rMUJCaAjePihLYuweNtQHeKrHAHNQQfg] */
	d->dpb_num_ref = s->max_num_ref_frames;
	d->v_poc_step = d->v_first_poc = d->v_second_poc = -1;
	d->v_flag = 0;
	d->v_lpoc = 0;
	memset(d->hwmap, 0xff, sizeof(d->hwmap));
	memset(d->hw_used, 0, sizeof(d->hw_used));
	d->width_mbs = (uint16_t)w;
	d->height_mbs = (uint16_t)h;
	d->layout_valid = 1;
	d->emit_setup = 1;
	return VFH264_OK;
}

/* ------------------------------------------------------------------------------------------------
 * DPB, output */

static int slot_busy(const struct vfh264 *d, int slot)
{
	int i;

	if (d->slot_hold[slot] || d->slot_outq[slot] || (d->cur_pending && d->cur_slot == slot))
		return 1;
	for (i = 0; i < d->dpb_used; i++)
		if (d->dpb[i].slot == slot)
			return 1;
	return 0;
}

/* [V] the frame-buffer manager hands out the lowest free index */
static int alloc_slot(struct vfh264 *d)
{
	int i;

	for (i = 0; i < d->nslots; i++)
		if (!slot_busy(d, i))
			return i;
	return -1;
}

/* hand a frame to the caller's output queue (the vendor's display queue) and remember the first two
 * output POCs [V UKQknuJIlNnnSLDidCJaDlbzsejAvjNN] */
static void output_fs(struct vfh264 *d, const struct vfh264_fs *fs)
{
	const struct vfh264_sps *s = &d->sps[d->active_sps];
	int qmax = (int)(sizeof(d->outq) / sizeof(d->outq[0]));
	struct vfh264_frame *f;

	if (d->v_first_poc == -1)
		d->v_first_poc = fs->poc;
	else if (d->v_second_poc == -1)
		d->v_second_poc = fs->poc;
	d->v_lpoc = fs->poc;
	if (fs->non_existing || fs->slot >= d->nslots || d->outq_n >= qmax)
		return;
	f = &d->outq[(d->outq_head + d->outq_n++) % qmax];
	memset(f, 0, sizeof(*f));
	f->slot = fs->slot;
	f->y_phys = d->slot_y[fs->slot];
	f->c_phys = d->slot_c[fs->slot];
	f->width = (uint16_t)(d->width_mbs * 16);
	f->height = (uint16_t)(d->height_mbs * 16);
	f->stride_mbs = d->width_mbs;
	f->crop_x = s->crop_l;
	f->crop_y = s->crop_t;
	f->crop_w = (uint16_t)(f->width - s->crop_l - s->crop_r);
	f->crop_h = (uint16_t)(f->height - s->crop_t - s->crop_b);
	f->poc = fs->poc;
	f->decode_index = fs->decode_index;
	f->type = (char)fs->type;
	f->error = fs->error;
	d->slot_outq[fs->slot]++;
}

static void remove_fs(struct vfh264 *d, int i)
{
	memmove(&d->dpb[i], &d->dpb[i + 1], (size_t)(d->dpb_used - i - 1) * sizeof(d->dpb[0]));
	d->dpb_used--;
}

/* [JM/V remove_unused_frame_from_dpb, USARpaizQmGyVPFFFpfbkHiegPSrLFSd] the first frame store (in
 * insertion order) that is output and no longer a reference; this is where the vendor gives the
 * frame buffer back to its frame-buffer manager */
static int remove_unused(struct vfh264 *d)
{
	int i;

	for (i = 0; i < d->dpb_used; i++) {
		if (d->dpb[i].is_output && !d->dpb[i].is_reference) {
			remove_fs(d, i);
			return 1;
		}
	}
	return 0;
}

static int waiting_for_output(const struct vfh264 *d)
{
	int i, n = 0;

	for (i = 0; i < d->dpb_used; i++)
		n += !d->dpb[i].is_output;
	return n;
}

/* [V MSLAgtbucgEwSJFqKSnYQCJAWwBaSnfo] output the not-yet-output frame with the smallest POC (it stays
 * in the DPB); *poc = its POC or -1 */
static int output_smallest(struct vfh264 *d, int32_t *poc)
{
	int i, pos = -1;

	for (i = 0; i < d->dpb_used; i++)
		if (!d->dpb[i].is_output && (pos < 0 || d->dpb[i].poc < d->dpb[pos].poc))
			pos = i;
	if (pos < 0) {
		*poc = -1;
		return 0;
	}
	*poc = d->dpb[pos].poc;
	d->dpb[pos].is_output = 1;
	output_fs(d, &d->dpb[pos]);
	return 1;
}

/* [V laWlvWxKYAiRmFalypCjQnRFPwUvuadT] output the frame with exactly this POC if it waits.  Not in the
 * vendor: refused while a frame with a smaller POC still waits (the vendor would then output out of
 * order, e.g. POC type 2 with non-reference pictures); never happens in the traced streams. */
static int output_poc(struct vfh264 *d, int32_t poc)
{
	int i;

	for (i = 0; i < d->dpb_used; i++)
		if (!d->dpb[i].is_output && d->dpb[i].poc < poc)
			return 0;
	for (i = 0; i < d->dpb_used; i++) {
		if (d->dpb[i].poc == poc && !d->dpb[i].is_output) {
			d->dpb[i].is_output = 1;
			output_fs(d, &d->dpb[i]);
			return 1;
		}
	}
	return 0;
}

/* [V DPMmeuCqcQaCqHbOtRvnYDzPZMDhambU = flush_dpb] */
static void flush_dpb(struct vfh264 *d)
{
	int32_t poc;
	int i;

	for (i = 0; i < d->dpb_used; i++)
		d->dpb[i].is_reference = d->dpb[i].is_long_term = 0;
	while (remove_unused(d))
		;
	for (i = 0; waiting_for_output(d); ) {
		output_smallest(d, &poc);
		remove_unused(d);
		if (++i > d->dpb_size + 4)
			break;
	}
}

/* [V dwEAUzjEixRWfqEsNiBUunIaZknuLHdd] POC distance of consecutive pictures, from the DPB contents:
 * 1 when differences of 1 are at least as frequent as differences of 2, else 2 */
static int32_t poc_step_estimate(const struct vfh264 *d)
{
	int32_t v[VFH264_MAX_DPB + 2], t;
	int i, j, n1 = 0, n2 = 0;

	for (i = 0; i < d->dpb_used; i++) {
		for (t = d->dpb[i].poc, j = i; j > 0 && v[j - 1] > t; j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
	for (i = 0; i + 1 < d->dpb_used; i++) {
		n1 += v[i + 1] - v[i] == 1;
		n2 += v[i + 1] - v[i] == 2;
	}
	return !n1 ? 2 : n1 < n2 ? 2 : 1;
}

/* [V bgcHgHdoWxkeDkhaYSQCPoNTkOVLNVcY] the POC expected after poc */
static int32_t next_poc(const struct vfh264 *d, int32_t poc)
{
	if (d->v_first_poc == 0 && d->v_second_poc == 1)
		return poc + 1;
	return poc + d->v_poc_step;
}

static int count_refs(const struct vfh264 *d, int long_term)
{
	int i, n = 0;

	for (i = 0; i < d->dpb_used; i++)
		n += d->dpb[i].is_reference && (!!d->dpb[i].is_long_term == long_term);
	return n;
}

/* [V sliding window, viddec_h264_mbuffer.c:1540-1557] */
static void sliding_window(struct vfh264 *d)
{
	int i;

	if (count_refs(d, 0) < d->dpb_num_ref - count_refs(d, 1) || !d->dpb_used)
		return;
	for (i = 0; i < d->dpb_used; i++) {
		if (d->dpb[i].is_reference && !d->dpb[i].is_long_term) {
			d->dpb[i].is_reference = 0;
			if (d->dpb_size < d->dpb_num_ref)
				d->dpb_num_ref--;
			return;
		}
	}
}

static void update_pic_nums(struct vfh264 *d, uint32_t frame_num)
{
	const struct vfh264_sps *s = &d->sps[d->active_sps];
	uint32_t max_fn = 1u << s->log2_max_frame_num;
	int i;

	for (i = 0; i < d->dpb_used; i++) {
		struct vfh264_fs *f = &d->dpb[i];

		f->frame_num_wrap = f->frame_num > frame_num ? (int32_t)f->frame_num - (int32_t)max_fn : (int32_t)f->frame_num;
		f->pic_num = f->frame_num_wrap;
		f->long_term_pic_num = f->long_term_frame_idx;
	}
}

static struct vfh264_fs *find_short(struct vfh264 *d, int32_t pic_num)
{
	int i;

	for (i = 0; i < d->dpb_used; i++)
		if (d->dpb[i].is_reference && !d->dpb[i].is_long_term && d->dpb[i].pic_num == pic_num)
			return &d->dpb[i];
	return NULL;
}

static struct vfh264_fs *find_long(struct vfh264 *d, int32_t lt_pic_num)
{
	int i;

	for (i = 0; i < d->dpb_used; i++)
		if (d->dpb[i].is_reference && d->dpb[i].is_long_term && d->dpb[i].long_term_pic_num == lt_pic_num)
			return &d->dpb[i];
	return NULL;
}

static void unmark_long_idx(struct vfh264 *d, int32_t idx, const struct vfh264_fs *keep)
{
	int i;

	for (i = 0; i < d->dpb_used; i++)
		if (&d->dpb[i] != keep && d->dpb[i].is_long_term && d->dpb[i].long_term_frame_idx == idx)
			d->dpb[i].is_reference = d->dpb[i].is_long_term = 0;
}

/* [S 8.2.5.4, JM adaptive_memory_management] frames only */
static void adaptive_marking(struct vfh264 *d)
{
	int k, i;

	update_pic_nums(d, d->cur_frame_num);
	for (k = 0; k < d->cur_mmco_n; k++) {
		uint32_t a = d->cur_mmco[k].a, b = d->cur_mmco[k].b;
		struct vfh264_fs *f;

		switch (d->cur_mmco[k].op) {
		case 1:
			f = find_short(d, (int32_t)d->cur_frame_num - (int32_t)(a + 1));
			if (f)
				f->is_reference = 0;
			break;
		case 2:
			f = find_long(d, (int32_t)a);
			if (f)
				f->is_reference = f->is_long_term = 0;
			break;
		case 3:
			f = find_short(d, (int32_t)d->cur_frame_num - (int32_t)(a + 1));
			if (f) {
				unmark_long_idx(d, (int32_t)b, f);
				f->is_long_term = 1;
				f->long_term_frame_idx = f->long_term_pic_num = (int32_t)b;
			}
			break;
		case 4:
			d->max_long_term_frame_idx = (int)a - 1;
			for (i = 0; i < d->dpb_used; i++)
				if (d->dpb[i].is_long_term && d->dpb[i].long_term_frame_idx > d->max_long_term_frame_idx)
					d->dpb[i].is_reference = d->dpb[i].is_long_term = 0;
			break;
		case 5:
			for (i = 0; i < d->dpb_used; i++)
				d->dpb[i].is_reference = d->dpb[i].is_long_term = 0;
			d->max_long_term_frame_idx = -1;
			d->cur_mmco5 = 1;
			break;
		case 6:
			unmark_long_idx(d, (int32_t)b, NULL);
			d->cur_long_term = 1;
			d->cur_lt_idx = (int32_t)b;
			break;
		}
	}
}

/* store the finished current picture: marking, then the vendor's output process [V store_picture_in_dpb,
 * mRTtPWRByWLLLqlhGeBOrEiPWrHtxiAY, viddec_h264_mbuffer.c:1976-2165].  Unlike JM it never bumps to make
 * room: once the DPB holds more frames than its size it outputs in POC order (and frees one unused
 * frame per output), then keeps outputting while the next expected POC is waiting. */
static void store_current(struct vfh264 *d)
{
	struct vfh264_fs cur;

	memset(&cur, 0, sizeof(cur));
	cur.slot = d->cur_slot;
	cur.frame_num = d->cur_frame_num;
	cur.decode_index = d->decode_count;
	cur.poc = d->cur_poc;
	cur.top_poc = d->cur_top_poc;
	cur.bottom_poc = d->cur_bottom_poc;
	cur.mbaff = d->cur_mbaff;
	cur.type = d->cur_type;
	cur.error = d->cur_error;
	cur.is_reference = d->cur_ref;
	if (d->cur_idr) {
		flush_dpb(d);			/* also with no_output_of_prior_pics_flag [V gSeLY...] */
		d->max_long_term_frame_idx = d->cur_lt_ref_flag ? 0 : -1;
		if (d->cur_lt_ref_flag) {
			cur.is_long_term = 1;
			cur.long_term_frame_idx = 0;
		}
	} else if (d->cur_ref && d->cur_adaptive) {
		adaptive_marking(d);
		if (d->cur_long_term) {
			cur.is_long_term = 1;
			cur.long_term_frame_idx = d->cur_lt_idx;
		}
	}
	if (d->cur_mmco5) {				/* [S 8.2.1] POC relative to the MMCO5 picture */
		cur.top_poc -= cur.poc;
		cur.bottom_poc -= cur.poc;
		cur.poc = MIN(cur.top_poc, cur.bottom_poc);
		cur.frame_num = 0;
		flush_dpb(d);
	}
	if (!d->cur_idr && d->cur_ref && !d->cur_adaptive)
		sliding_window(d);
	if (d->dpb_used >= d->dpb_size)
		remove_unused(d);
	if (d->dpb_used >= VFH264_MAX_DPB)		/* broken stream: make room */
		remove_fs(d, 0);
	d->dpb[d->dpb_used++] = cur;
	if (d->dpb_used >= d->dpb_size || d->dpb_used >= 7) {
		int32_t k;

		if (d->dpb_used > d->dpb_size) {
			if (d->v_poc_step < 0)
				d->v_poc_step = poc_step_estimate(d);
			while (d->dpb_used > d->dpb_size) {
				int32_t poc;

				if (!output_smallest(d, &poc)) {
					d->v_lpoc = poc;
					break;
				}
				d->v_flag = 1;
				remove_unused(d);
			}
		}
		/* the vendor reads the POC of the last output_smallest() from a stack slot that is not
		 * written when nothing was output above; in the emulator traces it then holds the POC of
		 * the last frame output by any path, which is what v_lpoc models */
		k = next_poc(d, d->v_lpoc);
		while (output_poc(d, k) && d->v_flag == 1) {
			k = next_poc(d, k);
			remove_unused(d);
		}
	}
}

/* [S 8.2.5.2] frame_num gaps: non-existing frames, sliding window marking, no frame buffer */
static void fill_frame_num_gap(struct vfh264 *d, uint32_t frame_num)
{
	const struct vfh264_sps *s = &d->sps[d->active_sps];
	uint32_t max_fn = 1u << s->log2_max_frame_num, fn = (d->prev_ref_frame_num + 1) % max_fn;
	int guard = 0;

	while (fn != frame_num && guard++ < 32) {
		struct vfh264_fs f;

		memset(&f, 0, sizeof(f));
		f.non_existing = 1;
		f.is_reference = 1;
		f.is_output = 1;
		f.slot = 0xff;
		f.frame_num = fn;
		sliding_window(d);
		if (d->dpb_used >= d->dpb_size)
			remove_unused(d);
		if (d->dpb_used >= VFH264_MAX_DPB)
			remove_fs(d, 0);
		d->dpb[d->dpb_used++] = f;
		d->prev_ref_frame_num = fn;
		d->prev_frame_num = fn;
		fn = (fn + 1) % max_fn;
	}
}

/* ------------------------------------------------------------------------------------------------
 * POC [S 8.2.1] */

static void compute_poc(struct vfh264 *d, const struct slice *sl, const struct vfh264_sps *s)
{
	uint32_t max_fn = 1u << s->log2_max_frame_num;
	int32_t top = 0, bot = 0, fno = 0;

	if (s->poc_type == 0) {
		int32_t max_lsb = 1 << s->log2_max_poc_lsb, pmsb, plsb, msb, lsb = (int32_t)sl->poc_lsb;

		if (sl->idr) {
			pmsb = plsb = 0;
		} else if (d->prev_ref_has_mmco5) {
			pmsb = 0;
			plsb = d->prev_ref_bottom_field ? 0 : d->prev_ref_top_poc;
		} else {
			pmsb = d->prev_poc_msb;
			plsb = d->prev_poc_lsb;
		}
		if (lsb < plsb && plsb - lsb >= max_lsb / 2)
			msb = pmsb + max_lsb;
		else if (lsb > plsb && lsb - plsb > max_lsb / 2)
			msb = pmsb - max_lsb;
		else
			msb = pmsb;
		top = msb + lsb;
		bot = top + sl->delta_poc_bottom;
		if (sl->nal_ref_idc) {
			d->prev_poc_msb = msb;
			d->prev_poc_lsb = lsb;
		}
	} else {
		uint32_t prev_fn = d->prev_has_mmco5 ? 0 : d->prev_frame_num;
		int32_t prev_off = d->prev_has_mmco5 ? 0 : d->prev_frame_num_offset;

		if (sl->idr)
			fno = 0;
		else if (prev_fn > sl->frame_num)
			fno = prev_off + (int32_t)max_fn;
		else
			fno = prev_off;
		if (s->poc_type == 1) {
			int32_t abs_fn = s->num_ref_frames_in_poc_cycle ? fno + (int32_t)sl->frame_num : 0, exp = 0, delta = 0;
			uint32_t i;

			if (!sl->nal_ref_idc && abs_fn > 0)
				abs_fn--;
			for (i = 0; i < s->num_ref_frames_in_poc_cycle; i++)
				delta += s->offset_for_ref_frame[i];
			if (abs_fn > 0) {
				int32_t cycle = (abs_fn - 1) / s->num_ref_frames_in_poc_cycle;
				int32_t in_cycle = (abs_fn - 1) % s->num_ref_frames_in_poc_cycle;

				exp = cycle * delta;
				for (i = 0; i <= (uint32_t)in_cycle; i++)
					exp += s->offset_for_ref_frame[i];
			}
			if (!sl->nal_ref_idc)
				exp += s->offset_for_non_ref_pic;
			top = exp + sl->delta_poc[0];
			bot = top + s->offset_for_top_to_bottom_field + sl->delta_poc[1];
		} else {
			if (sl->idr)
				top = 0;
			else if (!sl->nal_ref_idc)
				top = 2 * (fno + (int32_t)sl->frame_num) - 1;
			else
				top = 2 * (fno + (int32_t)sl->frame_num);
			bot = top;
		}
	}
	d->prev_frame_num_offset = fno;
	d->cur_top_poc = top;
	d->cur_bottom_poc = bot;
	d->cur_poc = MIN(top, bot);
}

/* ------------------------------------------------------------------------------------------------
 * reference lists [S 8.2.4, JM init_lists / reorder_lists] (frames) */

struct reflists {
	struct vfh264_fs *l[2][34];
	int n[2];
};

static int cmp_desc_picnum(const struct vfh264_fs *a, const struct vfh264_fs *b) { return a->pic_num < b->pic_num; }
static int cmp_asc_ltpicnum(const struct vfh264_fs *a, const struct vfh264_fs *b) { return a->long_term_pic_num > b->long_term_pic_num; }
static int cmp_desc_poc(const struct vfh264_fs *a, const struct vfh264_fs *b) { return a->poc < b->poc; }
static int cmp_asc_poc(const struct vfh264_fs *a, const struct vfh264_fs *b) { return a->poc > b->poc; }

static void sort_fs(struct vfh264_fs **v, int n, int (*gt)(const struct vfh264_fs *, const struct vfh264_fs *))
{
	int i, j;

	for (i = 1; i < n; i++) {			/* insertion sort, n <= 16 */
		struct vfh264_fs *t = v[i];

		for (j = i; j > 0 && gt(v[j - 1], t); j--)
			v[j] = v[j - 1];
		v[j] = t;
	}
}

static void init_lists(struct vfh264 *d, const struct slice *sl, struct reflists *rl)
{
	struct vfh264_fs *lt[VFH264_MAX_DPB + 2];
	int i, nlt = 0, n0 = 0, k;

	rl->n[0] = rl->n[1] = 0;
	memset(rl->l, 0, sizeof(rl->l));
	if (sl->type == SL_I)
		return;
	for (i = 0; i < d->dpb_used; i++)
		if (d->dpb[i].is_reference && d->dpb[i].is_long_term)
			lt[nlt++] = &d->dpb[i];
	sort_fs(lt, nlt, cmp_asc_ltpicnum);
	if (sl->type == SL_P) {
		for (i = 0; i < d->dpb_used; i++)
			if (d->dpb[i].is_reference && !d->dpb[i].is_long_term)
				rl->l[0][n0++] = &d->dpb[i];
		sort_fs(rl->l[0], n0, cmp_desc_picnum);
		for (i = 0; i < nlt && n0 < 33; i++)
			rl->l[0][n0++] = lt[i];
		rl->n[0] = n0;
	} else {
		struct vfh264_fs *before[VFH264_MAX_DPB + 2], *after[VFH264_MAX_DPB + 2];
		int nb = 0, na = 0;

		for (i = 0; i < d->dpb_used; i++) {
			if (!d->dpb[i].is_reference || d->dpb[i].is_long_term)
				continue;
			if (d->cur_poc >= d->dpb[i].poc)	/* [JM] >= */
				before[nb++] = &d->dpb[i];
			else
				after[na++] = &d->dpb[i];
		}
		sort_fs(before, nb, cmp_desc_poc);
		sort_fs(after, na, cmp_asc_poc);
		for (k = 0; k < nb; k++)
			rl->l[0][n0++] = before[k];
		for (k = 0; k < na; k++)
			rl->l[0][n0++] = after[k];
		for (k = 0; k < na; k++)
			rl->l[1][k] = after[k];
		for (k = 0; k < nb; k++)
			rl->l[1][na + k] = before[k];
		for (i = 0; i < nlt && n0 < 33; i++) {
			rl->l[0][n0] = lt[i];
			rl->l[1][n0++] = lt[i];
		}
		rl->n[0] = rl->n[1] = n0;
		if (n0 > 1) {
			for (k = 0; k < n0 && rl->l[0][k] == rl->l[1][k]; k++)
				;
			if (k == n0) {
				struct vfh264_fs *t = rl->l[1][0];

				rl->l[1][0] = rl->l[1][1];
				rl->l[1][1] = t;
			}
		}
	}
	rl->n[0] = MIN(rl->n[0], (int)sl->num_ref_idx[0]);
	rl->n[1] = MIN(rl->n[1], (int)sl->num_ref_idx[1]);
	for (k = 0; k < 2; k++)
		for (i = rl->n[k]; i < 34; i++)
			rl->l[k][i] = NULL;
}

static void reorder_list(struct vfh264 *d, const struct slice *sl, struct reflists *rl, int list)
{
	const struct vfh264_sps *s = &d->sps[d->active_sps];
	int32_t max_pic_num = 1 << s->log2_max_frame_num, cur_pic_num = (int32_t)sl->frame_num, pred = cur_pic_num;
	int nact = (int)sl->num_ref_idx[list], ref_idx = 0, k, c, nidx;
	struct vfh264_fs **v = rl->l[list];

	for (k = 0; k < sl->mod_n[list]; k++) {
		const struct mod_op *m = &sl->mod[list][k];
		struct vfh264_fs *pic;
		int32_t pic_num = 0;
		int is_lt = m->idc == 2;

		if (m->idc < 2) {
			int32_t no_wrap;

			if (m->idc == 0) {
				no_wrap = pred - (int32_t)(m->val + 1);
				if (no_wrap < 0)
					no_wrap += max_pic_num;
			} else {
				no_wrap = pred + (int32_t)(m->val + 1);
				if (no_wrap >= max_pic_num)
					no_wrap -= max_pic_num;
			}
			pred = no_wrap;
			pic_num = no_wrap > cur_pic_num ? no_wrap - max_pic_num : no_wrap;
			pic = find_short(d, pic_num);
		} else {
			pic_num = (int32_t)m->val;
			pic = find_long(d, pic_num);
		}
		if (ref_idx > nact)
			break;
		for (c = nact; c > ref_idx; c--)
			v[c] = v[c - 1];
		v[ref_idx++] = pic;
		nidx = ref_idx;
		for (c = ref_idx; c <= nact; c++) {
			if (!v[c])
				continue;
			if (is_lt ? (!v[c]->is_long_term || v[c]->long_term_pic_num != pic_num)
				  : (v[c]->is_long_term || v[c]->pic_num != pic_num))
				v[nidx++] = v[c];
		}
	}
	rl->n[list] = nact;
}

static void build_lists(struct vfh264 *d, const struct slice *sl, struct reflists *rl)
{
	update_pic_nums(d, sl->frame_num);
	init_lists(d, sl, rl);
	if (sl->type == SL_I)
		return;
	if (sl->mod_flag[0])
		reorder_list(d, sl, rl, 0);
	rl->n[0] = (int)sl->num_ref_idx[0];		/* [JM] listXsize = num_ref_idx_active */
	if (sl->type == SL_B) {
		if (sl->mod_flag[1])
			reorder_list(d, sl, rl, 1);
		rl->n[1] = (int)sl->num_ref_idx[1];
	}
}

/* ------------------------------------------------------------------------------------------------
 * per-slice queue block [V h264_drv_decode_slice, viddec_h264.c:609-1180] */

/* ref info word of a storage slot (sub_idx 2) [V viddec_h264.c:973-1058]: two 2-bit ref types (0 short-term,
 * 1 long-term, 2 unused, 3 field absent; equal for frames) and frm_struct (0 frame, 2 MBAFF frame) */
static uint32_t ref_info(int is_ref, int is_lt, int mbaff)
{
	uint32_t t = !is_ref ? 2 : is_lt ? 1 : 0;

	return t << 4 | t | (mbaff ? 0x200u : 0);
}

/* hardware storage slot of frame buffer k: the same number, except with 19 frame buffers where the
 * vendor maps them onto slots 0..17 [V viddec_h264.c:1062-1100] */
static uint32_t hw_slot(const struct vfh264 *d, int k)
{
	return (d->nslots == VFH264_MAX_SLOTS ? d->hwmap[k] : (uint32_t)k) & 0x1f;
}

static int emit_slice(struct vfh264 *d, const struct slice *sl, const struct reflists *rl, int first,
		      const uint8_t *au, uint32_t nal_off, uint32_t nal_end, uint32_t au_phys, uint32_t au_len)
{
	const struct vfh264_pps *p = &d->pps[sl->pps_id];
	const struct vfh264_sps *s = &d->sps[p->sps_id];
	const uint8_t *m[8];
	uint32_t v, i, n, win_start, win_end, wsize, hbits, off, len, trailing = 0, pad = 0;
	uint8_t used[VFH264_MAX_SLOTS];
	int k;

	/* a later slice of the picture may name another PPS/SPS, or the SPS was replaced inside the access
	 * unit: the frame buffers are laid out for the size start_picture() saw, so refuse any other */
	if (s->width_mbs != d->width_mbs || s->height_map_units * (2u - s->frame_mbs_only) != d->height_mbs)
		return VFH264_ERR_BITSTREAM;
	/* SPS */
	v = (uint32_t)s->level_idc << 21 | (uint32_t)(s->chroma_format_idc & 3) << 19 | (uint32_t)s->frame_mbs_only << 18 |
	    (uint32_t)s->mbaff << 17 | (uint32_t)s->direct_8x8 << 16 | (uint32_t)((s->width_mbs - 1) & 0xff) << 8 |
	    ((s->height_map_units - 1u) & 0xff);
	wr(d, R_SPS, v);
	/* PPS */
	v = (uint32_t)p->redundant_pic_cnt_present << 31 | (uint32_t)p->entropy << 15 | (uint32_t)(p->l0_default & 0x1f) << 10 |
	    (uint32_t)(p->l1_default & 0x1f) << 5 | (uint32_t)p->weighted_pred << 4 | (uint32_t)(p->weighted_bipred & 3) << 2 |
	    (uint32_t)p->constrained_intra << 1 | p->transform_8x8;
	wr(d, R_PPS, v);
	/* SHS1: first MB as (x, y) in MB units (MBAFF: first_mb_in_slice counts pairs, y in MB rows);
	 * direct_spatial_mv_pred_flag is the value of the last B slice [V stale] */
	if (sl->type == SL_B)
		d->st_direct_spatial = sl->direct_spatial;
	v = (sl->first_mb % s->width_mbs & 0xff) << 24 | (sl->first_mb / s->width_mbs * (1u + d->cur_mbaff) & 0xff) << 16 |
	    (uint32_t)(sl->nal_ref_idc != 0) << 12 | (uint32_t)sl->type << 8 | (uint32_t)first << 5 |
	    (uint32_t)sl->field_pic << 4 | (uint32_t)sl->bottom_field << 3 | (uint32_t)d->st_direct_spatial << 2 |
	    (sl->cabac_init_idc & 3);
	wr(d, R_SHS1, v);
	/* SHS2: override flag is the last P/B slice's [V stale]; counts: parsed/defaults, l1 only for B */
	if (sl->override_present)
		d->st_override = sl->override_flag;
	if (d->st_override)		/* num_ref_idx[0] is the PPS default unless overridden */
		v = (sl->num_ref_idx[0] - 1) << 24 | (sl->type == SL_B && sl->override_flag ? sl->num_ref_idx[1] - 1 : 0) << 16 |
		    1u << 12;
	else
		v = (uint32_t)(p->l0_default & 0x1f) << 24 | (uint32_t)(p->l1_default & 0x1f) << 16;
	v = (v & 0x1f1f1000u) | (uint32_t)(sl->disable_deblocking & 3) << 8 | (uint32_t)(sl->alpha_div2 & 0xf) << 4 |
	    (uint32_t)(sl->beta_div2 & 0xf);
	wr(d, R_SHS2, v);
	/* weights: PWT1 holds the last parsed denominators [V stale]; table: entries 0,3,6,... first */
	wr(d, R_PWT1, d->st_pwt1);
	if (!sl->apply_weights || !sl->pwt_n) {
		wr(d, R_PWT2, 0);
	} else {
		for (i = 0; i < sl->pwt_n; i += 3)
			wr(d, R_PWT2, sl->pwt[i]);
		for (i = 1; i < sl->pwt_n; i++)
			if (i % 3)
				wr(d, R_PWT2, sl->pwt[i]);
	}
	/* scaling matrices: 6 x 4x4 (8 writes), 2 x 8x8 (32 writes), raster order, two entries per write */
	if (build_qmatrix(s, p, m)) {
		wr(d, R_SCALE, 0x00800000);
	} else {
		for (k = 0; k < 8; k++) {
			n = k < 6 ? 16 : 64;
			for (i = 0; i < n; i += 2)
				wr(d, R_SCALE, (uint32_t)k << 16 | (i == 0 ? 0x100000u : 0) | (uint32_t)m[k][i + 1] << 8 | m[k][i]);
		}
	}
	wr(d, R_QP, (uint32_t)(sl->qp & 0x3f) | (uint32_t)(p->chroma_qp_offset & 0x3f) << 8 |
		    (uint32_t)(p->second_chroma_qp_offset & 0x3f) << 16);
	wr(d, R_MB_OTHRD, 20);
	wr(d, R_CTRL, (uint32_t)(d->width_mbs & 0xff) << 16 | 0x6000 | (d->cfg.scale_en ? 0x100u : 0));
	if (first)
		wr(d, R_MBCNT, 0);
	wr(d, R_MBCOL, d->mbcol_phys & 0x1fffffff);
	wr(d, R_MBNEIGH, d->neigh_phys & 0x1fffffff);
	/* reference list map; the register words keep fields of earlier slices where this slice's lists
	 * are shorter [V stale st_reflist] */
	memset(used, 0, sizeof(used));
	used[d->cur_slot] = 1;
	n = (uint32_t)MAX(rl->n[0], rl->n[1]);
	if (sl->type == SL_I)
		n = 0;
	if (n > 33)
		return VFH264_ERR_BITSTREAM;
	for (i = 0; i < n; i++) {
		uint32_t w = d->st_reflist[i];

		if ((int)i < rl->n[0]) {
			const struct vfh264_fs *f = rl->l[0][i];

			if (!f || f->slot == 0xff)
				return VFH264_ERR_NOREF;
			w = (w & ~0x3fu) | hw_slot(d, f->slot) << 1;
			used[f->slot] = 1;
		}
		if ((int)i < rl->n[1]) {
			const struct vfh264_fs *f = rl->l[1][i];

			if (!f || f->slot == 0xff)
				return VFH264_ERR_NOREF;
			w = (w & ~0x3f00u) | hw_slot(d, f->slot) << 9;
			used[f->slot] = 1;
		}
		w = (w & ~0x801f0000u) | 0x80000000u | i << 16;
		d->st_reflist[i] = w;
		wr(d, R_REFLIST, w);
	}
	if (d->nslots == VFH264_MAX_SLOTS) {
		/* 19 frame buffers: every reference frame keeps its hardware slot, mappings of all other
		 * frames are dropped, the current picture takes the first free slot of 0..17 */
		int j, v;

		for (j = 0; j < d->dpb_used; j++)
			if (d->dpb[j].is_reference && d->dpb[j].slot < VFH264_MAX_SLOTS)
				used[d->dpb[j].slot] = 1;
		for (j = 0; j < VFH264_MAX_SLOTS; j++) {
			if (!used[j] && d->hwmap[j] != 0xff) {
				d->hw_used[d->hwmap[j]] = 0;
				d->hwmap[j] = 0xff;
			}
		}
		if (d->hwmap[d->cur_slot] == 0xff) {
			for (v = 0; v < VFH264_MAX_SLOTS - 1 && d->hw_used[v]; v++)
				;
			if (v == VFH264_MAX_SLOTS - 1)
				return VFH264_ERR_NOSLOT;
			d->hwmap[d->cur_slot] = (uint8_t)v;
			d->hw_used[v] = 1;
		}
	}
	/* storage slots: current picture first, then every other frame in use (list entries; with 19
	 * frame buffers all reference frames), in frame-buffer order */
	wr_buf(d, (int)hw_slot(d, d->cur_slot), 3, d->slot_y[d->cur_slot]);
	wr_buf(d, (int)hw_slot(d, d->cur_slot), 4, d->slot_c[d->cur_slot]);
	wr_buf(d, (int)hw_slot(d, d->cur_slot), 0, (uint32_t)d->cur_top_poc);
	wr_buf(d, (int)hw_slot(d, d->cur_slot), 1, (uint32_t)d->cur_bottom_poc);
	wr_buf(d, (int)hw_slot(d, d->cur_slot), 2, ref_info(d->cur_ref, 0, d->cur_mbaff));
	for (k = 0; k < d->nslots; k++) {
		const struct vfh264_fs *f = NULL;
		int j;

		if (k == d->cur_slot || !used[k] || (d->nslots == VFH264_MAX_SLOTS && d->hwmap[k] == 0xff))
			continue;
		for (j = 0; j < d->dpb_used; j++)
			if (d->dpb[j].slot == k)
				f = &d->dpb[j];
		if (!f)
			return VFH264_ERR_NOREF;
		wr_buf(d, (int)hw_slot(d, k), 3, d->slot_y[k]);
		wr_buf(d, (int)hw_slot(d, k), 4, d->slot_c[k]);
		wr_buf(d, (int)hw_slot(d, k), 0, (uint32_t)f->top_poc);
		wr_buf(d, (int)hw_slot(d, k), 1, (uint32_t)f->bottom_poc);
		wr_buf(d, (int)hw_slot(d, k), 2, ref_info(f->is_reference, f->is_long_term, f->mbaff));
	}
	wr(d, R_CUR_BUF, hw_slot(d, d->cur_slot));
	/* bitstream window [V viddec_h264_vbv.c:55, viddec_h264.c:1111-1158]: the whole access unit,
	 * 256-byte granular; offset/length of slice_data() in bits of the escaped bytes, the slice header
	 * counted the same way (the hardware removes emulation-prevention bytes itself) */
	win_start = au_phys & ~0xffu;
	win_end = (au_phys + au_len + 0xff) & ~0xffu;
	if (win_end - win_start < au_len + 8)
		win_end += 0x100;
	wsize = win_end - win_start;
	hbits = raw_bits(au + nal_off + 4, nal_end - (nal_off + 4), sl->header_bits);
	off = ((au_phys - win_start) + nal_off + 4) * 8 + hbits;
	if (p->entropy && (off & 7)) {
		pad = 8 - (off & 7);
		off = (off + 7) & ~7u;
	}
	if (!p->entropy) {				/* CAVLC: rbsp_stop_one_bit + alignment + trailing zero bytes */
		uint32_t e = nal_end;
		int b;

		while (e > nal_off + 4 && !au[e - 1]) {
			e--;
			trailing += 8;
		}
		if (e > nal_off + 4) {
			for (b = 0; !(au[e - 1] & (1 << b)); b++)
				;
			trailing += (uint32_t)b + 1;
		}
	}
	len = (nal_end - (nal_off + 4)) * 8 - hbits - trailing - pad;
	wr(d, R_VLD_OFFSET, off);
	wr(d, R_VLD_LEN, len);
	wr(d, R_VBV_END, ((win_start + wsize - 1) & 0x0fffff00u) | (win_start & 0x10000000u));
	wr(d, R_VLD_BADDR, (win_start & 0x0fffff00u) | 0x70000000u);
	wr(d, R_START, 0xf);
	emit(d, 4, R_STATE, 1, 1);			/* wait decode_finish */
	emit(d, 4, R_STATE, 0, 0x836fff00);		/* wait busy bits idle */
	wr(d, R_STATE, 5);
	return d->q_overflow ? VFH264_ERR_QUEUE : VFH264_OK;
}

/* ------------------------------------------------------------------------------------------------
 * picture handling */

static int start_picture(struct vfh264 *d, const struct slice *sl, struct vfh264_picture *pic)
{
	const struct vfh264_pps *p = &d->pps[sl->pps_id];
	const struct vfh264_sps *s = &d->sps[p->sps_id];
	uint32_t max_fn = 1u << s->log2_max_frame_num;
	int r, slot;

	if (!d->layout_valid || d->active_sps != p->sps_id || d->width_mbs != s->width_mbs ||
	    d->height_mbs != s->height_map_units * (2u - s->frame_mbs_only)) {
		int new_size = !d->layout_valid || d->width_mbs != s->width_mbs ||
			       d->height_mbs != s->height_map_units * (2u - s->frame_mbs_only);

		if (new_size) {
			int i;

			for (i = 0; i < VFH264_MAX_SLOTS; i++)
				if (d->slot_hold[i] || d->slot_outq[i]) {
					pic->width = s->width_mbs * 16;
					pic->height = s->height_map_units * (2u - s->frame_mbs_only) * 16;
					return VFH264_ERR_NOSLOT;
				}
			d->dpb_used = 0;
			r = setup_layout(d, s);
			if (r)
				return r;
		} else {
			d->dpb_size = (uint8_t)vendor_dpb_size(s);
		}
		d->active_sps = p->sps_id;
	}
	if (!sl->idr && d->decode_count && sl->frame_num != d->prev_ref_frame_num &&
	    sl->frame_num != (d->prev_ref_frame_num + 1) % max_fn)
		fill_frame_num_gap(d, sl->frame_num);
	compute_poc(d, sl, s);
	while (remove_unused(d))			/* [V] picture init frees every unused frame first */
		;
	slot = alloc_slot(d);
	if (slot < 0)
		return VFH264_ERR_NOSLOT;
	d->cur_slot = (uint8_t)slot;
	d->cur_pending = 1;
	d->cur_ref = sl->nal_ref_idc != 0;
	d->cur_idr = sl->idr;
	d->cur_frame_num = sl->frame_num;
	d->cur_mbaff = s->mbaff && !sl->field_pic;
	d->cur_type = (uint8_t)("PBI"[sl->type] + (sl->nal_ref_idc ? 0 : 'a' - 'A'));
	d->cur_lt_ref_flag = sl->long_term_ref;
	d->cur_adaptive = sl->adaptive;
	d->cur_mmco_n = sl->mmco_n;
	memcpy(d->cur_mmco, sl->mmco, sizeof(sl->mmco));
	d->cur_mmco5 = 0;
	d->cur_long_term = 0;
	d->cur_error = 0;
	return VFH264_OK;
}

void vfh264_picture_done(struct vfh264 *d, int error)
{
	int has5 = 0, r;

	if (!d || !d->cur_pending)
		return;
	d->cur_error = (uint8_t)!!error;
	for (r = 0; r < d->cur_mmco_n; r++)
		has5 |= d->cur_mmco[r].op == 5;
	store_current(d);
	/* POC / frame_num history for the next picture */
	d->prev_has_mmco5 = (uint8_t)has5;
	d->prev_frame_num = has5 ? 0 : d->cur_frame_num;
	if (has5)
		d->prev_frame_num_offset = 0;
	if (d->cur_ref) {
		d->prev_ref_frame_num = has5 ? 0 : d->cur_frame_num;
		d->prev_ref_has_mmco5 = (uint8_t)has5;
		d->prev_ref_bottom_field = 0;
		d->prev_ref_top_poc = d->cur_top_poc - d->cur_poc;	/* tempPicOrderCnt after MMCO5 */
		if (has5) {
			d->prev_poc_msb = 0;
			d->prev_poc_lsb = d->prev_ref_top_poc;
		}
	}
	d->cur_pending = 0;
	d->decode_count++;
}

/* ------------------------------------------------------------------------------------------------
 * API */

size_t vfh264_ctx_size(void)
{
	return sizeof(struct vfh264);
}

int vfh264_init(struct vfh264 *d, const struct vfh264_config *cfg)
{
	if (!d || !cfg || !cfg->queue_virt || (cfg->work_phys & 0xfff) || cfg->work_size < 0x100000)
		return VFH264_ERR_ARG;
	memset(d, 0, sizeof(*d));
	d->cfg = *cfg;
	d->q = (uint32_t *)cfg->queue_virt;
	d->max_long_term_frame_idx = -1;
	return VFH264_OK;
}

int vfh264_decode_au(struct vfh264 *d, const uint8_t *au, size_t len, uint32_t au_phys, struct vfh264_picture *pic)
{
	static const uint32_t rbmax = 4096;
	uint8_t rb[4096];
	uint32_t pos = 0, nal_off, nal_end, n;
	struct slice sl;
	struct reflists rl;
	int r, nslices = 0, err = VFH264_ERR_NOPIC;

	if (!d || !d->q || !au || !pic)
		return VFH264_ERR_ARG;
	vfh264_picture_done(d, 0);			/* previous picture, if the caller did not */
	memset(pic, 0, sizeof(*pic));
	d->qn = 0;
	d->q_overflow = 0;
	while (pos + 3 < len) {
		uint32_t i, t;

		/* next start code 00 00 01 */
		for (i = pos; i + 3 <= len && !(au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1); i++)
			;
		if (i + 3 > len)
			break;
		nal_off = i;
		for (i = nal_off + 3; i + 3 <= len && !(au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1); i++)
			;
		nal_end = i + 3 <= len ? i : (uint32_t)len;
		pos = nal_end;
		if (nal_end <= nal_off + 3)
			continue;
		t = au[nal_off + 3] & 0x1f;
		if (t != 1 && t != 5 && t != 7 && t != 8)
			continue;
		n = unescape(au + nal_off + 3, nal_end - nal_off - 3, rb, rbmax);
		if (t == 7 || t == 8) {
			r = t == 7 ? parse_sps(d, rb, n) : parse_pps(d, rb, n);
			if (r && r != VFH264_ERR_UNSUPPORTED)
				return r;
			continue;
		}
		r = parse_slice(d, rb, n, &sl, &d->st_pwt1);
		if (r == 1)
			continue;			/* redundant slice: ignored, like the vendor */
		if (r)
			return r;
		if (!nslices) {
			r = start_picture(d, &sl, pic);
			if (r)
				return r;
			if (d->emit_setup) {
				int k;

				for (k = 0; k < d->nslots; k++) {
					wr_buf(d, k, 3, d->slot_y[k]);
					wr_buf(d, k, 4, d->slot_c[k]);
				}
				d->emit_setup = 0;
			}
		}
		build_lists(d, &sl, &rl);
		r = emit_slice(d, &sl, &rl, !nslices, au, nal_off, nal_end, au_phys, (uint32_t)len);
		if (r) {
			d->cur_pending = 0;
			return r;
		}
		if (!nslices) {
			pic->type = (char)d->cur_type;
			pic->idr = sl.idr;
		}
		nslices++;
		err = VFH264_OK;
	}
	if (err)
		return err;
	pic->queue_phys = d->queue_phys;
	pic->records = d->qn;
	pic->slot = d->cur_slot;
	pic->y_phys = d->slot_y[d->cur_slot];
	pic->c_phys = d->slot_c[d->cur_slot];
	pic->slices = (uint16_t)nslices;
	pic->poc = d->cur_poc;
	pic->mbs = (uint32_t)d->width_mbs * d->height_mbs;
	pic->decode_index = d->decode_count;
	pic->width = (uint16_t)(d->width_mbs * 16);
	pic->height = (uint16_t)(d->height_mbs * 16);
	if (d->cfg.scale_en && d->cfg.hook)
		pic->n_direct = MAX(0, MIN(d->cfg.hook(d->cfg.hook_arg, pic, pic->direct, VFH264_MAX_DIRECT), VFH264_MAX_DIRECT));
	return VFH264_OK;
}

void vfh264_flush(struct vfh264 *d)
{
	if (!d)
		return;
	vfh264_picture_done(d, 0);
	flush_dpb(d);
}

int vfh264_get_output(struct vfh264 *d, struct vfh264_frame *f)
{
	int qmax = (int)(sizeof(d->outq) / sizeof(d->outq[0]));

	if (!d || !d->outq_n)
		return 0;
	*f = d->outq[d->outq_head];
	d->outq_head = (d->outq_head + 1) % qmax;
	d->outq_n--;
	d->slot_outq[f->slot]--;
	d->slot_hold[f->slot]++;
	return 1;
}

void vfh264_release(struct vfh264 *d, int slot)
{
	if (d && slot >= 0 && slot < VFH264_MAX_SLOTS && d->slot_hold[slot])
		d->slot_hold[slot]--;
}

const char *vfh264_strerror(int err)
{
	switch (err) {
	case VFH264_OK: return "ok";
	case VFH264_ERR_ARG: return "bad argument";
	case VFH264_ERR_BITSTREAM: return "bitstream error";
	case VFH264_ERR_UNSUPPORTED: return "unsupported stream feature";
	case VFH264_ERR_NOMEM: return "working area too small";
	case VFH264_ERR_NOSLOT: return "no free frame buffer";
	case VFH264_ERR_QUEUE: return "command queue overflow";
	case VFH264_ERR_NOPIC: return "no picture in access unit";
	case VFH264_ERR_NOREF: return "missing reference picture";
	}
	return "?";
}

int vfh264_split_au(const uint8_t *buf, size_t len, uint32_t *start, int max)
{
	size_t j;
	int n = 0, seen_vcl = 0;

	for (j = 0; j + 3 < len; j++) {
		uint32_t s, t;
		int newau;

		if (!(buf[j] == 0 && buf[j + 1] == 0 && buf[j + 2] == 1))
			continue;
		s = (uint32_t)(j > 0 && buf[j - 1] == 0 ? j - 1 : j);
		t = buf[j + 3] & 0x1f;
		newau = n == 0 || (seen_vcl && (t == 6 || t == 7 || t == 8 || t == 9 ||
					       ((t == 1 || t == 5) && j + 4 < len && (buf[j + 4] & 0x80))));
		if (newau) {
			if (n < max)
				start[n] = s;
			n++;
			seen_vcl = 0;
		}
		if (t == 1 || t == 5)
			seen_vcl = 1;
		j += 2;
	}
	return n;
}
