#!/usr/bin/env python3
"""test_epb.py - slice headers with emulation-prevention bytes (streams of mk_epb_streams.py).

The vendor counts every emulation-prevention byte (EPB) its slice-header parse skips as 8 bits:
VLD_BIT_OFFSET and VLD_BIT_LENGTH are raw bit counts (README, vendor behaviour 11).  Per stream:
1. the generator still makes the bytes the vendor values below were recorded from (SHA-256);
2. ffmpeg decodes the stream without a message (reference frame MD5s);
3. the stream runs through a host build of vfh264 (libvfh264.so, ctypes) with the vendor's packet
   addresses and display model (as in test_traces.py): every picture's queue must equal the vendor's
   (SHA-1 of the records, buffer addresses normalised by role) and each slice's VLD_BIT_OFFSET /
   VLD_BIT_LENGTH must equal the vendor's and the values computed here from the generator's
   bookkeeping (RBSP header bits + 8 per EPB in front of the byte that holds the last header bit);
4. hardware model: every slice is rebuilt from its header and the bits the two registers select
   (EPBs removed, the length in raw bits); ffmpeg must decode the rebuilt stream to the same frames.

The vendor values come from the original driver in the emulation harness (laptop only; DIR and OUT
absolute paths, ROOT the workspace):
	python3 mk_epb_streams.py DIR
	cd OUT && python3 ROOT/scratchpad/re-20261116/vfh264/harness/mk_traces2.py NAME DIR/NAME.264   (per stream)
	python3 test_epb.py --record OUT/traces/*.writes.csv      prints the VENDOR table for this file

usage: test_epb.py [-v] [--lib build/libvfh264.so] [--record TRACE.writes.csv ...]
"""
import argparse, ctypes, hashlib, json, os, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mk_epb_streams as G
from test_traces import Config, Picture, Frame, Norm, HERE, QUEUE_BYTES, WORK_PHYS, WORK_SIZE, load_trace, split_aus

PKT_PHYS = 0x03000000		# harness packet ring: 16 slots of 1 MiB (mk_traces2.py)

# recorded with --record from the vendor traces of the streams with these SHA-256 values:
# per picture (SHA-1 of the normalised queue, [(VLD_BIT_OFFSET, VLD_BIT_LENGTH) per slice])
VENDOR = {
	'epb_cavlc': ('9057bfed47601a0785e2c7fccc74b7faf5cd85395eee7641c5eee82993c1f9f8', [
		('3640eaefedce2c64', [(0x205, 0x984)]),
		('c4dbcd98ea2556f4', [(0x6f, 0x181)]),
		('32cd0442e8750834', [(0x92, 0x224)]),
		('0e5fd5e3708afff3', [(0x90, 0x1ab)]),
		('c507954924c67ba9', [(0x8f, 0x172)]),
		('6c241f5774678d1b', [(0x7f, 0x179), (0x293, 0xa0)]),
		('1ef15981079f2bbb', [(0x7e, 0x99a)]),
		('f14ae66b9b7d7867', [(0xa0, 0x8ec)]),
		('61398cdfdb54d08a', [(0x67, 0x9e5)]),
		('ccffb9ed2866d26b', [(0x57, 0x1af)]),
	]),
	'epb_cabac': ('4ef7cf7f29a65c76b1d384cc48c767bce1a67aba5cb631773ba6caa85eb9e818', [
		('ffea9675d7063e28', [(0x208, 0x2e0)]),
		('91c65422ba28b048', [(0x70, 0x180)]),
		('d828b84e37cc1d80', [(0x98, 0x1c8)]),
		('6f12f09cbbde637d', [(0x90, 0x180)]),
		('ff69d32cb873be5e', [(0x80, 0x160), (0x270, 0xb8)]),
		('85f4c532d0aaf27c', [(0x80, 0x2e0)]),
		('b45001e89030a848', [(0xa0, 0x2e0)]),
		('69a0447471747fa0', [(0x68, 0x2d8)]),
		('9705f1f3edef1eb1', [(0x58, 0x1e0)]),
	]),
}

def qhash(recs):
	return hashlib.sha1('\n'.join('%d %04x %x %s' % (op, reg, be, v if isinstance(v, str) else '%08x' % v)
				      for op, reg, be, v in recs).encode()).hexdigest()[:16]

def vld(recs):
	v = [x[3] for x in recs if x[1] in (0x2234, 0x2238)]
	return [(v[i], v[i + 1]) for i in range(0, len(v), 2)]

def packets(data):
	return [(PKT_PHYS + (k % 16) * 0x100000, o, n) for k, (o, n) in enumerate(split_aus(data))]

def run_lib(lib, data, npics):
	"""queues of the first npics pictures, vendor packet placement, one display request per packet"""
	qbuf = (ctypes.c_uint32 * (QUEUE_BYTES // 4))()
	ctx = ctypes.create_string_buffer(lib.vfh264_ctx_size() + 64)
	cfg = Config(WORK_PHYS, WORK_SIZE, ctypes.cast(qbuf, ctypes.c_void_p), 0, 0, 0, None, None)
	assert lib.vfh264_init(ctx, ctypes.byref(cfg)) == 0
	pic, fr, norm, out = Picture(), Frame(), Norm(), []
	for phys, off, size in packets(data)[:npics]:
		r = lib.vfh264_decode_au(ctx, data[off:off + size], size, phys, ctypes.byref(pic))
		if r:
			raise RuntimeError('picture %d: %s' % (len(out), lib.vfh264_strerror(r).decode()))
		recs = [((qbuf[2 * i + 1] >> 20) & 0xf, (qbuf[2 * i + 1] >> 4) & 0xffff, qbuf[2 * i + 1] & 0xf, qbuf[2 * i])
			for i in range(pic.records)]
		if not out:
			norm.learn(recs)
		out.append([norm(x) for x in recs])
		if lib.vfh264_get_output(ctx, ctypes.byref(fr)):
			lib.vfh264_release(ctx, fr.slot)
	return out

def expected(data, slices):
	"""(VLD_BIT_OFFSET, VLD_BIT_LENGTH) per slice from the generator's bookkeeping [V viddec_h264.c:1239-1284]"""
	pk = packets(data)
	res = []
	for s in slices:
		phys, au, size = [p for p in pk if p[1] <= s['sc']][-1]
		nxt = data.find(b'\x00\x00\x01', s['sc'] + 3)
		end = nxt if 0 <= nxt < au + size else au + size
		off = ((phys & 0xff) + s['sc'] - au + 4) * 8 + s['h_raw']
		pad = -off % 8 if s['cabac'] else 0
		trailing = 0 if s['cabac'] else s['tail'] + 8 * (end - (s['sc'] + 4 + s['plen']))
		res.append((off + pad, (end - s['sc'] - 4) * 8 - s['h_raw'] - trailing - pad))
	return res

def rebuild(data, slices, regs):
	"""hardware model: each slice = its header + the bits [VLD_BIT_OFFSET, + VLD_BIT_LENGTH) of the window
	(raw bits, EPBs removed by the decoder over the whole NAL)"""
	pk, out = packets(data), bytearray()
	pos = 0
	for s, (off, ln) in zip(slices, regs):
		phys, au, size = [p for p in pk if p[1] <= s['sc']][-1]
		base = ((phys & 0xff) + s['sc'] - au + 4) * 8
		raw = data[s['sc'] + 4:s['sc'] + 4 + s['plen']]
		rmap, rb, z = [], bytearray(), 0
		for x in raw:
			if z >= 2 and x == 3:
				rmap.append(None); z = 0
				continue
			rmap.append(len(rb)); rb.append(x)
			z = z + 1 if x == 0 else 0
		def rbsp_bit(bit):		# first RBSP bit at or after raw payload bit 'bit'
			i = max(bit, 0) // 8
			if i < len(rmap) and rmap[i] is not None:
				return rmap[i] * 8 + max(bit, 0) % 8
			while i < len(rmap) and rmap[i] is None:
				i += 1
			return rmap[i] * 8 if i < len(rmap) else len(rb) * 8
		bits = G.Bits((rb[i >> 3] >> (7 - (i & 7))) & 1 for i in range(len(rb) * 8))
		b = G.Bits(bits[:s['h_rbsp']])
		if s['cabac']:
			b.align(1); b += bits[rbsp_bit(off - base):rbsp_bit(off + ln - base)]; b.align(0)
		else:
			b += bits[rbsp_bit(off - base):rbsp_bit(off + ln - base)]; b.trailing()
		out += data[pos:s['sc'] + 4] + G.escape(b.tobytes())[0]
		pos = s['sc'] + 4 + s['plen']
	return bytes(out + data[pos:])

def ffmd5(path):
	r = subprocess.run(['ffmpeg', '-v', 'error', '-err_detect', '+explode', '-i', path, '-f', 'framemd5', '-pix_fmt', 'yuv420p', '-'],
			   capture_output=True, text=True)
	return [l.split(',')[-1].strip() for l in r.stdout.splitlines() if l[:1].isdigit()], r.stderr.strip()

def record(traces):
	print('VENDOR = {')
	for tr in traces:
		name = os.path.basename(tr)[:-len('.writes.csv')]
		meta = json.load(open(tr[:-len('.writes.csv')] + '.meta.json'))
		data, _ = G.make(name)
		if open(meta['stream'], 'rb').read() != data:
			sys.exit('%s: the trace was made from other bytes than mk_epb_streams.py makes now' % tr)
		if meta.get('fault') or [(p['phys'], p['offset'], p['size']) for p in meta['packets']] != packets(data):
			sys.exit('%s: fault or other packet placement than test_epb.py uses' % tr)
		vendor = load_trace(tr)
		norm = Norm(); norm.learn(vendor[0])
		print('\t%r: (%r, [' % (name, hashlib.sha256(data).hexdigest()))
		for recs in vendor:
			recs = [norm(x) for x in recs]
			print('\t\t(%r, [%s]),' % (qhash(recs), ', '.join('(0x%x, 0x%x)' % v for v in vld(recs))))
		print('\t]),')
	print('}')

def main():
	ap = argparse.ArgumentParser()
	ap.add_argument('-v', action='count', default=0)
	ap.add_argument('--lib', default=os.path.join(HERE, 'build', 'libvfh264.so'))
	ap.add_argument('--record', nargs='+', metavar='TRACE')
	a = ap.parse_args()
	if a.record:
		return record(a.record)
	lib = ctypes.CDLL(a.lib)
	lib.vfh264_ctx_size.restype = ctypes.c_size_t
	lib.vfh264_strerror.restype = ctypes.c_char_p
	lib.vfh264_decode_au.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_void_p]
	fails = 0
	with tempfile.TemporaryDirectory() as tmp:
		for name in G.STREAMS:
			data, slices = G.make(name)
			sha, vend = VENDOR[name]
			if hashlib.sha256(data).hexdigest() != sha:
				print('%-10s FAIL: mk_epb_streams.py makes other bytes than the vendor values were recorded from (--record)' % name)
				fails += 1
				continue
			path = os.path.join(tmp, name + '.264')
			open(path, 'wb').write(data)
			ref, msg = ffmd5(path)
			npics = len({s['pic'] for s in slices})
			if msg or len(ref) != npics:
				print('%-10s FAIL: ffmpeg decodes %d of %d pictures: %s' % (name, len(ref), npics, msg))
				fails += 1
				continue
			try:
				ours = run_lib(lib, data, len(vend))
			except RuntimeError as e:
				print('%-10s FAIL: %s' % (name, e))
				fails += 1
				continue
			sl = [s for s in slices if s['pic'] < len(vend)]
			ourv = [x for q in ours for x in vld(q)]
			vendv = [x for _, v in vend for x in v]
			if not len(ourv) == len(vendv) == len(sl):
				print('%-10s FAIL: %d slices in our queues, %d in the vendor\'s, %d in the stream' % (name, len(ourv), len(vendv), len(sl)))
				fails += 1
				continue
			model = expected(data, sl)
			same_q = sum(qhash(q) == h for q, (h, _) in zip(ours, vend))
			bad = [i for i in range(len(sl)) if not (ourv[i] == vendv[i] == model[i])]
			open(path, 'wb').write(rebuild(data, sl, ourv))
			md5, msg = ffmd5(path)
			hw_ok = sum(i < len(md5) and md5[i] == ref[i] for i in range(npics))
			ok = same_q == len(vend) and not bad and hw_ok == npics and not msg
			fails += not ok
			print('%-10s %2d/%-2d queues as the vendor  %2d/%-2d slice windows as the vendor and the model (%d with EPBs in the '
			      'header)  hardware model %2d/%-2d pictures%s' % (name, same_q, len(vend), len(sl) - len(bad), len(sl),
			      sum(s['epb_hdr'] > 0 for s in sl), hw_ok, npics, '' if ok else '  FAIL'))
			for i, s in enumerate(sl):
				if i in bad or a.v:
					print('    %s picture %d slice %d %s %-5s EPBs %d  header %3d bits RBSP, %3d raw   offset/length: ours %4x/%-4x '
					      'vendor %4x/%-4x model %4x/%-4x' % (' ' if i not in bad else '>', s['pic'], s['slice'], s['type'], s['case'],
					      s['epb_hdr'], s['h_rbsp'], s['h_raw'], *ourv[i], *vendv[i], *model[i]))
			if msg:
				print('    ffmpeg on the rebuilt stream: %s' % msg.splitlines()[0])
	print('%d stream(s) failed' % fails)
	return 1 if fails else 0

if __name__ == '__main__':
	sys.exit(main())
