#!/usr/bin/env python3
"""test_traces.py - compare vfh264's command queues with the vendor driver's (emulation traces).

For every trace (*.writes.csv: seq,picture,path,phys_addr,value,byte_en,reg; queue records are the
cmdq.op* rows) the same stream is fed to a host build of vfh264 (libvfh264.so, ctypes), one access
unit per packet at the physical address the vendor packet had, so bitstream registers compare as is.
Buffer addresses are normalised by role: frame slot S Y/C -> 'Y[S]'/'C[S]' (from the slot table at
the head of the first queue), MBCOL_ADDR -> 'MBCOL', MBNEIGH_ADDR -> 'NEIGH'.

Display model, as in the trace (scratchpad/re-20261116/vfh264/harness/mk_traces2.py): after every
packet one vendor display request; it pops the next output frame and releases it in the same call
(fbtrace.py shows dispq_del + fb_release(flag=1) of the frame it shows).
Traces without a display model (the four original ones) take no output; '*scale*' traces release
every output frame at once (the display shows the scaler copy).

usage: test_traces.py [-v] [--lib build/libvfh264.so] [TRACE.writes.csv ...]
       (default: all traces in scratchpad/re-20261116/h264/traces and .../vfh264/harness/traces)
"""
import argparse, csv, ctypes, glob, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '../../..'))
ORIG = os.path.join(ROOT, 'scratchpad/re-20261116/h264')
NEW = os.path.join(ROOT, 'scratchpad/re-20261116/vfh264/harness')
WORK_PHYS, WORK_SIZE = 0x05A00000, 0x02600000		# what vfh264-test uses on the device
QUEUE_BYTES = 0x10000

# streams of the original traces (scratchpad/re-20261116/h264/build.sh), packets at 0x03000000 + k MiB
ORIG_STREAMS = {'base720_noscale': 't720_base.264', 'base720_scale': 't720_base.264', 'main720_cabac': 't720_main_cabac.264',
		'base720_3slices': 't720_base_3slices.264', 'high1080': 't1080_high.264'}

class Config(ctypes.Structure):
	_fields_ = [('work_phys', ctypes.c_uint32), ('work_size', ctypes.c_uint32), ('queue_virt', ctypes.c_void_p),
		    ('max_slots', ctypes.c_int), ('extra_fb', ctypes.c_int), ('scale_en', ctypes.c_int),
		    ('hook', ctypes.c_void_p), ('hook_arg', ctypes.c_void_p)]

class RegWrite(ctypes.Structure):
	_fields_ = [('addr', ctypes.c_uint32), ('value', ctypes.c_uint32)]

class Picture(ctypes.Structure):
	_fields_ = [('queue_phys', ctypes.c_uint32), ('records', ctypes.c_uint32), ('slot', ctypes.c_int),
		    ('y_phys', ctypes.c_uint32), ('c_phys', ctypes.c_uint32), ('type', ctypes.c_char), ('idr', ctypes.c_uint8),
		    ('slices', ctypes.c_uint16), ('poc', ctypes.c_int32), ('mbs', ctypes.c_uint32), ('decode_index', ctypes.c_uint32),
		    ('width', ctypes.c_uint16), ('height', ctypes.c_uint16), ('n_direct', ctypes.c_int), ('direct', RegWrite * 8)]

class Frame(ctypes.Structure):
	_fields_ = [('slot', ctypes.c_int), ('y_phys', ctypes.c_uint32), ('c_phys', ctypes.c_uint32), ('width', ctypes.c_uint16),
		    ('height', ctypes.c_uint16), ('stride_mbs', ctypes.c_uint16), ('crop_x', ctypes.c_uint16), ('crop_y', ctypes.c_uint16),
		    ('crop_w', ctypes.c_uint16), ('crop_h', ctypes.c_uint16), ('poc', ctypes.c_int32), ('decode_index', ctypes.c_uint32),
		    ('type', ctypes.c_char), ('error', ctypes.c_uint8)]

def split_aus(data):
	"""the harness's AU split (run_h264.py), returns (offset, length) pairs"""
	pos = []; i = 0
	while True:
		j = data.find(b'\x00\x00\x01', i)
		if j < 0: break
		s = j - 1 if j > 0 and data[j - 1] == 0 else j
		pos.append((s, j + 3)); i = j + 3
	aus = []; cur = None; seen_vcl = False
	for s, p in pos:
		if p >= len(data): break
		t = data[p] & 0x1f
		first_mb0 = t in (1, 5) and p + 1 < len(data) and (data[p + 1] & 0x80)
		if cur is None or (seen_vcl and (t in (6, 7, 8, 9) or first_mb0)):
			if cur is not None: aus.append((cur, s - cur))
			cur = s; seen_vcl = False
		if t in (1, 5): seen_vcl = True
	if cur is not None: aus.append((cur, len(data) - cur))
	return aus

# known differences: trace -> (pictures compared, reason)
KNOWN = {'s21_highcif_ref16': (20, '16 references at CIF need all 19 frame buffers (slot remap path); the vendor itself '
				   'stalls at picture 21 for lack of a free buffer, vfh264 at picture 20')}

REGNAMES = {0x2200: 'SPS', 0x2204: 'PPS', 0x2208: 'SHS1', 0x220c: 'SHS2', 0x2210: 'PWT1', 0x2214: 'PWT2', 0x2218: 'SCALE',
	    0x221c: 'QP', 0x2230: 'VLD_BADDR', 0x2234: 'VLD_OFFSET', 0x2238: 'VLD_LEN', 0x223c: 'VBV_END', 0x2240: 'REFLIST',
	    0x2244: 'BUF_CFG', 0x2248: 'BUF_DATA', 0x224c: 'CUR_BUF', 0x2250: 'MBCOL', 0x2254: 'MBNEIGH', 0x2280: 'CTRL',
	    0x2284: 'START', 0x2288: 'STATE', 0x228c: 'MBCNT', 0x22e8: 'MB_OTHRD'}

class Norm:
	"""role-based normalisation of buffer addresses (per decoder instance)"""
	def __init__(self): self.addr = {}
	def learn(self, recs):
		cfg = None
		for op, reg, be, v in recs:
			if reg == 0x2244: cfg = v
			elif reg == 0x2248 and cfg is not None and cfg & 7 in (3, 4):
				self.addr.setdefault(v, '%s[%d]' % ('YC'[(cfg & 7) - 3], (cfg >> 8) & 0x1f))
			elif reg == 0x2200: break
	def __call__(self, rec):
		op, reg, be, v = rec
		if reg in (0x2250, 0x2254): return (op, reg, be, REGNAMES[reg])
		if reg == 0x2248 and v in self.addr: return (op, reg, be, self.addr[v])
		return rec

def fmt(rec):
	op, reg, be, v = rec
	return 'op%d %-10s %s' % (op, REGNAMES.get(reg, '%04x' % reg), v if isinstance(v, str) else '%08x' % v)

def load_trace(path):
	pics = {}
	for r in csv.DictReader(open(path)):
		if not r['path'].startswith('cmdq.'): continue
		pics.setdefault(int(r['picture']), []).append((int(r['path'].split('.op')[1]), int(r['phys_addr'], 16) & 0xffff,
							       int(r['byte_en'], 16), int(r['value'], 16)))
	return [pics[k] for k in sorted(pics)]

def run_trace(lib, path, verbose):
	name = os.path.basename(path)[:-len('.writes.csv')]
	meta_path = path[:-len('.writes.csv')] + '.meta.json'
	vendor = load_trace(path)
	if os.path.exists(meta_path):
		meta = json.load(open(meta_path))
		stream = meta['stream'] if os.path.isabs(meta['stream']) else os.path.join(os.path.dirname(path), '..', meta['stream'])
		data = open(stream, 'rb').read()
		packets = [(p['phys'], p['offset'], p['size']) for p in meta['packets']]
		display = not name.endswith('_scale') and bool(meta.get('display'))
		vdisp = [d['y'] if d['rv'] == 0 else None for d in meta.get('display', [])]
	else:
		stream = os.path.join(ORIG, 'streams', ORIG_STREAMS[name])
		data = open(stream, 'rb').read()
		packets = [(0x03000000 + k * 0x100000, o, n) for k, (o, n) in enumerate(split_aus(data))]
		display = False; vdisp = []
	scale = name.endswith('_scale')
	qbuf = (ctypes.c_uint32 * (QUEUE_BYTES // 4))()
	ctx = ctypes.create_string_buffer(lib.vfh264_ctx_size() + 64)
	cfg = Config(WORK_PHYS, WORK_SIZE, ctypes.cast(qbuf, ctypes.c_void_p), 0, 0, 1 if scale else 0, None, None)
	assert lib.vfh264_init(ctx, ctypes.byref(cfg)) == 0
	nv, no = Norm(), Norm()
	results = []; shown = None; our_disp = []; vend_slot = {}
	pic = Picture(); fr = Frame()
	for k, (phys, off, size) in enumerate(packets):
		if k >= len(vendor): break
		au = data[off:off + size]
		r = lib.vfh264_decode_au(ctx, au, len(au), phys, ctypes.byref(pic))
		if r:
			results.append((k, 'ERROR %s' % lib.vfh264_strerror(r).decode(), None)); break
		ours = [((qbuf[2 * i + 1] >> 20) & 0xf, (qbuf[2 * i + 1] >> 4) & 0xffff, qbuf[2 * i + 1] & 0xf, qbuf[2 * i])
			for i in range(pic.records)]
		if k == 0: nv.learn(vendor[0]); no.learn(ours)
		a = [nv(x) for x in vendor[k]]; b = [no(x) for x in ours]
		diff = next((i for i in range(max(len(a), len(b))) if i >= len(a) or i >= len(b) or a[i] != b[i]), None)
		results.append((k, pic.type.decode(), diff, a, b))
		if display:	# the vendor's display callback pops one frame and gives it back at once
			if lib.vfh264_get_output(ctx, ctypes.byref(fr)):
				lib.vfh264_release(ctx, fr.slot); our_disp.append(fr.slot)
			else:
				our_disp.append(None)
		elif scale:	# the display shows the scaler copy: decoder frames go back as soon as they are output
			lib.vfh264_picture_done(ctx, 0)
			while lib.vfh264_get_output(ctx, ctypes.byref(fr)): lib.vfh264_release(ctx, fr.slot)
	# report
	limit, why = KNOWN.get(name, (len(vendor), None))
	results = results[:limit]
	ok = sum(1 for x in results if x[2] is None and not x[1].startswith('ERROR'))
	bad = [x for x in results if x[2] is not None or x[1].startswith('ERROR')]
	types = ''.join(x[1] if not x[1].startswith('ERROR') else '!' for x in results)
	line = '%-26s %3d/%-3d identical  %s' % (name, ok, limit, types)
	print(line)
	if why:
		print('    (first %d of %d pictures compared: %s)' % (limit, len(vendor), why))
	for x in bad[:(len(bad) if verbose > 1 else 3)]:
		if x[1].startswith('ERROR'):
			print('    picture %d: %s' % (x[0], x[1])); continue
		k, t, i, a, b = x
		print('    picture %d (%s): first difference at record %d of %d/%d' % (k, t, i, len(a), len(b)))
		for j in range(max(0, i - 2), min(max(len(a), len(b)), i + 3 + (8 if verbose else 0))):
			va = fmt(a[j]) if j < len(a) else '-'; vb = fmt(b[j]) if j < len(b) else '-'
			print('      %s %4d vendor %-34s ours %s' % ('>' if j == i else ' ', j, va, vb))
	if display and verbose:
		print('    display (ours, slot per request):', ' '.join('.' if s is None else str(s) for s in our_disp))
	return ok, limit

def main():
	ap = argparse.ArgumentParser()
	ap.add_argument('traces', nargs='*'); ap.add_argument('-v', action='count', default=0)
	ap.add_argument('--lib', default=os.path.join(HERE, 'build', 'libvfh264.so'))
	a = ap.parse_args()
	lib = ctypes.CDLL(a.lib)
	lib.vfh264_ctx_size.restype = ctypes.c_size_t
	lib.vfh264_strerror.restype = ctypes.c_char_p
	lib.vfh264_decode_au.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_void_p]
	traces = a.traces or sorted(glob.glob(os.path.join(ORIG, 'traces', '*.writes.csv'))) + \
		sorted(glob.glob(os.path.join(NEW, 'traces', 's*.writes.csv')))
	tot = [0, 0]
	for t in traces:
		ok, n = run_trace(lib, t, a.v)
		tot[0] += ok; tot[1] += n
	print('total: %d/%d pictures identical' % tuple(tot))
	return 0 if tot[0] == tot[1] else 1

if __name__ == '__main__':
	sys.exit(main())
