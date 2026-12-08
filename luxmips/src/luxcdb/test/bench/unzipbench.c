/* SPDX-License-Identifier: GPL-2.0-only */
/* unzipbench: zlib inflate + CRC-32 of every entry of a zip (central directory walk, one entry at a
 * time, nothing kept per entry), output discarded: the CPU part of extracting a ContentDB package.
 *   unzipbench FILE.zip      markers qm0 (start) .. qm7 (end) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <zlib.h>

#define MARK(n) __attribute__((noinline)) void qm##n(void) { __asm__ volatile("" ::: "memory"); }
MARK(0) MARK(7)

static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int main(int argc, char **argv)
{
	static uint8_t in[65536], out[65536];
	uint8_t eocd[22], cd[46], lh[30];
	FILE *f = fopen(argv[1], "rb");
	long size, cdoff, pos;
	unsigned n, i, bad = 0;
	uint64_t total = 0;

	if (!f)
		return 1;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	for (pos = size - 22; pos >= 0 && pos > size - 22 - 65536; pos--) {	/* end of central directory */
		fseek(f, pos, SEEK_SET);
		if (fread(eocd, 1, 22, f) == 22 && le32(eocd) == 0x06054b50)
			break;
	}
	n = le16(eocd + 10);
	cdoff = le32(eocd + 16);
	qm0();
	for (i = 0; i < n; i++) {
		uint32_t method, csize, usize, crc, lho, nl, xl, cl, got_crc;
		long next;
		z_stream z;

		fseek(f, cdoff, SEEK_SET);
		if (fread(cd, 1, 46, f) != 46 || le32(cd) != 0x02014b50)
			return 2;
		method = le16(cd + 10); crc = le32(cd + 16); csize = le32(cd + 20); usize = le32(cd + 24);
		nl = le16(cd + 28); xl = le16(cd + 30); cl = le16(cd + 32); lho = le32(cd + 42);
		next = cdoff + 46 + nl + xl + cl;
		fseek(f, lho, SEEK_SET);
		if (fread(lh, 1, 30, f) != 30 || le32(lh) != 0x04034b50)
			return 3;
		fseek(f, lho + 30 + le16(lh + 26) + le16(lh + 28), SEEK_SET);
		got_crc = crc32(0, NULL, 0);
		if (method == 0) {
			while (csize) {
				size_t k = fread(in, 1, csize < sizeof(in) ? csize : sizeof(in), f);
				if (!k)
					return 4;
				got_crc = crc32(got_crc, in, k);
				csize -= k;
			}
		} else if (method == 8) {
			int r = Z_OK;

			memset(&z, 0, sizeof(z));
			inflateInit2(&z, -15);
			while (r != Z_STREAM_END) {
				if (!z.avail_in) {
					size_t k = fread(in, 1, csize < sizeof(in) ? csize : sizeof(in), f);
					if (!k)
						break;
					csize -= k;
					z.next_in = in;
					z.avail_in = k;
				}
				z.next_out = out;
				z.avail_out = sizeof(out);
				r = inflate(&z, Z_NO_FLUSH);
				if (r != Z_OK && r != Z_STREAM_END)
					break;
				got_crc = crc32(got_crc, out, sizeof(out) - z.avail_out);
			}
			inflateEnd(&z);
		} else {
			bad++;
		}
		bad += got_crc != crc;
		total += usize;
		cdoff = next;
	}
	qm7();
	printf("entries %u unpacked %llu bad %u\n", n, (unsigned long long)total, bad);
	return bad != 0;
}
