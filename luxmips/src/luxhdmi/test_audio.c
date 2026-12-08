/* SPDX-License-Identifier: GPL-2.0-only */
/* Drive the production worker with bounded simulated capture and ALSA endpoints. */
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include "hdmi_status.h"
#include "hdmi_audio.h"
#include "../../../clean_dev/linux_modern/hdmi-rx/hdmirx_present.h"
#include "../../../clean_dev/linux_modern/audio-port/include/vf_playback.h"

enum scenario { PLAY, XRUN, EMPTY, BUSY, OLD_DRIVER, DISCONNECT, LEGACY_RING, FAST_SPEAKER, SLOW_SPEAKER, GAPS, OLD_IOCTL, IDLE_RETURN, NO_RETRY_ABI, RETRY_ERRORS };
enum { PCM = 20, CAP, CTL, TTY };
static struct {
	enum scenario mode;
	struct hdmi_audio source;
	unsigned ms, last_pcm_close, opens, captures, drops, routed, released;
	unsigned filled, written, partials, writes, again, route_step;
	unsigned capture_start, output_start, accepted, sleep_spikes, buffer_frames, threshold;
	unsigned pulses, last_pulse, next_period, conditional_checks, last_check;
	int resumed;
	int pcm, cap, ctl, tty, prepared, original_switch, sw;
} f;

static int test_access(const char *path, int flags)
{
	assert(!strcmp(path, "/dev/vf320-hdmi-pcm") && flags == R_OK);
	return f.mode == OLD_DRIVER ? -1 : 0;
}

static int test_open(const char *path, int flags)
{
	if (!strcmp(path, "/dev/snd/pcmC0D0p")) {
		assert(!f.pcm && (flags & O_NONBLOCK));
		if (f.opens && f.mode != LEGACY_RING) assert(f.ms - f.last_pcm_close >= 750);
		f.opens++;
		if (f.mode == BUSY) { f.last_pcm_close = f.ms; errno = EBUSY; return -1; }
		f.pcm = 1;
		return PCM;
	}
	assert(f.pcm && f.prepared && !f.cap);
	if (!strcmp(path, "/dev/snd/controlC0")) {
		assert(!f.ctl);
		f.ctl = 1;
		return CTL;
	}
	assert(!strcmp(path, "/dev/vf320-hdmi-pcm") && (flags & O_NONBLOCK));
	f.cap = 1; f.captures++; f.filled = f.written = 0;
	f.capture_start = f.ms;
	return CAP;
}

static int test_close(int fd)
{
	switch (fd) {
	case PCM:
		assert(f.pcm && !f.cap && !f.ctl && !f.tty);
		f.pcm = f.prepared = 0; f.last_pcm_close = f.ms;
		break;
	case CAP: assert(f.cap); f.cap = 0; break;
	case CTL: assert(f.ctl); f.ctl = 0; break;
	case TTY: assert(f.tty); f.tty = 0; break;
	default: abort();
	}
	return 0;
}

static int test_configure(int fd, unsigned buffer_frames, unsigned threshold)
{
	assert(fd == PCM && f.pcm && !f.cap);
	if (f.mode == LEGACY_RING && buffer_frames == 4096) { errno = EINVAL; return -1; }
	assert(f.mode == LEGACY_RING ? (buffer_frames == 1024 && threshold == 768) :
		(buffer_frames == 4096 && threshold == 2048));
	f.buffer_frames = buffer_frames; f.threshold = threshold;
	f.prepared = 1;
	return 0;
}

static int test_companion_open(void)
{
	assert(!f.cap && !f.tty);
	f.tty = 1; f.route_step = 0;
	return TTY;
}

static void test_companion_send(int fd, uint8_t cmd, uint8_t value, int verbose)
{
	const uint8_t cmds[] = {0xc7, 0xc8, 0xc7, 0xc7}, vals[] = {1, 1, 0, 1};
	assert(fd == TTY && !f.cap && f.ctl && !verbose && f.route_step < 4);
	assert(cmd == cmds[f.route_step] && value == vals[f.route_step]);
	f.route_step++;
	if (f.route_step == 3) f.routed++;
	if (f.route_step == 4) f.released++;
}

static int test_ctl(int fd, const char *name, long value)
{
	assert(fd == CTL && f.ctl && !strcmp(name, "PCM Playback Switch"));
	f.sw = value;
	return 0;
}

static unsigned char sample(unsigned i) { return (unsigned char)(i ^ (i >> 8)); }

static int drifting(void) { return f.mode == FAST_SPEAKER || f.mode == SLOW_SPEAKER; }

static int queued(void)
{
	int played = f.output_start ?
		(int)((f.ms - f.output_start) * (f.mode == FAST_SPEAKER ? 48480u : 47520u) / 1000) : 0;
	return (int)f.accepted - played;
}

/* Keep the viewer locked for longer than a normal desktop playback gap. */
#define IDLE_TIME_MS 90000u

static int long_idle(void)
{
	return f.mode == IDLE_RETURN || f.mode == NO_RETRY_ABI || f.mode == RETRY_ERRORS;
}

static ssize_t test_read(int fd, void *buf, size_t len)
{
	assert(fd == CAP && f.cap && len && !(len % 16));
	if (drifting()) {
		unsigned available = (f.ms - f.capture_start) * 192 - f.filled;
		assert(available < 65536); /* SPIN overrun */
		if (!available) { errno = EAGAIN; return -1; }
		if (len > available) len = available;
		for (unsigned i = 0; i < len; i += 4) {
			/* Linear ramp of opposite polarity on the two channels. */
			int16_t left = (int16_t)((f.filled / 4) % 1000 - 500);
			int16_t pair[] = {left, -left};
			memcpy((char *)buf + i, pair, sizeof(pair));
			f.filled += 4;
		}
		return (ssize_t)len;
	}
	if (f.mode == GAPS || long_idle()) {
		/* Model two source restarts, genuine idle and an older receiver
		 * where playback resumes spontaneously before the next fault. */
		int ready = f.accepted < 128000 * f.pulses;
		if (long_idle()) {
			ready = f.resumed;
			if (f.mode == NO_RETRY_ABI)
				ready = f.ms >= IDLE_TIME_MS && (f.accepted < 128000 || f.pulses >= 2);
		}
		if (!ready || f.ms < f.next_period) {
			errno = EAGAIN; return -1;
		}
		f.next_period = f.ms + 5;
		memset(buf, 0x5a, len);
		return len;
	}
	if (f.mode == EMPTY || f.mode == OLD_IOCTL || !(++f.again % 7)) { errno = EAGAIN; return -1; }
	if (len > 112) len = 112;
	for (size_t i = 0; i < len; i++) ((unsigned char *)buf)[i] = sample(f.filled++);
	return (ssize_t)len;
}

static int test_fifo_request(unsigned long request, uint32_t epoch)
{
	assert(f.cap && f.prepared && f.pcm && epoch == f.pulses);
	assert(f.mode == EMPTY || f.mode == OLD_IOCTL || f.mode == GAPS || long_idle());
	if (request == HRX_AUDIO_RETRY) {
		assert(!f.resumed && f.ms - f.last_check >= 2000);
		f.conditional_checks++;
		f.last_check = f.ms;
		if (f.mode == NO_RETRY_ABI) { errno = ENOTTY; return -1; }
		if (f.ms < IDLE_TIME_MS || f.mode == EMPTY) { errno = EAGAIN; return -1; }
	} else if (f.mode == OLD_IOCTL) {
		f.pulses++; /* count the sole unsupported RESYNC attempt */
		errno = ENOTTY;
		return -1;
	}
	assert(!f.pulses || f.ms - f.last_pulse >= 2000);
	f.last_pulse = f.ms;
	f.pulses++;
	if (request == HRX_AUDIO_RETRY) {
		if (f.mode == RETRY_ERRORS && epoch < 3) {
			errno = epoch == 1 ? EALREADY : EIO;
			return -1;
		}
		f.resumed = 1;
	}
	return 0;
}

static int test_ioctl(int fd, unsigned long request, ...)
{
	va_list args;
	if (request == SNDRV_PCM_IOCTL_DROP) {
		assert(fd == PCM && f.pcm && !f.cap);
		f.drops++;
		return 0;
	}
	va_start(args, request);
	if (request == HRX_AUDIO_RESYNC || request == HRX_AUDIO_RETRY) {
		assert(fd == 31);
		int rc = test_fifo_request(request, *va_arg(args, uint32_t *));
		va_end(args);
		return rc;
	} else if (request == SNDRV_CTL_IOCTL_ELEM_READ) {
		struct snd_ctl_elem_value *e = va_arg(args, struct snd_ctl_elem_value *);
		assert(fd == CTL && !strcmp((char *)e->id.name, "PCM Playback Switch"));
		e->value.integer.value[0] = f.sw;
	} else if (request == SNDRV_PCM_IOCTL_DELAY) {
		snd_pcm_sframes_t *delay = va_arg(args, snd_pcm_sframes_t *);
		*delay = drifting() ? queued() : (int)f.threshold;
	} else {
		struct snd_xferi *x = va_arg(args, struct snd_xferi *);
		assert(fd == PCM && request == SNDRV_PCM_IOCTL_WRITEI_FRAMES && f.cap && f.prepared && f.sw);
		assert(x->frames && !(x->frames % 8));
		if (f.mode == GAPS || long_idle()) {
			x->result = x->frames;
			f.accepted += x->frames;
			if ((f.mode == GAPS && f.pulses == 3 && f.accepted > 260000) ||
			    (long_idle() && f.accepted > 132000))
				atomic_store(&f.source.stop, 1);
			va_end(args);
			return 0;
		}
		if (drifting()) {
			assert(queued() >= 0); /* XRUN */
			if (queued() + (int)x->frames > (int)f.buffer_frames) { va_end(args); errno = EAGAIN; return -1; }
			for (unsigned i = 0; i < x->frames; i++) {
				int16_t *a = x->buf;
				assert(a[2*i] == -a[2*i+1] && a[2*i] >= -500 && a[2*i] <= 499);
			}
			x->result = x->frames;
			f.accepted += x->frames;
			if (!f.output_start && f.accepted >= f.threshold) f.output_start = f.ms;
			if (f.accepted >= 48000 * 15) atomic_store(&f.source.stop, 1);
			va_end(args);
			return 0;
		}
		f.writes++;
		if (f.mode == XRUN && f.opens == 1 && f.written) { va_end(args); errno = EPIPE; return -1; }
		if (!(f.writes % 5)) { va_end(args); errno = EAGAIN; return -1; }
		unsigned frames = x->frames > 72 ? 72 : x->frames;
		if (frames < x->frames) f.partials++;
		for (unsigned i = 0; i < frames * 4; i++)
			assert(((unsigned char *)x->buf)[i] == sample(f.written++));
		x->result = frames;
		if (f.written >= 4096) {
			if (f.mode == DISCONNECT) atomic_store(&f.source.generation, 2);
			else atomic_store(&f.source.stop, 1);
		}
	}
	va_end(args);
	return 0;
}

static int test_clock(clockid_t id, struct timespec *t)
{
	assert(id == CLOCK_MONOTONIC);
	t->tv_sec = f.ms / 1000; t->tv_nsec = (f.ms % 1000) * 1000000;
	return 0;
}

static int test_sleep(unsigned us)
{
	f.ms += (us + 999) / 1000;
	if (drifting() && f.ms >= (1 + f.sleep_spikes) * 3000) {
		f.ms += 25; /* The source keeps sampling while the viewer is descheduled. */
		f.sleep_spikes++;
	}
	unsigned limit = long_idle() || f.mode == EMPTY ? IDLE_TIME_MS + 13500 :
			 drifting() || f.mode == GAPS ? 16500u : 3500u;
	assert(f.ms < limit);
	atomic_store(&f.source.seen_ms, f.ms);
	if (f.mode == EMPTY && f.ms >= IDLE_TIME_MS)
		atomic_store(&f.source.stop, 1);
	if (!long_idle() && !drifting() && f.mode != EMPTY && f.mode != GAPS && f.ms >= 3000)
		atomic_store(&f.source.stop, 1);
	return 0;
}

#define access test_access
#define open test_open
#define close test_close
#define read test_read
#define ioctl test_ioctl
#define pcm_configure_buffer test_configure
#define ctl_set test_ctl
#define companion_open test_companion_open
#define companion_send test_companion_send
#define clock_gettime test_clock
#define usleep test_sleep
#include "hdmi_audio.c"

static void check_worker(enum scenario mode, int saved_switch)
{
	memset(&f, 0, sizeof(f));
	f.mode = mode;
	f.source.receiver_fd = 31;
	f.original_switch = f.sw = saved_switch;
	atomic_store(&f.source.generation, 1);
	run_audio(&f.source);
	assert(!f.pcm && !f.cap && !f.tty && !f.ctl && f.sw == f.original_switch);
	if (long_idle()) {
		assert(f.accepted > 132000 && f.opens > 50 && f.routed == 1);
		assert(f.pulses == (mode == RETRY_ERRORS ? 4u : 2u));
		if (mode == NO_RETRY_ABI) assert(f.conditional_checks == 1 && !f.resumed);
		else assert(f.conditional_checks > 20 && f.resumed);
	} else if (mode == GAPS) {
		assert(!f.conditional_checks);
		assert(f.pulses == 3 && f.accepted > 260000 && f.opens == 1 && f.captures == 2);
	} else if (drifting()) {
		assert(!f.pulses);
		assert(f.opens == 1 && f.captures == 2 && f.routed == 1);
		assert(f.accepted >= 48000 * 15 && queued() > 1200 && queued() < 2700 && f.sleep_spikes >= 4);
		int drift = (int)f.accepted - (int)(f.filled / 4);
		assert(mode == FAST_SPEAKER ? drift > 6000 : drift < -6000);
	} else if (mode == OLD_DRIVER) assert(!f.opens && !f.captures);
	else if (mode == BUSY) assert(f.opens >= 2 && !f.captures && !f.drops);
	else if (mode == EMPTY || mode == OLD_IOCTL) {
		assert(f.opens >= 2 && f.drops == f.opens && !f.routed && f.pulses == 1);
		if (mode == EMPTY) assert(f.conditional_checks > 20);
		else assert(!f.conditional_checks);
	}
	else {
		assert(f.written >= 4096 && f.partials >= 2 && f.route_step == 4);
		assert(f.opens == (mode == XRUN || mode == LEGACY_RING ? 2u : 1u));
		assert(f.drops == f.opens - (mode == LEGACY_RING));
		assert(f.captures == 2 * f.drops && f.drops == f.routed && f.routed == f.released);
	}
}

int main(void)
{
	for (int mode = PLAY; mode <= RETRY_ERRORS; mode++) check_worker(mode, mode % 2);
	struct hdmi_status status = { .state = "locked", .plugged = 1, .vin = 1 };
	assert(!hdmi_has_audio(&status));
	status.audio_pcm48 = 1; assert(hdmi_has_audio(&status));
	status.vin = 0; assert(!hdmi_has_audio(&status));
	status.vin = 1; status.plugged = 0; assert(!hdmi_has_audio(&status));
	status.plugged = 1; strcpy(status.state, "negotiating"); assert(!hdmi_has_audio(&status));
	puts("HDMI audio: 4096/1024 frame negotiation, byte-exact transfers, +/-1% independent clocks and 25ms stalls for 15s, starvation, XRUN recovery, busy/older drivers, unplug, mixer restoration, repeated application gaps, long idle recovery, guarded retry epochs and legacy fallback passed");
	return 0;
}
