#!/usr/bin/env python3
"""test_output.py - host checks of what the trace comparison cannot see.

1. Output order: every test stream runs through a host build of vfh264 (libvfh264.so, ctypes; no
   hardware, frames released as soon as they are output) and the access units of the output frames,
   in output order, must equal ffprobe's frame pkt_pos sequence (= ffmpeg's display order).
2. Untile + crop + MD5 of vfh264-test: the first frames ffmpeg decodes are put into tile mode 1 the
   way the decoder writes them (H264_DECODER.md 7.2) and `vfh264-test-host --tiled` must print the
   same MD5 as the stream's reference .framemd5.

usage: test_output.py [STREAM.264 ...]   (default: scratchpad/re-20261116/vfh264/streams/*.264)
"""
import ctypes, glob, os, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_traces import Config, Picture, Frame, HERE, ROOT, QUEUE_BYTES, WORK_PHYS, WORK_SIZE

STREAMS = os.path.join(ROOT, 'scratchpad/re-20261116/vfh264/streams')
NFRAMES_MD5 = 3

def run_lib(lib, data):
	starts = (ctypes.c_uint32 * (len(data) // 4 + 1))()
	n = lib.vfh264_split_au(data, len(data), starts, len(starts))
	qbuf = (ctypes.c_uint32 * (QUEUE_BYTES // 4))()
	ctx = ctypes.create_string_buffer(lib.vfh264_ctx_size() + 64)
	cfg = Config(WORK_PHYS, WORK_SIZE, ctypes.cast(qbuf, ctypes.c_void_p), 0, 0, 0, None, None)
	assert lib.vfh264_init(ctx, ctypes.byref(cfg)) == 0
	pic, fr = Picture(), Frame()
	au_of_pic, out = [], []
	def drain():
		while lib.vfh264_get_output(ctx, ctypes.byref(fr)):
			out.append((fr.decode_index, fr.poc, fr.width, fr.height, fr.crop_x, fr.crop_y, fr.crop_w, fr.crop_h))
			lib.vfh264_release(ctx, fr.slot)
	for k in range(n):
		s = starts[k]; e = starts[k + 1] if k + 1 < n else len(data)
		r = lib.vfh264_decode_au(ctx, data[s:e], e - s, 0x05800000, ctypes.byref(pic))
		if r == -7: continue
		if r: return au_of_pic, out, 'AU %d: %s' % (k, lib.vfh264_strerror(r).decode())
		au_of_pic.append(s)
		lib.vfh264_picture_done(ctx, 0)
		drain()
	lib.vfh264_flush(ctx)
	drain()
	return au_of_pic, out, None

def swz(dy): return (dy & ~3) | ((dy & 1) << 1) | ((dy & 2) >> 1)

def tile(plane, w, rows, wmb):
	"""raster plane (w bytes per row, rows rows) -> tile mode 1 buffer"""
	tiles_y = (rows + 31) // 32
	buf = bytearray(wmb * 512 * tiles_y)
	for y in range(rows):
		base = wmb * 512 * (y >> 5) + swz(y & 31) * 16
		row = plane[y * w:(y + 1) * w]
		for tx in range(wmb):
			buf[base + tx * 512:base + tx * 512 + 16] = row[tx * 16:tx * 16 + 16]
	return buf

def md5_check(path, out, host, tmp):
	ref = [l.split(',')[-1].strip() for l in open(path[:-4] + '.framemd5') if not l.startswith('#')]
	_, _, W, H, cx, cy, cw, ch = out[0]
	n = min(NFRAMES_MD5, len(ref))
	raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', path, '-frames:v', str(n), '-f', 'rawvideo', '-pix_fmt', 'yuv420p', '-'],
			     capture_output=True, check=True).stdout
	fsz = cw * ch + 2 * ((cw + 1) // 2) * ((ch + 1) // 2)
	bad = 0
	for j in range(n):
		f = raw[j * fsz:(j + 1) * fsz]
		cw2, ch2 = (cw + 1) // 2, (ch + 1) // 2
		Y = bytearray(W * H); C = bytearray(W * (H // 2))
		for y in range(ch): Y[(cy + y) * W + cx:(cy + y) * W + cx + cw] = f[y * cw:(y + 1) * cw]
		u = f[cw * ch:cw * ch + cw2 * ch2]; v = f[cw * ch + cw2 * ch2:]
		for y in range(ch2):
			row = bytearray(2 * cw2); row[0::2] = u[y * cw2:(y + 1) * cw2]; row[1::2] = v[y * cw2:(y + 1) * cw2]
			o = (cy // 2 + y) * W + cx; C[o:o + 2 * cw2] = row
		open(tmp + '/y.bin', 'wb').write(tile(Y, W, H, W // 16)); open(tmp + '/c.bin', 'wb').write(tile(C, W, H // 2, W // 16))
		res = subprocess.run([host, '--tiled', tmp + '/y.bin', tmp + '/c.bin', str(W), str(H), str(cx), str(cy), str(cw), str(ch)],
				     capture_output=True, text=True, check=True).stdout.split(',')[-1].strip()
		bad += res != ref[j]
	return n - bad, n

def main():
	lib = ctypes.CDLL(os.path.join(HERE, 'build', 'libvfh264.so'))
	lib.vfh264_ctx_size.restype = ctypes.c_size_t
	lib.vfh264_strerror.restype = ctypes.c_char_p
	lib.vfh264_decode_au.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_void_p]
	lib.vfh264_split_au.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
	host = os.path.join(HERE, 'build', 'vfh264-test-host')
	paths = sys.argv[1:] or sorted(glob.glob(os.path.join(STREAMS, 's*.264')))
	fails = 0
	with tempfile.TemporaryDirectory() as tmp:
		for p in paths:
			data = open(p, 'rb').read()
			au_of_pic, out, err = run_lib(lib, data)
			ours = [au_of_pic[o[0]] for o in out]
			ff = [int(l.split(',')[0]) for l in subprocess.run(['ffprobe', '-v', 'error', '-show_frames', '-show_entries',
				'frame=pkt_pos', '-of', 'csv=p=0', p], capture_output=True, text=True).stdout.splitlines() if l[:1].isdigit()]
			order_ok = ours == ff and not err
			first = next((i for i in range(min(len(ours), len(ff))) if ours[i] != ff[i]), None)
			m_ok, m_n = md5_check(p, out, host, tmp) if out else (0, 0)
			ok = order_ok and m_ok == m_n
			fails += not ok
			print('%-28s output order %s (%d/%d frames)%s   untile+md5 %d/%d' % (os.path.basename(p)[:-4], 'ok' if order_ok else 'DIFFERS',
				len(ours), len(ff), (' first difference at %d' % first if first is not None else '') + (' ' + err if err else ''), m_ok, m_n))
	print('%d stream(s) failed' % fails)
	return 1 if fails else 0

if __name__ == '__main__':
	sys.exit(main())
