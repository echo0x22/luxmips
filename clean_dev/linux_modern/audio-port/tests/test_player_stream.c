/* SPDX-License-Identifier: GPL-2.0-only */
/* vf-play against a simulated snd-vf320 on a virtual clock: WAV and raw input over a pipe,
 * short reads that split frames, producer stalls and catch-up bursts, the tail unit, a preloaded
 * file, a stop request and a failing write. The ring plays 48 frames per virtual millisecond;
 * time passes only while vf-play waits in read() or poll(). Each case prints a digest of the PCM
 * the card accepted and of the call trace, so two builds can be compared line by line. */
#define main vf_player_main
#include "../src/vf_play.c"
#undef main
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <sys/wait.h>

enum { CONTROL = 701, PCM = 702 };
enum { SETUP, PREPARED, RUNNING, XRUN, DRAINING };

/* ---- the simulated card ------------------------------------------------ */

static struct {
	int state;
	unsigned fill;			/* frames queued in the 1024-frame ring */
	unsigned rest;			/* thousandths of a frame already played */
	uint64_t now_us;
	unsigned fail_write;		/* the n-th WRITEI fails with EIO; 0: never */
	int tty;			/* /dev/ttyS1: 0 must not be opened, 1 a pty, -1 missing */
	int tty_fd;
	char tty_path[64];
} card;

/* What a case leaves for the parent (shared memory). */
struct result {
	int rc, switch_on;
	unsigned frames, writes, epipe, prepares, drains, drops;
	size_t pcm_bytes, trace_len, tty_len;
	char trace[1 << 16];
	uint8_t tty[256];		/* what vf-play sent the companion */
	uint8_t pcm[8 << 20];
};
static struct result *res;

static void trace(const char *fmt, ...)
{
	va_list ap;
	size_t room = sizeof(res->trace) - res->trace_len;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(res->trace + res->trace_len, room, fmt, ap);
	va_end(ap);
	assert(n >= 0 && (size_t)n < room);
	res->trace_len += (size_t)n;
}

static void advance(uint64_t us)
{
	card.now_us += us;
	if (card.state != RUNNING) {
		card.rest = 0;
		return;
	}
	card.rest += (unsigned)(us * 48);
	if (card.rest / 1000 >= card.fill) {
		card.fill = 0;
		card.rest = 0;
		card.state = XRUN;
		trace("u%llu ", (unsigned long long)card.now_us / 1000);
		return;
	}
	card.fill -= card.rest / 1000;
	card.rest %= 1000;
}

static int card_write(struct snd_xferi *x)
{
	unsigned n = 1024 - card.fill;

	if (card.fail_write && ++res->writes == card.fail_write) {
		errno = EIO;
		return -1;
	}
	if (card.state == XRUN) {
		res->epipe++;
		trace("E ");
		errno = EPIPE;
		return -1;
	}
	assert(card.state == PREPARED || card.state == RUNNING);
	assert(!(x->frames & 7));
	if (n > x->frames)
		n = (unsigned)x->frames;
	n &= ~7u;
	trace("w%lu/%u ", (unsigned long)x->frames, n);
	if (!n) {
		errno = EAGAIN;
		return -1;
	}
	assert(res->pcm_bytes + n * 4 <= sizeof(res->pcm));
	memcpy(res->pcm + res->pcm_bytes, x->buf, n * 4);
	res->pcm_bytes += n * 4;
	res->frames += n;
	card.fill += n;
	if (card.state == PREPARED && card.fill >= 512)
		card.state = RUNNING;
	x->result = n;
	return 0;
}

int __real_ioctl(int fd, unsigned long cmd, void *arg);
int __wrap_ioctl(int fd, unsigned long cmd, ...)
{
	va_list ap;
	void *arg;

	va_start(ap, cmd);
	arg = va_arg(ap, void *);
	va_end(ap);
	if (fd == CONTROL) {
		struct snd_ctl_elem_value *e = arg;

		assert(cmd == SNDRV_CTL_IOCTL_ELEM_WRITE);
		trace("c[%s]=%ld ", (const char *)e->id.name, e->value.integer.value[0]);
		if (!strcmp((const char *)e->id.name, "PCM Playback Switch"))
			res->switch_on = (int)e->value.integer.value[0];
		return 0;
	}
	if (fd != PCM)
		return __real_ioctl(fd, cmd, arg);
	switch (cmd) {
	case SNDRV_PCM_IOCTL_HW_PARAMS:
	case SNDRV_PCM_IOCTL_SW_PARAMS:
		trace("h ");
		card.state = SETUP;
		return 0;
	case SNDRV_PCM_IOCTL_PREPARE:
		trace("p ");
		res->prepares++;
		card.state = PREPARED;
		card.fill = 0;
		return 0;
	case SNDRV_PCM_IOCTL_WRITEI_FRAMES:
		return card_write(arg);
	case SNDRV_PCM_IOCTL_DRAIN:	/* O_NONBLOCK: starts draining, returns at once */
		trace("d ");
		res->drains++;
		card.state = DRAINING;
		errno = EAGAIN;
		return -1;
	case SNDRV_PCM_IOCTL_DROP:
		trace("x ");
		res->drops++;
		card.state = SETUP;
		return 0;
	}
	assert(!"unexpected PCM ioctl");
	return -1;
}

int __real_poll(struct pollfd *p, nfds_t n, int timeout);
int __wrap_poll(struct pollfd *p, nfds_t n, int timeout)
{
	uint64_t waited = 0;

	if (n != 1 || p->fd != PCM)
		return __real_poll(p, n, timeout);
	trace("q ");
	while (card.state == RUNNING && 1024 - card.fill < 256 && waited < (uint64_t)timeout * 1000) {
		advance(100);
		waited += 100;
	}
	p->revents = POLLOUT;
	return 1;
}

/* ---- the producer: chunks arrive on stdin at scripted times --------------- */

static struct {
	const uint8_t *data;
	size_t size, pos;
	const uint64_t *at;		/* arrival time of each chunk, us */
	const size_t *end;		/* byte offset where each chunk ends */
	unsigned chunks;
	size_t stop_at;			/* raise SIGTERM once this many bytes were read; 0: never */
} input;

static size_t arrived(void)
{
	unsigned i = 0;

	while (i < input.chunks && input.at[i] <= card.now_us)
		i++;
	return i ? input.end[i - 1] : 0;
}

ssize_t __real_read(int fd, void *p, size_t n);
ssize_t __wrap_read(int fd, void *p, size_t n)
{
	size_t avail;

	if (fd != 0 || !input.data)
		return __real_read(fd, p, n);
	trace("r%zu ", n);
	if (input.pos == input.size)
		return 0;	/* the producer closed the pipe */
	avail = arrived() - input.pos;
	if (!avail) {	/* block until the next chunk */
		unsigned i = 0;

		while (input.end[i] <= input.pos)
			i++;
		advance(input.at[i] - card.now_us);
		avail = arrived() - input.pos;
	}
	if (n > avail)
		n = avail;
	memcpy(p, input.data + input.pos, n);
	input.pos += n;
	if (input.stop_at && input.pos >= input.stop_at) {
		input.stop_at = 0;
		raise(SIGTERM);
	}
	return (ssize_t)n;
}

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
	if (!strcmp(path, "/dev/snd/controlC0"))
		return CONTROL;
	if (!strcmp(path, "/dev/snd/pcmC0D0p"))
		return PCM;
	if (!strcmp(path, "/dev/ttyS1")) {
		assert(card.tty);
		trace("t ");
		if (card.tty < 0) {
			errno = ENOENT;
			return -1;
		}
		card.tty_fd = __real_open(card.tty_path, flags);
		return card.tty_fd;
	}
	return __real_open(path, flags);
}

ssize_t __real_write(int fd, const void *p, size_t n);
ssize_t __wrap_write(int fd, const void *p, size_t n)
{
	if (card.tty_fd > 0 && fd == card.tty_fd && n == 10) {
		const uint8_t *frame = p;

		trace("k%02x=%u ", frame[5], frame[7]);
	}
	return __real_write(fd, p, n);
}

int __real_close(int fd);
int __wrap_close(int fd)
{
	return fd == CONTROL || fd == PCM ? 0 : __real_close(fd);
}

int __wrap_mlockall(int flags) { (void)flags; return 0; }
int __wrap_sched_setscheduler(pid_t pid, int policy, const struct sched_param *p)
{
	(void)pid; (void)policy; (void)p;
	return 0;
}

/* ---- test material --------------------------------------------------------- */

static uint32_t seed = 1;
static int16_t noise(void)
{
	seed = seed * 1103515245u + 12345u;
	return (int16_t)((int)(seed >> 16 & 0x7fff) - 0x4000);
}

static size_t put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); return 4; }
static size_t put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); return 2; }

/* A WAV header; data_size 0 = streaming. With extra set: an 18-byte fmt and an odd LIST chunk. */
static size_t wav_header(uint8_t *h, unsigned rate, unsigned channels, uint32_t data_size, int extra)
{
	size_t n = 0;

	memcpy(h, "RIFF", 4); n += 4;
	n += put32(h + n, data_size ? data_size + 36 : 0);
	memcpy(h + n, "WAVEfmt ", 8); n += 8;
	n += put32(h + n, extra ? 18 : 16);
	n += put16(h + n, 1);
	n += put16(h + n, channels);
	n += put32(h + n, rate);
	n += put32(h + n, rate * channels * 2);
	n += put16(h + n, channels * 2);
	n += put16(h + n, 16);
	if (extra) {
		n += put16(h + n, 0);
		memcpy(h + n, "LIST", 4); n += 4;
		n += put32(h + n, 5);
		memcpy(h + n, "abcde\0", 6); n += 6;	/* odd size: one pad byte */
	}
	memcpy(h + n, "data", 4); n += 4;
	n += put32(h + n, data_size);
	return n;
}

struct material {
	uint8_t bytes[1 << 21];
	size_t size, header;
	uint64_t at[4096];
	size_t end[4096];
	unsigned chunks;
};

/* Audio of the given length after a header (wav: 1, raw: 0). */
static void make(struct material *m, unsigned rate, unsigned channels, unsigned ms, int wav, uint32_t data_size, int extra)
{
	size_t frames = (size_t)rate * ms / 1000, i;

	seed = rate * 7 + channels;
	m->header = wav ? wav_header(m->bytes, rate, channels, data_size, extra) : 0;
	m->size = m->header;
	for (i = 0; i < frames * channels; i++)
		m->size += put16(m->bytes + m->size, (uint16_t)noise());
	assert(m->size <= sizeof(m->bytes));
}

/* Chunks of the given byte size, paced at the stream's byte rate, the header with the first.
 * A stall delays every chunk due during it to its end (burst: they all arrive at once) or
 * shifts the rest of the stream (no burst). */
static void pace(struct material *m, unsigned rate, unsigned channels, size_t chunk,
		 unsigned stall_after_ms, unsigned stall_ms, int burst)
{
	size_t pos = m->header;
	double bytes_per_us = rate * channels * 2 / 1e6;

	m->chunks = 0;
	while (pos < m->size) {
		uint64_t at = (uint64_t)((pos - m->header) / bytes_per_us);

		pos = pos + chunk < m->size ? pos + chunk : m->size;
		if (stall_ms && at >= stall_after_ms * 1000ull) {
			if (!burst)
				at += stall_ms * 1000ull;
			else if (at < (stall_after_ms + stall_ms) * 1000ull)
				at = (stall_after_ms + stall_ms) * 1000ull;
		}
		assert(m->chunks < 4096);
		m->at[m->chunks] = at;
		m->end[m->chunks++] = pos;
	}
}

/* ---- running a case ---------------------------------------------------------- */

static uint64_t fnv(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint64_t h = 1469598103934665603ull;

	while (n--)
		h = (h ^ *b++) * 1099511628211ull;
	return h;
}

static FILE *stderr_copy;

/* One vf-play run in a child: without a path m arrives through the scripted pipe, else the
 * file is played. stop_at, fail_write: see input and card; tty: see card.tty; option: one
 * vf-play option or NULL. */
static void run_with(const char *name, const struct material *m, const char *path, size_t stop_at,
		     unsigned fail_write, const char *xruns_env, int tty, const char *option)
{
	char *args[4] = { "vf-play" };
	int argc = 1;
	pid_t pid;
	int status;

	memset(res, 0, offsetof(struct result, pcm));
	fflush(stdout);
	rewind(stderr_copy);
	assert(!ftruncate(fileno(stderr_copy), 0));
	pid = fork();
	assert(pid >= 0);
	if (!pid) {
		int p[2], master = -1;

		if (option)
			args[argc++] = (char *)option;
		args[argc++] = (char *)(path ? path : "-");
		assert(!pipe(p) && dup2(p[0], 0) == 0);
		assert(dup2(fileno(stderr_copy), 2) == 2);
		if (xruns_env)
			setenv("VF_PLAY_XRUNS", xruns_env, 1);
		memset(&card, 0, sizeof(card));
		card.fail_write = fail_write;
		card.tty = tty;
		if (tty > 0) {
			master = posix_openpt(O_RDWR | O_NOCTTY);
			assert(master >= 0 && !grantpt(master) && !unlockpt(master));
			snprintf(card.tty_path, sizeof(card.tty_path), "%s", ptsname(master));
		}
		if (!path) {
			input.data = m->bytes;
			input.size = m->size;
			input.at = m->at;
			input.end = m->end;
			input.chunks = m->chunks;
			input.stop_at = stop_at;
		}
		res->rc = vf_player_main(argc, args);
		if (master >= 0) {
			ssize_t n;

			assert(!fcntl(master, F_SETFL, O_NONBLOCK));
			while ((n = __real_read(master, res->tty + res->tty_len, sizeof(res->tty) - res->tty_len)) > 0)
				res->tty_len += (size_t)n;
		}
		_exit(0);
	}
	assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
	{
		char line[512];
		size_t log = 0;
		uint64_t h = 1469598103934665603ull;

		rewind(stderr_copy);
		while (fgets(line, sizeof(line), stderr_copy)) {
			h = (h ^ fnv(line, strlen(line))) * 1099511628211ull;
			log++;
			if (getenv("VF_TEST_VERBOSE"))
				fprintf(stdout, "    %s", line);
		}
		printf("%-22s rc=%d frames=%u epipe=%u prepares=%u pcm=%016llx trace=%016llx log=%zu/%016llx\n",
		       name, res->rc, res->frames, res->epipe, res->prepares,
		       (unsigned long long)fnv(res->pcm, res->pcm_bytes),
		       (unsigned long long)fnv(res->trace, res->trace_len), log, (unsigned long long)h);
		if (res->tty_len) {
			size_t k;

			printf("    companion:");
			for (k = 0; k < res->tty_len; k++)
				printf(" %02x", res->tty[k]);
			printf("\n");
		}
		if (getenv("VF_TEST_TRACE"))
			printf("    %.*s\n", (int)res->trace_len, res->trace);
	}
}

static void run(const char *name, const struct material *m, const char *path, size_t stop_at,
		unsigned fail_write, const char *xruns_env)
{
	run_with(name, m, path, stop_at, fail_write, xruns_env, 0, "-n");
}

static uint8_t *saved(size_t *n)
{
	uint8_t *copy = malloc(res->pcm_bytes);

	assert(copy);
	memcpy(copy, res->pcm, res->pcm_bytes);
	*n = res->pcm_bytes;
	return copy;
}

static int ends_with(const char *suffix)
{
	size_t n = strlen(suffix);

	return res->trace_len >= n && !memcmp(res->trace + res->trace_len - n, suffix, n);
}

int main(void)
{
	static struct material m, f;
	uint8_t *whole44, *whole22;
	size_t whole44_n, whole22_n, frames, i;
	char path[] = "/tmp/vf-play-test-XXXXXX";
	int fd;

	res = mmap(NULL, sizeof(*res), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	assert(res != MAP_FAILED);
	stderr_copy = tmpfile();
	assert(stderr_copy);
	/* the transport cases compare the samples: without the sound stage (its own case is last) */
	setenv("VF_PLAY_DSP", "0", 1);

	/* 48 kHz stereo needs no resampling: the card gets the input one frame late. */
	make(&m, 48000, 2, 1000, 1, 0, 0);
	pace(&m, 48000, 2, 480 * 4, 0, 0, 0);
	run("pipe-48k-stereo", &m, NULL, 0, 0, NULL);
	frames = (m.size - m.header) / 4;
	assert(!res->rc && !res->epipe && res->frames == frames && res->drains == 1 && !res->switch_on);
	assert(!memcmp(res->pcm, "\0\0\0\0", 4) && !memcmp(res->pcm + 4, m.bytes + m.header, (frames - 1) * 4));

	/* Headerless input: the 12 bytes read while probing for RIFF are audio. */
	make(&m, 48000, 2, 300, 0, 0, 0);
	pace(&m, 48000, 2, 480 * 4, 0, 0, 0);
	run("pipe-raw-48k", &m, NULL, 0, 0, NULL);
	frames = m.size / 4;
	assert(!res->rc && res->frames == frames && !memcmp(res->pcm + 4, m.bytes, (frames - 1) * 4));

	/* 44.1 kHz: the same samples in whole frames, in reads that split frames, and through a
	 * producer stall must reach the card identically; the stall costs one underrun. */
	make(&m, 44100, 2, 1500, 1, 0, 0);
	pace(&m, 44100, 2, 441 * 4, 0, 0, 0);
	run("pipe-44k-whole", &m, NULL, 0, 0, NULL);
	assert(!res->rc && !res->epipe);
	whole44 = saved(&whole44_n);
	pace(&m, 44100, 2, 1001, 0, 0, 0);
	run("pipe-44k-split", &m, NULL, 0, 0, NULL);
	assert(!res->rc && !res->epipe && res->pcm_bytes == whole44_n && !memcmp(res->pcm, whole44, whole44_n));
	pace(&m, 44100, 2, 441 * 4, 500, 80, 0);
	run("pipe-44k-stall", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe == 1 && res->pcm_bytes == whole44_n && !memcmp(res->pcm, whole44, whole44_n));
	pace(&m, 44100, 2, 441 * 4, 500, 80, 1);
	run("pipe-44k-burst", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe >= 1 && res->pcm_bytes == whole44_n && !memcmp(res->pcm, whole44, whole44_n));

	/* Low rates resample up to 6x: a catch-up burst after a stall arrives as one large read. */
	make(&m, 16000, 1, 1500, 1, 0, 0);
	pace(&m, 16000, 1, 160 * 2, 500, 200, 1);
	run("pipe-16k-mono-burst", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe >= 1);
	make(&m, 8000, 1, 1500, 1, 0, 0);
	pace(&m, 8000, 1, 80 * 2, 500, 200, 0);
	run("pipe-8k-mono-stall", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe >= 1);
	/* One underrun found with a whole cushion in hand restarts the ring with it; holding back
	 * the next frames as well starved the running ring every 60 ms (33 underruns here). */
	make(&m, 16000, 2, 3000, 1, 0, 0);
	pace(&m, 16000, 2, 320 * 4, 1000, 40, 1);
	run("pipe-16k-20ms-burst", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe == 1);
	make(&m, 32000, 2, 3000, 1, 0, 0);
	pace(&m, 32000, 2, 544 * 4, 1000, 55, 1);
	run("pipe-32k-17ms-burst", &m, NULL, 0, 0, "1");
	assert(!res->rc && res->epipe == 1);

	/* A WAV file is preloaded and played from memory; over a pipe the same clip gives the same PCM. */
	make(&f, 22050, 1, 700, 1, 0, 1);
	f.size -= (f.size - f.header) & 1;
	put32(f.bytes + f.header - 4, (uint32_t)(f.size - f.header));
	fd = mkstemp(path);
	assert(fd >= 0 && write(fd, f.bytes, f.size) == (ssize_t)f.size && !close(fd));
	run("file-22k-mono", NULL, path, 0, 0, NULL);
	assert(!res->rc && !res->epipe);
	whole22 = saved(&whole22_n);
	pace(&f, 22050, 1, 220 * 2, 0, 0, 0);
	run("pipe-22k-mono-sized", &f, NULL, 0, 0, NULL);
	assert(!res->rc && res->pcm_bytes == whole22_n && !memcmp(res->pcm, whole22, whole22_n));
	unlink(path);

	/* SIGTERM: no tail and no drain; the PCM is dropped before the switch goes off. */
	make(&m, 44100, 2, 1000, 1, 0, 0);
	pace(&m, 44100, 2, 441 * 4, 0, 0, 0);
	run("pipe-44k-stop", &m, NULL, m.header + 400 * 441 * 4 / 10, 0, NULL);
	assert(!res->rc && !res->drains && res->drops == 1 && ends_with("x c[PCM Playback Switch]=0 "));
	assert(res->frames < whole44_n / 4 / 2);

	/* A failing write ends playback with result 1 and the same cleanup. */
	run("pipe-44k-write-error", &m, NULL, 0, 40, NULL);
	assert(res->rc == 1 && !res->drains && ends_with("x c[PCM Playback Switch]=0 "));

	/* The companion: C7 mute, C8 FIBER, C7 unmute before the switch goes on; C7 mute after
	 * the PCM stopped, unless -k. Without ttyS1 playback goes on. */
	make(&m, 48000, 2, 100, 1, 0, 0);
	pace(&m, 48000, 2, 480 * 4, 0, 0, 0);
	run_with("pipe-48k-companion", &m, NULL, 0, 0, NULL, 1, NULL);
	assert(!res->rc && res->tty_len == 40 && !memcmp(res->tty, (const uint8_t[]){ 0xac, 0x69, 10, 0, 0, 0xc7, 1, 1 }, 8));
	assert(res->tty[15] == 0xc8 && res->tty[17] == 1 && res->tty[25] == 0xc7 && !res->tty[27]);
	assert(res->tty[35] == 0xc7 && res->tty[37] == 1);
	assert(strstr(res->trace, "kc7=1 kc8=1 kc7=0 c[PCM Playback Switch]=1 ") && ends_with("x c[PCM Playback Switch]=0 kc7=1 "));
	run_with("pipe-48k-companion-k", &m, NULL, 0, 0, NULL, 1, "-k");
	assert(!res->rc && res->tty_len == 30 && res->tty[25] == 0xc7 && !res->tty[27]);
	run_with("pipe-48k-no-companion", &m, NULL, 0, 0, NULL, -1, "-k");
	assert(!res->rc && res->frames == 4800 && !res->tty_len);

	/* The sound stage (luxsound.h, defaults: no levelling) runs on what the resampler gives the
	 * card, in whatever pieces the reads come: the card gets exactly the input one frame late,
	 * processed in one go. */
	setenv("VF_PLAY_DSP", "1", 1);
	make(&m, 48000, 2, 1000, 1, 0, 0);
	pace(&m, 48000, 2, 1001, 0, 0, 0);
	run("pipe-48k-sound", &m, NULL, 0, 0, NULL);
	frames = (m.size - m.header) / 4;
	{
		int16_t *want = calloc(frames, 4);
		struct luxsound s;
		struct luxsound_cfg c;

		assert(want);
		memcpy(want + 2, m.bytes + m.header, (frames - 1) * 4);
		luxsound_conf(&c, NULL, "VF_PLAY");
		c.level = 0;
		luxsound_init(&s, &c);
		luxsound_process(&s, want, (int)frames);
		assert(!res->rc && res->frames == frames && !memcmp(res->pcm, want, frames * 4));
		assert(memcmp(res->pcm + 4, m.bytes + m.header, (frames - 1) * 4));
		free(want);
	}
	setenv("VF_PLAY_DSP", "0", 1);

	for (i = 0; i < 2; i++)
		free(i ? whole22 : whole44);
	puts("PASS vf-play stream: whole/split/stalled reads, bursts, raw and preloaded input, stop and write error, sound stage");
	return 0;
}
