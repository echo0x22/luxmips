/* vfh264 - command-queue generator for the HiChip HC16xx / D3100 hardware H.264 decoder.
 *
 * Software side of the decoder: parses Annex-B access units (SPS, PPS, slice headers), computes
 * POC, manages the DPB and the hardware's frame-buffer slots, builds the reference lists and emits,
 * per picture, the command queue the vendor driver would emit (8-byte records, one queue per
 * picture, all slices).  The hardware does entropy decoding, reconstruction and deblocking itself.
 * Register map, queue format and the vendor behaviour this mirrors: docs/linux/reverse/H264_DECODER.md
 * and README.md next to this file.
 *
 * Pure C99, libc only (memset/memcpy/memmove), no allocation: the caller owns struct vfh264 and the
 * physical working area.  Not thread safe; one instance per decoder.
 *
 * Usage per access unit (see vfh264-test.c):
 *	vfh264_decode_au(d, au, len, au_phys, &pic)   build the queue (pic.queue_phys, pic.records)
 *	CPU writes pic.direct[] (scaler hook, optional), TOP+0xC0/C4/C8 kick, poll, ack
 *	vfh264_picture_done(d, error)                 picture finished -> DPB, output process
 *	while (vfh264_get_output(d, &frame)) { show frame; ...; vfh264_release(d, frame.slot); }
 * At end of stream vfh264_flush() pushes the remaining frames to the output queue.
 */
#ifndef VFH264_H
#define VFH264_H

#include <stddef.h>
#include <stdint.h>

#define VFH264_QUEUE_BYTES	0x10000u	/* vendor avc-cmd-queue-size: 8192 records */
#define VFH264_NEIGH_BYTES	0xF000u		/* vendor avc-mb-nei-size */
#define VFH264_MAX_SLOTS	19		/* frame buffers; with 19 they are remapped onto hardware slots 0..17 */
#define VFH264_MAX_DPB		19		/* frame stores: the vendor's fs[19] (more than the 16 of the spec) */
#define VFH264_MAX_DIRECT	8

/* hardware register addresses (physical) used by callers */
#define VFH264_REG_TOP		0x18802000u	/* VE top: +0x00 enable, +0xC0..+0xCC command queue */
#define VFH264_REG_H264		0x18802200u	/* H.264 core (+0x88 CTRL_STATE, +0x8C MB_COUNT, +0x90 MBA) */
#define VFH264_REG_SCALER	0x18802400u	/* secondary scaler: +0x00, +0x04, +0x30 (Y), +0x34 (C) */

enum vfh264_err {
	VFH264_OK = 0,
	VFH264_ERR_ARG = -1,		/* bad argument / not initialised */
	VFH264_ERR_BITSTREAM = -2,	/* header could not be parsed */
	VFH264_ERR_UNSUPPORTED = -3,	/* field pictures, FMO/ASO, 4:2:2/4:4:4, >8 bit, ... */
	VFH264_ERR_NOMEM = -4,		/* working area too small for the stream */
	VFH264_ERR_NOSLOT = -5,		/* no free frame buffer: caller holds too many frames */
	VFH264_ERR_QUEUE = -6,		/* command queue overflow (too many slices) */
	VFH264_ERR_NOPIC = -7,		/* access unit without a slice (parameter sets only): no queue */
	VFH264_ERR_NOREF = -8,		/* reference list entry missing (broken stream / lost pictures) */
};

struct vfh264_reg_write {		/* one direct CPU register write (physical address) */
	uint32_t addr, value;
};

struct vfh264_picture {			/* result of vfh264_decode_au() */
	uint32_t queue_phys;		/* -> TOP+0xC0 = (queue_phys & 0x0fffff00) | 0x10000000 */
	uint32_t records;		/* -> TOP+0xC4 */
	int slot;			/* frame buffer written by this picture */
	uint32_t y_phys, c_phys;
	char type;			/* slice type of the first slice: 'I', 'P', 'B' (lower case: non-reference) */
	uint8_t idr;
	uint16_t slices;
	int32_t poc;
	uint32_t mbs;			/* PicSizeInMbs: MB_COUNT expected after the queue */
	uint32_t decode_index;		/* 0, 1, 2 ... in decoding order */
	uint16_t width, height;		/* coded size, also set on NOSLOT when a new layout needs old frames released */
	int n_direct;			/* CPU register writes to do before the queue is started */
	struct vfh264_reg_write direct[VFH264_MAX_DIRECT];
};

struct vfh264_frame {			/* a decoded frame in output order (vfh264_get_output) */
	int slot;
	uint32_t y_phys, c_phys;	/* Y plane, interleaved CbCr plane; tile mode 1 (README) */
	uint16_t width, height;		/* coded size in pixels (multiple of 16) */
	uint16_t stride_mbs;		/* width / 16: tile rows are stride_mbs * 512 bytes apart */
	uint16_t crop_x, crop_y, crop_w, crop_h;	/* display window (SPS cropping) */
	int32_t poc;
	uint32_t decode_index;
	char type;
	uint8_t error;			/* vfh264_picture_done() was told the hardware failed */
};

/* Optional hook, called from vfh264_decode_au() after the queue is built and before it returns, when
 * cfg.scale_en is set (CTRL.scale_en is then set in every slice block).  It fills up to max direct
 * register writes (e.g. VFH264_REG_SCALER + 0x30/0x34/0x00/0x04) that the caller must perform, in
 * order, before starting the queue.  Returns the number of writes.  vfh264 does not interpret them. */
typedef int (*vfh264_direct_hook)(void *arg, const struct vfh264_picture *pic, struct vfh264_reg_write *w, int max);

struct vfh264_config {
	uint32_t work_phys;		/* decoder working area, physical, 4 KiB aligned */
	uint32_t work_size;
	void *queue_virt;		/* CPU pointer to work_phys: the queue (first 64 KiB) is written there */
	int max_slots;			/* cap on frame buffers (0 = vendor rule, see README) */
	int extra_fb;			/* vendor DT avc-extra-fb-num (0 = 3, the device value) */
	int scale_en;			/* set CTRL.scale_en and call hook */
	vfh264_direct_hook hook;
	void *hook_arg;
};

/* ---- internal state (public only so that callers can allocate it statically) ---- */

struct vfh264_sps {
	uint8_t valid, profile_idc, level_idc, chroma_format_idc;
	uint8_t scaling_present;	/* seq_scaling_matrix_present_flag */
	uint8_t list_present[8], use_default[8];
	uint8_t sl4[6][16], sl8[2][64];	/* raster order */
	uint8_t log2_max_frame_num, poc_type, log2_max_poc_lsb, delta_pic_order_always_zero;
	int32_t offset_for_non_ref_pic, offset_for_top_to_bottom_field;
	uint16_t num_ref_frames_in_poc_cycle;
	int32_t offset_for_ref_frame[256];
	uint8_t max_num_ref_frames, gaps_allowed;
	uint16_t width_mbs, height_map_units;
	uint8_t frame_mbs_only, mbaff, direct_8x8;
	uint16_t crop_l, crop_r, crop_t, crop_b;	/* pixels */
	uint8_t restriction, max_dec_frame_buffering, num_reorder_frames;
};

struct vfh264_pps {
	uint8_t valid, sps_id, entropy, bottom_field_pic_order;
	uint8_t l0_default, l1_default;	/* minus1 */
	uint8_t weighted_pred, weighted_bipred;
	int8_t pic_init_qp, chroma_qp_offset, second_chroma_qp_offset;
	uint8_t deblocking_control, constrained_intra, redundant_pic_cnt_present, transform_8x8;
	uint8_t scaling_present, list_present[8], use_default[8];
	uint8_t sl4[6][16], sl8[2][64];
};

struct vfh264_fs {			/* DPB frame store (frames only) */
	uint8_t is_reference, is_long_term, is_output, non_existing, mbaff, slot, type, error;
	uint32_t frame_num, decode_index;
	int32_t frame_num_wrap, long_term_frame_idx, pic_num, long_term_pic_num;
	int32_t poc, top_poc, bottom_poc;
};

struct vfh264 {
	struct vfh264_config cfg;
	struct vfh264_sps sps[32];
	struct vfh264_pps pps[256];
	int active_sps;
	/* layout */
	uint16_t width_mbs, height_mbs;
	uint8_t layout_valid, emit_setup, nslots;
	uint32_t queue_phys, neigh_phys, mbcol_phys, mbcol_per_frame, frame_bytes, y_bytes;
	uint32_t slot_y[VFH264_MAX_SLOTS], slot_c[VFH264_MAX_SLOTS];
	uint8_t slot_hold[VFH264_MAX_SLOTS], slot_outq[VFH264_MAX_SLOTS];
	uint8_t hwmap[VFH264_MAX_SLOTS], hw_used[VFH264_MAX_SLOTS];	/* 19-buffer mode only */
	uint8_t dpb_size;
	int dpb_num_ref;
	/* vendor output state [V viddec_h264_mbuffer.c] */
	int32_t v_poc_step, v_first_poc, v_second_poc, v_lpoc;
	uint8_t v_flag;
	/* DPB (frame stores in insertion order, JM style) */
	struct vfh264_fs dpb[VFH264_MAX_DPB + 1];
	int dpb_used;
	int max_long_term_frame_idx;	/* -1 = no long-term frame indices */
	/* output queue */
	struct vfh264_frame outq[VFH264_MAX_SLOTS + 2];
	int outq_head, outq_n;
	/* current picture */
	uint8_t cur_pending, cur_slot, cur_ref, cur_idr, cur_long_term, cur_mmco5, cur_mbaff, cur_type;
	uint8_t cur_lt_ref_flag, cur_adaptive;
	uint8_t cur_mmco_n;
	struct { uint8_t op; uint32_t a, b; } cur_mmco[40];
	int32_t cur_lt_idx;
	uint32_t cur_frame_num, decode_count;
	int32_t cur_poc, cur_top_poc, cur_bottom_poc;
	uint8_t cur_error;
	/* POC state */
	int32_t prev_poc_msb, prev_poc_lsb, prev_frame_num_offset;
	uint32_t prev_frame_num, prev_ref_frame_num;
	uint8_t prev_has_mmco5, prev_ref_has_mmco5, prev_ref_bottom_field;
	int32_t prev_ref_top_poc;
	/* vendor register state that survives slices (stale-value quirks, README) */
	uint8_t st_override, st_direct_spatial;
	uint32_t st_pwt1;
	uint32_t st_reflist[33];
	/* queue */
	uint32_t *q;
	uint32_t qn;
	uint8_t q_overflow;
};

size_t vfh264_ctx_size(void);
int vfh264_init(struct vfh264 *d, const struct vfh264_config *cfg);
int vfh264_decode_au(struct vfh264 *d, const uint8_t *au, size_t len, uint32_t au_phys, struct vfh264_picture *pic);
void vfh264_picture_done(struct vfh264 *d, int error);
void vfh264_flush(struct vfh264 *d);
int vfh264_get_output(struct vfh264 *d, struct vfh264_frame *f);
void vfh264_release(struct vfh264 *d, int slot);
const char *vfh264_strerror(int err);

/* Split an Annex-B byte stream into access units exactly like the vendor harness does: a new AU starts
 * at an AUD/SEI/SPS/PPS or at a slice with first_mb_in_slice == 0 after a slice; the zero byte of a
 * 4-byte start code belongs to the next AU.  Stores up to max start offsets; returns the AU count.
 * AU k spans [start[k], start[k+1]) (the last one ends at len). */
int vfh264_split_au(const uint8_t *buf, size_t len, uint32_t *start, int max);

#endif
