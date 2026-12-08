# SPDX-License-Identifier: GPL-2.0-only
# zipstats.py URL... : entry count, stored/deflated split and unpacked size of remote zips, read with HTTP
# range requests (central directory only)
import io, sys, time, urllib.request, zipfile

class RangeFile(io.RawIOBase):
    def __init__(self, url):
        self.url, self.pos = url, 0
        req = urllib.request.Request(url, method='HEAD', headers={'User-Agent': 'luxanti-study'})
        self.size = int(urllib.request.urlopen(req, timeout=30).headers['Content-Length'])
    def seekable(self): return True
    def readable(self): return True
    def tell(self): return self.pos
    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else self.pos + off if whence == 1 else self.size + off
        return self.pos
    def readinto(self, b):
        n = min(len(b), self.size - self.pos)
        if n <= 0: return 0
        for attempt in range(4):
            try:
                req = urllib.request.Request(self.url, headers={'User-Agent': 'luxanti-study', 'Range': 'bytes=%d-%d' % (self.pos, self.pos + n - 1)})
                data = urllib.request.urlopen(req, timeout=30).read()
                break
            except Exception:
                time.sleep(2)
        else:
            raise IOError('range read failed')
        b[:len(data)] = data
        self.pos += len(data)
        return len(data)

for url in sys.argv[1:]:
    f = io.BufferedReader(RangeFile(url), buffer_size=1 << 20)
    z = zipfile.ZipFile(f)
    infos = z.infolist()
    files = [i for i in infos if not i.is_dir()]
    stored = sum(1 for i in files if i.compress_type == zipfile.ZIP_STORED)
    other = {i.compress_type for i in files} - {zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED}
    usize = sum(i.file_size for i in files); csize = sum(i.compress_size for i in files)
    defl_u = sum(i.file_size for i in files if i.compress_type == zipfile.ZIP_DEFLATED)
    names = sum(len(i.filename.encode()) for i in infos)
    big = max(files, key=lambda i: i.file_size)
    print('%s: zip %.1f MB, entries %d (files %d, stored %d), unpacked %.1f MB (deflated part %.1f MB), names %d KB, '
          'largest %s %.1f MB, other methods %s' % (url.rsplit('/', 1)[-1], f.raw.size / 1e6, len(infos), len(files), stored,
          usize / 1e6, defl_u / 1e6, names // 1024, big.filename[-40:], big.file_size / 1e6, other or '-'), flush=True)
