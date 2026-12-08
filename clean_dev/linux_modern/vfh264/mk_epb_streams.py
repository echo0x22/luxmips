#!/usr/bin/env python3
"""mk_epb_streams.py - small H.264 streams with emulation-prevention bytes inside slice headers.

Input for test_epb.py.  The vendor parses the slice header on the escaped NAL bytes and counts each
emulation-prevention byte (EPB: the 03 of 00 00 03) its reader skips as 8 bits, so VLD_BIT_OFFSET and
VLD_BIT_LENGTH are raw bit counts (README, vendor behaviour 11).  Of the 27 x264 test streams only s21
has such slices (pictures 24 and 25, past the part the vendor trace covers); every slice of these
streams has its EPBs where its case says:

	none	no EPB in the header (controls)
	one	one EPB inside the header
	two	two EPBs inside the header
	last7	an EPB right before the byte that holds the last header bit, header ending on the byte
		boundary (earlier EPBs allowed)
	last6	the same with the header ending one bit before the boundary (CAVLC: the first slice-data
		bit shares the byte; CABAC: one cabac_alignment_one_bit)

An EPB cannot follow the byte that holds the last header bit: that needs 9 or more zero bits at the
end of the header, and every header vfh264 accepts ends with slice_qp_delta,
disable_deblocking_filter_idc or slice_beta_offset_div2, a code with at most 6 trailing zero bits.

Every bit is written here (no encoder), so the bytes are the same on every machine; test_epb.py holds
the vendor's values for exactly these bytes.  176x144, one reference frame, 16-bit frame_num and
pic_order_cnt_lsb, QP 38.  I pictures: Intra16x16 DC prediction, one DC coefficient per macroblock;
P pictures: P_Skip and P_L0_16x16 with motion vector differences, no residual (CAVLC), P_Skip and the
same Intra16x16 macroblocks (CABAC).  The zero runs come from fields chosen per picture (found by
search, checked after escaping): idr_pic_id, pic_parameter_set_id (PPS 255: eight trailing zeros),
delta_pic_order_cnt_bottom (>= 0, so the frame POC stays the top POC), first_mb_in_slice, non-reference
P pictures (one marking bit less) and PPSs without deblocking fields (slice_qp_delta is the last
header field).

usage: mk_epb_streams.py OUTDIR     writes NAME.264 and NAME.json (per slice: start code offset,
                                    header bits RBSP and raw, EPBs) for each stream
"""
import json, os, sys

W_MBS, H_MBS = 11, 9
NMB = W_MBS * H_MBS
QP = 38

class Bits(list):
	def u(self, n, v): self.extend((v >> i) & 1 for i in range(n - 1, -1, -1))
	def ue(self, v):
		n = (v + 1).bit_length()
		self.u(n - 1, 0); self.u(n, v + 1)
	def se(self, v): self.ue(2 * v - 1 if v > 0 else -2 * v)
	def align(self, bit):
		while len(self) % 8: self.append(bit)
	def trailing(self):
		self.append(1); self.align(0)
	def tobytes(self):
		assert len(self) % 8 == 0
		return bytes(int(''.join(map(str, self[i:i + 8])), 2) for i in range(0, len(self), 8))

def escape(rbsp):
	"""[S 7.4.1] an 03 after two zero bytes in front of a byte <= 3; returns the NAL payload and, per
	inserted 03, the index of the RBSP byte it precedes"""
	out, at, z = bytearray(), [], 0
	for i, x in enumerate(rbsp):
		if z >= 2 and x <= 3:
			out.append(3); at.append(i); z = 0
		out.append(x)
		z = z + 1 if x == 0 else 0
	return bytes(out), at

def header_epbs(h, at):
	"""EPBs the vendor's reader skips while parsing an h-bit header [V viddec_h264_vlc.c GetBits /
	GetVLCSymbol]: those in front of the byte holding the last header bit"""
	return [r for r in at if r <= (h - 1) // 8]

# ------------------------------------------------------------------------------------------------
# CABAC encoder [S 9.3.4.2]: tables [S 9.3.3.2.1], context init (m, n) [S 9.3.1.1] of the contexts used

RANGE_LPS = (
	(128, 176, 208, 240), (128, 167, 197, 227), (128, 158, 187, 216), (123, 150, 178, 205), (116, 142, 169, 195),
	(111, 135, 160, 185), (105, 128, 152, 175), (100, 122, 144, 166), (95, 116, 137, 158), (90, 110, 130, 150),
	(85, 104, 123, 142), (81, 99, 117, 135), (77, 94, 111, 128), (73, 89, 105, 122), (69, 85, 100, 116),
	(66, 80, 95, 110), (62, 76, 90, 104), (59, 72, 86, 99), (56, 69, 81, 94), (53, 65, 77, 89), (51, 62, 73, 85),
	(48, 59, 69, 80), (46, 56, 66, 76), (43, 53, 63, 72), (41, 50, 59, 69), (39, 48, 56, 65), (37, 45, 54, 62),
	(35, 43, 51, 59), (33, 41, 48, 56), (32, 39, 46, 53), (30, 37, 43, 50), (29, 35, 41, 48), (27, 33, 39, 45),
	(26, 31, 37, 43), (24, 30, 35, 41), (23, 28, 33, 39), (22, 27, 32, 37), (21, 26, 30, 35), (20, 24, 29, 33),
	(19, 23, 27, 31), (18, 22, 26, 30), (17, 21, 25, 28), (16, 20, 23, 27), (15, 19, 22, 25), (14, 18, 21, 24),
	(14, 17, 20, 23), (13, 16, 19, 22), (12, 15, 18, 21), (12, 14, 17, 20), (11, 14, 16, 19), (11, 13, 15, 18),
	(10, 12, 15, 17), (10, 12, 14, 16), (9, 11, 13, 15), (9, 11, 12, 14), (8, 10, 12, 14), (8, 9, 11, 13),
	(7, 9, 11, 12), (7, 9, 10, 12), (7, 8, 10, 11), (6, 8, 9, 11), (6, 7, 9, 10), (6, 7, 8, 9), (2, 2, 2, 2))
TRANS_LPS = (0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12, 13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22,
	     23, 24, 24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33, 33, 33, 34, 34, 35, 35, 35, 36, 36,
	     36, 37, 37, 37, 38, 38, 63)
# mb_type 3-10 (I slices), mb_skip_flag 11-13 and mb_type 14/17-20 (P slices), mb_qp_delta 60,
# intra_chroma_pred_mode 64, coded_block_flag 85-88, significant/last_significant_coeff_flag 105/166,
# coeff_abs_level_minus1 228/232 (ctxBlockCat 0); I slices, then P slices per cabac_init_idc
INIT_I = {3: (20, -15), 4: (2, 54), 5: (3, 74), 6: (-28, 127), 7: (-23, 104), 9: (-1, 54), 10: (7, 51), 60: (0, 41),
	  64: (-9, 83), 85: (-17, 123), 86: (-12, 115), 87: (-16, 122), 88: (-11, 115), 105: (-7, 93), 166: (24, 0),
	  228: (-6, 42), 232: (0, 58)}
INIT_P = ({11: (23, 33), 12: (23, 2), 13: (21, 0), 14: (1, 9), 17: (5, 57), 18: (-13, 78), 19: (-11, 65), 20: (1, 62),
	   60: (0, 41), 64: (-9, 83), 85: (-7, 92), 86: (-5, 89), 87: (-7, 96), 88: (-13, 108), 105: (-2, 85), 166: (11, 28),
	   228: (-2, 44), 232: (-2, 59)},
	  {11: (22, 25), 12: (34, 0), 13: (16, 0), 14: (-2, 9), 17: (2, 65), 18: (-6, 71), 19: (-13, 79), 20: (5, 52),
	   60: (0, 41), 64: (-9, 83), 85: (0, 80), 86: (-5, 89), 87: (-7, 94), 88: (-4, 92), 105: (-13, 103), 166: (4, 45),
	   228: (-15, 71), 232: (-11, 77)},
	  {11: (29, 16), 12: (25, 0), 13: (14, 0), 14: (-10, 51), 17: (26, 16), 18: (-4, 85), 19: (-24, 102), 20: (5, 57),
	   60: (0, 41), 64: (-9, 83), 85: (11, 80), 86: (5, 76), 87: (2, 84), 88: (5, 78), 105: (-4, 86), 166: (4, 39),
	   228: (-22, 82), 232: (-14, 85)})

class Cabac:
	def __init__(self, init):
		self.st = {}
		for c, (m, n) in init.items():
			pre = min(max(((m * QP) >> 4) + n, 1), 126)
			self.st[c] = [63 - pre, 0] if pre <= 63 else [pre - 64, 1]
		self.low, self.range, self.first, self.out, self.bits = 0, 510, True, 0, []
	def put(self, b):
		if self.first:
			self.first = False
		else:
			self.bits.append(b)
		self.bits += [1 - b] * self.out
		self.out = 0
	def renorm(self):
		while self.range < 256:
			if self.low < 256:
				self.put(0)
			elif self.low >= 512:
				self.low -= 512; self.put(1)
			else:
				self.low -= 256; self.out += 1
			self.range <<= 1; self.low <<= 1
	def decision(self, ctx, b):
		s = self.st[ctx]
		lps = RANGE_LPS[s[0]][(self.range >> 6) & 3]
		self.range -= lps
		if b != s[1]:
			self.low += self.range; self.range = lps
			if s[0] == 0:
				s[1] = 1 - s[1]
			s[0] = TRANS_LPS[s[0]]
		else:
			s[0] = min(s[0] + 1, 62)
		self.renorm()
	def bypass(self, b):
		self.low = (self.low << 1) + (self.range if b else 0)
		if self.low >= 1024:
			self.put(1); self.low -= 1024
		elif self.low < 512:
			self.put(0)
		else:
			self.low -= 512; self.out += 1
	def terminate(self, b):
		self.range -= 2
		if b:				# flush; the last bit written is the rbsp_stop_one_bit
			self.low += self.range
			self.range = 2; self.renorm()
			self.put((self.low >> 9) & 1)
			self.bits += [(self.low >> 8) & 1, 1]
		else:
			self.renorm()

# ------------------------------------------------------------------------------------------------
# macroblocks

def rng(seed):
	x = seed
	while True:
		x = (x * 1103515245 + 12345) & 0x7fffffff
		yield x >> 16

def i_levels(seed):			# Intra16x16 DC coefficient per macroblock (|level| <= 13)
	r = rng(seed)
	return [next(r) % 27 - 13 for _ in range(NMB)]

def p_mbs(seed):			# None = P_Skip, else the motion vector difference (full-pel) of a P_L0_16x16
	r = rng(seed)
	out = []
	for _ in range(NMB):
		v = next(r)
		out.append(None if v % 5 else ((v >> 3) % 9 * 4 - 16, (v >> 7) % 5 * 4 - 8))
	return out

def p_intra(seed):			# None = P_Skip, else the DC coefficient of an Intra16x16 macroblock
	r = rng(seed)
	out = []
	for _ in range(NMB):
		v = next(r)
		out.append(None if v % 4 else (v >> 4) % 27 - 13)
	return out

def cavlc_i(b, levels):
	for L in levels:
		b.ue(3); b.ue(0); b.se(0)	# I_16x16_2_0_0 (DC prediction, no AC, no chroma), chroma DC, mb_qp_delta
		# Intra16x16DCLevel with nC 0 (the neighbouring 4x4 blocks hold no coefficients) [S 9.2]
		if not L:
			b.u(1, 1)			# coeff_token TotalCoeff 0
		elif abs(L) == 1:
			b.u(2, 1); b.u(1, int(L < 0)); b.u(1, 1)	# TotalCoeff 1 TrailingOnes 1, sign, total_zeros 0
		else:
			b.u(6, 5)			# TotalCoeff 1 TrailingOnes 0
			c = (2 * L - 2 if L > 0 else -2 * L - 1) - 2	# levelCode, first level after < 3 trailing ones
			if c < 14:
				b.u(c + 1, 1)		# level_prefix, suffixLength 0
			else:
				b.u(15, 1); b.u(4, c - 14)
			b.u(1, 1)			# total_zeros 0

def cavlc_p(b, mbs):
	run = 0
	for m in mbs:
		if m is None:
			run += 1
			continue
		b.ue(run); run = 0
		b.ue(0); b.se(m[0]); b.se(m[1]); b.ue(0)	# P_L0_16x16, mvd_l0, coded_block_pattern 0
	if run:
		b.ue(run)

def cabac_slice(typ, idc, first, mbs):
	"""I slices: mbs = DC level per macroblock; P slices: None = P_Skip, else the DC level.  Every coded
	macroblock is I_16x16_2_0_0, as in cavlc_i()"""
	e = Cabac(INIT_I if typ == 'I' else INIT_P[idc])
	coded, cbf = {}, {}
	for k, L in enumerate(mbs):
		mb = first + k
		a = mb % W_MBS > 0 and mb - 1 >= first		# neighbours inside the slice
		t = mb >= W_MBS and mb - W_MBS >= first
		coded[mb] = L is not None
		if typ == 'P':
			e.decision(11 + (a and coded[mb - 1]) + (t and coded[mb - W_MBS]), int(L is None))	# mb_skip_flag
			if L is None:
				e.terminate(int(k == len(mbs) - 1))
				continue
			e.decision(14, 1)		# mb_type prefix: intra; suffix 1, terminate 0, 0, 0, 1, 0
			e.decision(17, 1); e.terminate(0); e.decision(18, 0); e.decision(19, 0); e.decision(20, 1); e.decision(20, 0)
		else:
			e.decision(3 + a + t, 1)	# mb_type 1, terminate 0, 0, 0, 1, 0 (neighbours are not I_NxN)
			e.terminate(0); e.decision(6, 0); e.decision(7, 0); e.decision(9, 1); e.decision(10, 0)
		e.decision(64, 0)			# intra_chroma_pred_mode 0
		e.decision(60, 0)			# mb_qp_delta 0
		# coded_block_flag of Intra16x16DCLevel: a missing neighbour counts 1, a P_Skip neighbour 0
		ca = (cbf[mb - 1] if coded[mb - 1] else 0) if a else 1
		cb = (cbf[mb - W_MBS] if coded[mb - W_MBS] else 0) if t else 1
		cbf[mb] = int(L != 0)
		e.decision(85 + ca + 2 * cb, cbf[mb])
		if L:
			e.decision(105, 1); e.decision(166, 1)	# the coefficient at scan position 0 is the last one
			v = abs(L) - 1
			for i in range(v + 1):		# coeff_abs_level_minus1, truncated unary (v < 14)
				e.decision(228 if i == 0 else 232, int(i < v))
			e.bypass(int(L < 0))
		e.terminate(int(k == len(mbs) - 1))	# end_of_slice_flag
	return e.bits

# ------------------------------------------------------------------------------------------------
# parameter sets, slices

def sps(profile):
	b = Bits()
	b.u(8, profile); b.u(8, 0xc0 if profile == 66 else 0x40); b.u(8, 30)
	b.ue(0)					# seq_parameter_set_id
	b.ue(16 - 4); b.ue(0); b.ue(16 - 4)	# 16-bit frame_num, POC type 0, 16-bit pic_order_cnt_lsb
	b.ue(1); b.u(1, 0)			# max_num_ref_frames, gaps_in_frame_num_value_allowed_flag
	b.ue(W_MBS - 1); b.ue(H_MBS - 1)
	b.u(1, 1); b.u(1, 1); b.u(1, 0); b.u(1, 0)	# frame_mbs_only, direct_8x8_inference, cropping, VUI
	b.trailing()
	return b.tobytes()

# pps_id: (deblocking_filter_control_present_flag, bottom_field_pic_order_in_frame_present_flag)
PPS = {0: (1, 1), 1: (0, 1), 2: (0, 0), 255: (1, 1)}

def pps(pid, cabac):
	b = Bits()
	b.ue(pid); b.ue(0)
	b.u(1, cabac); b.u(1, PPS[pid][1])
	b.ue(0); b.ue(0); b.ue(0)		# slice groups, num_ref_idx_l0/l1_default_active_minus1
	b.u(1, 0); b.u(2, 0)			# no weighted prediction
	b.se(QP - 26); b.se(0); b.se(0)		# pic_init_qp_minus26, pic_init_qs_minus26, chroma_qp_index_offset
	b.u(1, PPS[pid][0]); b.u(1, 0); b.u(1, 0)
	b.trailing()
	return b.tobytes()

class Pic:
	def __init__(self, typ, slices, idr=False, ref=True, idr_pic_id=0, delta_bottom=0, cabac_init_idc=0):
		self.typ, self.slices, self.idr, self.ref = typ, slices, idr, ref	# slices: (first_mb, pps_id, case)
		self.idr_pic_id, self.delta_bottom, self.cabac_init_idc = idr_pic_id, delta_bottom, cabac_init_idc
		self.frame_num = self.poc_lsb = self.seed = 0

def header(b, pic, first, pid, cabac):
	dbk, bot = PPS[pid]
	b.ue(first)
	b.ue(5 if pic.typ == 'P' else 7)	# slice_type
	b.ue(pid)
	b.u(16, pic.frame_num)
	if pic.idr:
		b.ue(pic.idr_pic_id)
	b.u(16, pic.poc_lsb)
	if bot:
		b.se(pic.delta_bottom)
	if pic.typ == 'P':
		b.u(1, 0); b.u(1, 0)		# num_ref_idx_active_override_flag, ref_pic_list_modification_flag_l0
	if pic.idr:
		b.u(1, 0); b.u(1, 0)		# no_output_of_prior_pics_flag, long_term_reference_flag
	elif pic.ref:
		b.u(1, 0)			# adaptive_ref_pic_marking_mode_flag
	if cabac and pic.typ == 'P':
		b.ue(pic.cabac_init_idc)
	b.se(0)					# slice_qp_delta
	if dbk:
		b.ue(1)				# disable_deblocking_filter_idc 1

def slice_rbsp(pic, j, cabac):
	first, pid, _ = pic.slices[j]
	last = pic.slices[j + 1][0] if j + 1 < len(pic.slices) else NMB
	b = Bits()
	header(b, pic, first, pid, cabac)
	h = len(b)
	if cabac:
		b.align(1)			# cabac_alignment_one_bit
		b += cabac_slice(pic.typ, pic.cabac_init_idc, first, (i_levels if pic.typ == 'I' else p_intra)(pic.seed)[first:last])
		b.align(0)
	else:
		if pic.typ == 'I':
			cavlc_i(b, i_levels(pic.seed)[first:last])
		else:
			cavlc_p(b, p_mbs(pic.seed)[first:last])
		b.trailing()
	return b, h

# the streams: field values found by search (2^k deltas: k + 1 trailing zeros in the se(v) code)
STREAMS = {
	'epb_cavlc': (0, [
		Pic('I', [(0, 0, 'one')], idr=True, idr_pic_id=63),
		Pic('P', [(0, 255, 'one')]),
		Pic('P', [(0, 1, 'two')], delta_bottom=1 << 21),
		Pic('P', [(0, 1, 'last7')], delta_bottom=1 << 20),
		Pic('P', [(0, 1, 'last6')], ref=False, delta_bottom=1 << 20),
		Pic('P', [(0, 0, 'none'), (63, 0, 'one')], delta_bottom=1 << 19),
		Pic('I', [(0, 1, 'two')], idr=True, idr_pic_id=2047),
		Pic('I', [(0, 1, 'last7')], idr=True, idr_pic_id=7, delta_bottom=1 << 20),
		Pic('I', [(0, 2, 'last6')], idr=True, idr_pic_id=15),
		Pic('P', [(0, 0, 'none')]),
		Pic('P', [(0, 0, 'none')]),		# the vendor starts a picture when the next one begins
	]),
	'epb_cabac': (1, [
		Pic('I', [(0, 0, 'one')], idr=True, idr_pic_id=63),
		Pic('P', [(0, 255, 'one')]),
		Pic('P', [(0, 1, 'two')], delta_bottom=1 << 20),
		Pic('P', [(0, 1, 'last7')], ref=False, delta_bottom=1 << 20),
		Pic('P', [(0, 1, 'none'), (63, 1, 'one')], delta_bottom=1 << 17, cabac_init_idc=1),
		Pic('I', [(0, 1, 'two')], idr=True, idr_pic_id=2047),
		Pic('I', [(0, 1, 'last7')], idr=True, idr_pic_id=7, delta_bottom=1 << 20),
		Pic('I', [(0, 2, 'last6')], idr=True, idr_pic_id=15),
		Pic('P', [(0, 0, 'none')]),
		Pic('P', [(0, 0, 'none')]),
	]),
}

def check_case(case, h, at):
	cnt, last = header_epbs(h, at), (h - 1) // 8
	return {'none': not cnt, 'one': len(cnt) == 1 and cnt[0] < last, 'two': len(cnt) == 2 and cnt[1] < last,
		'last7': bool(cnt) and cnt[-1] == last and h % 8 == 0,
		'last6': bool(cnt) and cnt[-1] == last and h % 8 == 7}[case]

def make(name):
	"""returns (stream bytes, slices): per slice its picture, case, offset of its 00 00 01 (sc), payload
	length, header bits h_rbsp and h_raw (vendor count), EPB positions, stop bit + alignment bits (tail)"""
	cabac, pics = STREAMS[name]
	out = bytearray()
	def put(ref_idc, typ, rbsp):
		payload, at = escape(rbsp)
		pos = len(out) + 1
		out.extend(b'\x00\x00\x00\x01' + bytes([ref_idc << 5 | typ]) + payload)
		return pos, at, len(payload)
	put(3, 7, sps(77 if cabac else 66))
	for pid in sorted(PPS):
		put(3, 8, pps(pid, cabac))
	slices = []
	frame_num = poc = 0
	for k, pic in enumerate(pics):
		if pic.idr:
			frame_num = poc = 0
		pic.frame_num, pic.poc_lsb, pic.seed = frame_num, poc, 100 * cabac + k
		assert len({s[1] for s in pic.slices}) == 1		# [S 7.4.3] one PPS per picture
		for j in range(len(pic.slices)):
			b, h = slice_rbsp(pic, j, cabac)
			sc, at, plen = put(3 if pic.idr else 2 if pic.ref else 0, 5 if pic.idr else 1, b.tobytes())
			case = pic.slices[j][2]
			if not check_case(case, h, at):
				raise AssertionError('%s picture %d slice %d: EPBs %s do not make case %s (header %d bits)' % (name, k, j, at, case, h))
			n = len(header_epbs(h, at))
			slices.append(dict(pic=k, slice=j, type=pic.typ, case=case, cabac=cabac, sc=sc, plen=plen, h_rbsp=h,
					   h_raw=h + 8 * n, epb_hdr=n, epb=at, tail=b[::-1].index(1) + 1))
		frame_num += pic.ref
		poc += 2
	return bytes(out), slices

def main():
	if len(sys.argv) != 2:
		sys.exit(__doc__[__doc__.index('usage:'):].rstrip())
	os.makedirs(sys.argv[1], exist_ok=True)
	for name in STREAMS:
		data, slices = make(name)
		open(os.path.join(sys.argv[1], name + '.264'), 'wb').write(data)
		json.dump(slices, open(os.path.join(sys.argv[1], name + '.json'), 'w'), indent=1)
		print('%s: %d bytes, %d slices, %d with EPBs in the header' % (name, len(data), len(slices), sum(s['epb_hdr'] > 0 for s in slices)))
	return 0

if __name__ == '__main__':
	sys.exit(main())
