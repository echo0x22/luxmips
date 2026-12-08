/* SPDX-License-Identifier: GPL-2.0-only */
/* SPIN and playback share an audio reset. Prepare playback before opening
 * capture, and always release the capture fd before resetting playback. */
#include "hdmi_audio.h"
#include "../../../clean_dev/linux_modern/hdmi-rx/hdmirx_present.h"
#include "../../../clean_dev/linux_modern/audio-port/include/vf_playback.h"
#include "../luxsound.h"
#include <time.h>

#define CAPTURE "/dev/vf320-hdmi-pcm"
#define PLAYBACK "/dev/snd/pcmC0D0p"
#define PERIOD_FRAMES 256
#define ADJUST_FRAMES 4 /* one SPIN DMA unit */
#define RETRY_MS 750
#define STALL_MS 150

static uint32_t clock_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + t.tv_nsec / 1000000;
}

struct session {
	int pcm, capture, ctl, tty, saved_switch, routed;
	unsigned filled, sent, input_frames;
	int filtered_delay, buffer_frames;
	const char *operation;
	uint32_t progress;
	uint64_t frames;
	_Alignas(4) int16_t samples[(PERIOD_FRAMES + ADJUST_FRAMES) * 2];
	_Alignas(4) int16_t adjusted[PERIOD_FRAMES * 2];
	/* the speaker's sound stage (luxsound.h), as for films: /etc/luxaud.conf when the stream
	 * starts, LUXHDMI_* over it; no levelling unless LUXHDMI_LEVEL=1 or night mode (dsp=2) */
	int dsp;
	struct luxsound snd;
};

static void release_audio(struct session *s)
{
	if (s->capture >= 0) close(s->capture);
	if (s->pcm >= 0) ioctl(s->pcm, SNDRV_PCM_IOCTL_DROP);
	if (s->routed) {
		ctl_set(s->ctl, "PCM Playback Switch", 0);
		companion_send(s->tty, 0xc7, 1, 0);
		ctl_set(s->ctl, "PCM Playback Switch", s->saved_switch);
	}
	if (s->tty >= 0) close(s->tty);
	if (s->ctl >= 0) close(s->ctl);
	if (s->pcm >= 0) close(s->pcm); /* hold playback ownership through cleanup */
	if (s->frames) fprintf(stderr, "HDMI audio: %llu stereo frames submitted\n",
				(unsigned long long)s->frames);
	*s = (struct session){ .capture = -1, .pcm = -1, .tty = -1, .ctl = -1 };
}

static int acquire_audio(struct session *s)
{
	/* A video-only kernel must never acquire the board's playback endpoint. */
	if (access(CAPTURE, R_OK)) return -1;
	s->pcm = open(PLAYBACK, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (s->pcm < 0) return -1;
	s->buffer_frames = 4096;
	s->filtered_delay = 2048;
	if (pcm_configure_buffer(s->pcm, s->buffer_frames, s->filtered_delay)) {
		if (errno != EINVAL) return -1;
		/* Earlier HDMI-capable kernels expose four periods. Reopen so a
		 * partially configured endpoint cannot leak state into fallback. */
		close(s->pcm);
		s->pcm = open(PLAYBACK, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		s->buffer_frames = 1024;
		s->filtered_delay = 704;
		if (s->pcm < 0 || pcm_configure_buffer(s->pcm, s->buffer_frames, 768)) return -1;
	}
	s->capture = open(CAPTURE, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	s->input_frames = PERIOD_FRAMES;
	s->progress = clock_ms();
	{
		struct luxsound_cfg c;

		s->dsp = luxsound_conf(&c, "/etc/luxaud.conf", "LUXHDMI");
		if (!getenv("LUXHDMI_LEVEL") && s->dsp != 2)
			c.level = 0;
		luxsound_init(&s->snd, &c);
	}
	return s->capture < 0 ? -1 : 0;
}

/* Leave the companion untouched until a complete period arrives. Disarm SPIN
 * during the slow FIBER handshake; old samples must not pile up in its ring. */
static int route_audio(struct session *s)
{
	struct snd_ctl_elem_value sw = { .id.iface = SNDRV_CTL_ELEM_IFACE_MIXER };
	close(s->capture);
	s->capture = -1;
	s->ctl = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
	snprintf((char *)sw.id.name, sizeof(sw.id.name), "PCM Playback Switch");
	if (s->ctl < 0 || ioctl(s->ctl, SNDRV_CTL_IOCTL_ELEM_READ, &sw)) return -1;
	s->saved_switch = !!sw.value.integer.value[0];
	s->tty = companion_open();
	if (s->tty < 0 || ctl_set(s->ctl, "PCM Playback Switch", 0)) return -1;
	s->routed = 1;
	companion_send(s->tty, 0xc7, 1, 0);
	companion_send(s->tty, 0xc8, 1, 0); /* FIBER: SoC SPDIF to companion */
	companion_send(s->tty, 0xc7, 0, 0);
	/* LuxVol owns PCM Playback Volume and peak, including system mute. */
	if (ctl_set(s->ctl, "PCM Playback Switch", 1)) return -1;
	s->filled = 0;
	s->capture = open(CAPTURE, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	return s->capture < 0 ? -1 : 0;
}

/* The HDMI source and the speaker have independent sample clocks. Measure
 * the queued output after each full period. Keep byte-exact copying in the
 * normal range. Near either edge, consume one fewer/more capture unit and
 * interpolate it over a full playback period, preserving stereo alignment. */
static int next_period(struct session *s)
{
	snd_pcm_sframes_t delay;
	if (s->frames < (unsigned)s->buffer_frames) return 0;
	s->operation = "playback delay";
	if (ioctl(s->pcm, SNDRV_PCM_IOCTL_DELAY, &delay) < 0) return -1;
	if (delay < 0 || delay > s->buffer_frames) { errno = EPIPE; return -1; }
	s->filtered_delay = (7 * s->filtered_delay + (int)delay + 4) / 8;
	s->input_frames = PERIOD_FRAMES;
	int low = s->buffer_frames == 1024 ? 640 : 1920;
	int high = s->buffer_frames == 1024 ? 800 : 2176;
	if (s->filtered_delay < low) s->input_frames -= ADJUST_FRAMES;
	if (s->filtered_delay > high) s->input_frames += ADJUST_FRAMES;
	return 0;
}

static void interpolate_period(struct session *s)
{
	for (unsigned i = 0; i < PERIOD_FRAMES - 1; i++) {
		unsigned pos = i * (s->input_frames - 1);
		unsigned src = (pos / (PERIOD_FRAMES - 1)) * 2;
		int frac = pos % (PERIOD_FRAMES - 1);
		for (unsigned c = 0; c < 2; c++) {
			int a = s->samples[src + c], b = s->samples[src + 2 + c];
			s->adjusted[2 * i + c] = a + (b - a) * frac / (PERIOD_FRAMES - 1);
		}
	}
	memcpy(&s->adjusted[2 * (PERIOD_FRAMES - 1)], &s->samples[2 * (s->input_frames - 1)], 4);
}

/* Return 1 for progress, 0 for a nonblocking retry, -1 to restart the pair. */
static int transfer(struct session *s)
{
	unsigned wanted = s->input_frames * 4;
	if (s->filled < wanted) {
		s->operation = "capture read";
		ssize_t n = read(s->capture, (char *)s->samples + s->filled, wanted - s->filled);
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
		if (n < 0) return -1;
		if (!n || n % 16 || (size_t)n > wanted - s->filled) { errno = EIO; return -1; }
		s->filled += (unsigned)n;
		if (s->filled < wanted) return 1;
		if (s->input_frames != PERIOD_FRAMES) interpolate_period(s);
		if (s->dsp || !getenv("LUXHDMI_DSP"))	/* once per period, in place (off: passes, may turn on live) */
			luxsound_process(&s->snd, s->input_frames == PERIOD_FRAMES ? s->samples : s->adjusted,
					 PERIOD_FRAMES);
	}
	if (!s->routed) {
		s->operation = "speaker route";
		return route_audio(s) < 0 ? -1 : 1;
	}
	s->operation = "playback write";
	char *output = (char *)(s->input_frames == PERIOD_FRAMES ? s->samples : s->adjusted);
	struct snd_xferi x = { .buf = output + s->sent, .frames = PERIOD_FRAMES - s->sent / 4 };
	int rc = ioctl(s->pcm, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);
	if (rc < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
	if (!x.result || x.result == -EAGAIN || x.result == -EINTR) return 0;
	if (x.result < 0) { errno = -x.result; return -1; }
	if ((unsigned long)x.result > x.frames || (x.result % 8)) { errno = EIO; return -1; }
	s->sent += (unsigned)x.result * 4;
	s->frames += (unsigned)x.result;
	if (s->sent == PERIOD_FRAMES * 4) {
		s->sent = s->filled = 0;
		if (next_period(s) < 0) return -1;
	}
	return 1;
}

static unsigned current_source(struct hdmi_audio *a)
{
	unsigned generation = atomic_load(&a->generation);
	uint32_t seen = atomic_load(&a->seen_ms);
	return (generation & 1) && clock_ms() - seen < 600 ? generation : 0;
}

struct fifo_recovery {
	uint32_t epoch, next_try;
	unsigned empty_checks;
	int spent, unsupported, retry_unsupported;
	uint64_t baseline;
};

/* After the first reset, only the RX worker can distinguish a FIFO fault
 * from an idle sender with stale PCM metadata. Its guarded retry checks
 * the live FIFO while this empty SPIN acquisition is still armed. */
static int recover_empty_capture(struct hdmi_audio *a, struct session *s, struct fifo_recovery *f,
				 uint32_t now)
{
	if (s->operation == NULL || strcmp(s->operation, "capture read") || s->filled ||
	    a->receiver_fd < 0 || f->unsupported || (f->spent && f->retry_unsupported))
		return 0;
	if (f->empty_checks < 2)
		f->empty_checks++;
	if (f->empty_checks < 2 || now - s->progress < 100 ||
	    (int32_t)(now - f->next_try) < 0)
		return 0;
	f->next_try = now + 2000;
	uint32_t request_epoch = f->epoch + f->spent;
	int rc = ioctl(a->receiver_fd, f->spent ? HRX_AUDIO_RETRY : HRX_AUDIO_RESYNC, &request_epoch);
	if (rc < 0 && (errno == ENOTTY || errno == EOPNOTSUPP)) {
		if (f->spent) f->retry_unsupported = 1;
		else f->unsupported = 1;
		return 0;
	}
	if (rc < 0 && errno != EIO && errno != EALREADY)
		return 0;
	/* EIO follows an actual pulse; EALREADY means this epoch was spent. */
	f->epoch = request_epoch;
	f->spent = 1;
	f->baseline = s->frames;
	f->empty_checks = 0;
	if (rc < 0) return 0;
	fprintf(stderr, "HDMI audio: receiver FIFO resynchronized (epoch %u)\n", f->epoch);
	s->progress = clock_ms();
	return 1;
}

static void *run_audio(void *arg)
{
	struct hdmi_audio *a = arg;
	struct session s = { .capture = -1, .pcm = -1, .tty = -1, .ctl = -1 };
	unsigned session_generation = 0;
	struct fifo_recovery fifo = { .next_try = clock_ms() };
	uint32_t retry = clock_ms();
	uint32_t next_log = retry;
	while (!atomic_load(&a->stop)) {
		uint32_t now = clock_ms();
		unsigned source = current_source(a);
		if (session_generation && source != session_generation) {
			release_audio(&s);
			session_generation = 0;
		}
		if (!source || (!session_generation && (int32_t)(now - retry) < 0)) {
			usleep(20000);
			continue;
		}
		if (!session_generation) {
			if (acquire_audio(&s)) {
				release_audio(&s);
				retry = clock_ms() + RETRY_MS;
				continue;
			}
			session_generation = source;
			fifo.empty_checks = 0;
			fifo.baseline = 0;
			continue;
		}
		int rc = transfer(&s);
		if (rc > 0) {
			fifo.empty_checks = 0;
			if (fifo.spent && s.frames - fifo.baseline >= 48000) {
				fifo.epoch++;
				fifo.spent = 0;
			}
			s.progress = clock_ms();
			continue;
		}
		if (rc == 0 && current_source(a) == session_generation &&
		    recover_empty_capture(a, &s, &fifo, now))
			continue;
		if (rc < 0 || now - s.progress >= STALL_MS) {
			if ((int32_t)(now - next_log) >= 0) {
				fprintf(stderr, "HDMI audio: %s: %s after %llu frames\n",
					s.operation, strerror(rc < 0 ? errno : ETIMEDOUT),
					(unsigned long long)s.frames);
				next_log = now + 5000;
			}
			release_audio(&s);
			session_generation = 0;
			retry = clock_ms() + RETRY_MS;
		} else usleep(1500);
	}
	release_audio(&s);
	return NULL;
}

void hdmi_audio_source(struct hdmi_audio *a, int available)
{
	uint32_t now = clock_ms();
	unsigned generation = atomic_load(&a->generation);
	if (available) atomic_store(&a->seen_ms, now);
	if (!!available != (int)(generation & 1)) atomic_store(&a->generation, generation + 1);
	if (available && !a->started && (!a->retry_ms || (int32_t)(now - a->retry_ms) >= 0)) {
		if (!pthread_create(&a->thread, NULL, run_audio, a)) a->started = 1;
		else a->retry_ms = now + RETRY_MS;
	}
}

void hdmi_audio_stop(struct hdmi_audio *a)
{
	if (!a->started) return;
	atomic_store(&a->stop, 1);
	pthread_join(a->thread, NULL);
}
