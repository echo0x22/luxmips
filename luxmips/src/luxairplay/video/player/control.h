/* SPDX-License-Identifier: GPL-2.0-only */
/* Sidecar-only extension of the normal luxplay file loop. Commands and clock
 * samples travel through inherited private pipes, never over the network. */
static int64_t clip_duration_ms(void)
{
	uint64_t moov, size, trak, ts, mdia, ms, box, bs;
	if (find_box(0, mp.file_size, "moov", &moov, &size)) return -1;
	for (uint64_t pos = moov; !find_box(pos, moov + size, "trak", &trak, &ts); pos = trak + ts) {
		uint8_t h[32];
		if (find_box(trak, trak + ts, "mdia", &mdia, &ms) ||
		    find_box(mdia, mdia + ms, "hdlr", &box, &bs) || bs < 12 ||
		    pread(mp.fd, h, 12, box) != 12 || memcmp(h + 8, "vide", 4) ||
		    find_box(mdia, mdia + ms, "mdhd", &box, &bs) || bs < 20)
			continue;
		size_t len = bs < sizeof(h) ? (size_t)bs : sizeof(h);
		if (pread(mp.fd, h, len, box) != (ssize_t)len || h[0] > 1 ||
		    (h[0] && len < 32)) continue;
		uint32_t scale = be32(h + (h[0] ? 20 : 12));
		uint64_t ticks = h[0] ? be64(h + 24) : be32(h + 16);
		if (scale && ticks && ticks <= (uint64_t)scale * 12 * 3600)
			return (int64_t)(ticks * 1000 / scale);
	}
	return -1;
}

static int track_within_limits(const struct track *t, uint32_t max_sample)
{
	for (uint32_t i = 0; i < t->n; i++) {
		const struct sample *s = t->s + i;
		int64_t limit = (int64_t)t->timescale * 12 * 3600;
		if (s->size > max_sample || s->dts > limit || s->cts < -(int64_t)t->timescale ||
		    s->cts > limit) return 0;
	}
	return 1;
}

static void air_control(int paused, int *toggle, int64_t *absolute)
{
	static char line[96];
	static size_t used;
	char c;
	/* One command per iteration so ordered rate/seek changes reach the player. */
	while (1) {
		ssize_t n = read(STDIN_FILENO, &c, 1);
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
		if (n != 1 || used >= sizeof(line) - 1) { quit = 1; return; }
		if (c != '\n') { line[used++] = c; continue; }
		line[used] = 0;
		used = 0;
		if (!strcmp(line, "rate 0")) *toggle = !paused;
		else if (!strcmp(line, "rate 1")) *toggle = paused;
		else if (!strncmp(line, "seek ", 5)) *absolute = strtoll(line + 5, NULL, 10);
		return;
	}
}
