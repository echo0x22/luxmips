/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsound_wav: a 48 kHz S16 stereo WAV through the projector's sound stage (../../luxsound.h,
 * the same integer code), to render and compare candidate settings on the laptop.
 *
 *   luxsound_wav IN.wav OUT.wav [key=value ...]
 *
 * Keys: those of /etc/luxaud.conf (dsp, bass, bass_hz, level, level_target, level_boost,
 * level_cut, eq1_hz .. eq4_q, treble_hz, treble_db, limit; see luxsound_conf), from the defaults,
 * and conf=FILE (read like luxaud reads /etc/luxaud.conf, before the keys that follow it),
 * start=DB (the gain the levelling starts from), chunk=FRAMES (per call, default 1152),
 * volume=FILE (luxvol's state file for the amplifier's ceiling; default none),
 * pass=1 (copy, for instruction counts), stats=1 (how hard the peak limiter worked; one frame
 * per call). dsp=0 gives luxaud's dsp=0 sound: the soft knee only.
 * OUT may be /dev/null. Prints the level and gain it ended with. */
#include <math.h>
#include "../../luxsound.h"

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

int main(int argc, char **argv)
{
	struct luxsound_cfg c;
	struct luxsound s;
	int dsp = 1, chunk = 1152, pass = 0, start = 0, stats = 0;
	double lsum = 0;
	size_t l1 = 0, l3 = 0;
	uint8_t h[12], ck[8], fmt[16] = { 0 }, hdr[44];
	uint32_t size = 0;
	int16_t *pcm;
	size_t frames;
	FILE *in, *out;

	if (argc < 3) {
		fprintf(stderr, "usage: luxsound_wav IN.wav OUT.wav [key=value ...]\n");
		return 2;
	}
	luxsound_defaults(&c);
	c.volume = NULL;
	for (int i = 3; i < argc; i++) {
		char k[32], v[32];

		if (!strncmp(argv[i], "conf=", 5)) {
			dsp = luxsound_conf(&c, argv[i] + 5, "LUXSOUND_WAV");
			continue;
		}
		if (!strncmp(argv[i], "volume=", 7)) {
			c.volume = argv[i] + 7;
			continue;
		}
		if (sscanf(argv[i], "%31[a-z0-9_]=%31[-+.0-9]", k, v) != 2) {
			fprintf(stderr, "luxsound_wav: bad setting %s\n", argv[i]);
			return 2;
		}
		if (!strcmp(k, "chunk"))
			chunk = atoi(v) > 0 ? atoi(v) : 1152;
		else if (!strcmp(k, "pass"))
			pass = atoi(v);
		else if (!strcmp(k, "stats"))
			stats = atoi(v);
		else if (!strcmp(k, "start"))
			start = atoi(v);
		else
			luxsound_key(&c, &dsp, k, v);
	}
	c.start_q8 = start * 256;
	if (!(in = fopen(argv[1], "rb")) || fread(h, 1, 12, in) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
		fprintf(stderr, "luxsound_wav: %s is not a WAV file\n", argv[1]);
		return 1;
	}
	for (;;) {
		if (fread(ck, 1, 8, in) != 8) {
			fprintf(stderr, "luxsound_wav: no data chunk\n");
			return 1;
		}
		size = le32(ck + 4);
		if (!memcmp(ck, "data", 4))
			break;
		if (!memcmp(ck, "fmt ", 4) && size >= 16) {
			if (fread(fmt, 1, 16, in) != 16)
				return 1;
			size -= 16;
		}
		fseek(in, (long)(size + (size & 1)), SEEK_CUR);
	}
	if ((le16(fmt) != 1 && le16(fmt) != 0xfffe) || le16(fmt + 2) != 2 || le32(fmt + 4) != 48000 || le16(fmt + 14) != 16) {
		fprintf(stderr, "luxsound_wav: want 48 kHz 16-bit stereo PCM\n");
		return 1;
	}
	frames = size / 4;
	if (!(pcm = malloc(frames * 4 + 4)) || (frames = fread(pcm, 4, frames, in)) == 0)
		return 1;
	fclose(in);
	luxsound_init(&s, &c);
	if (stats)
		chunk = 1;
	for (size_t off = 0; off < frames && !pass; off += (size_t)chunk) {
		int n = frames - off < (size_t)chunk ? (int)(frames - off) : chunk;

		if (dsp) {
			luxsound_process(&s, pcm + off * 2, n);
			if (stats) {
				double d = 20 * log10(s.lg / 268435456.0);

				lsum += d;
				l1 += d < -1;
				l3 += d < -3;
			}
		} else
			for (int i = 0; i < 2 * n; i++)
				pcm[off * 2 + (size_t)i] = luxsound_knee(pcm[off * 2 + (size_t)i]);
	}
	memcpy(hdr, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x80\xbb\0\0\0\xee\x02\0\x04\0\x10\0data", 40);
	put32(hdr + 4, (uint32_t)(36 + frames * 4));
	put32(hdr + 40, (uint32_t)(frames * 4));
	if (!(out = fopen(argv[2], "wb")) || fwrite(hdr, 1, 44, out) != 44 || fwrite(pcm, 4, frames, out) != frames || fclose(out)) {
		fprintf(stderr, "luxsound_wav: cannot write %s\n", argv[2]);
		return 1;
	}
	fprintf(stderr, "luxsound_wav: %zu frames, dsp %d, bass %d, eq", frames, dsp, s.cfg.bass);
	for (int i = 0; i < LUXSOUND_NEQ; i++)
		if (s.cfg.eq_hz[i])
			fprintf(stderr, " %d Hz %+.1f dB Q %.1f,", s.cfg.eq_hz[i], s.cfg.eq_db[i] / 10.0, s.cfg.eq_q[i] / 10.0);
	fprintf(stderr, " treble %d Hz %+.1f dB, limit %d, night %d, level %d: level %.2f dB, gain %+.2f dB\n",
		s.cfg.treble_hz, s.cfg.treble_db / 10.0, s.cfg.limit, s.cfg.night, s.cfg.level, s.level_q8 / 256.0, s.gain_q8 / 256.0);
	if (stats && frames)
		fprintf(stderr, "luxsound_wav: peak limiter: mean %.2f dB, under -1 dB %.1f %% of the time, under -3 dB %.1f %%\n",
			lsum / (double)frames, 100.0 * (double)l1 / (double)frames, 100.0 * (double)l3 / (double)frames);
	free(pcm);
	return 0;
}
