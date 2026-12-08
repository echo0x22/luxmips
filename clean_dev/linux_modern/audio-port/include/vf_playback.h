/* SPDX-License-Identifier: GPL-2.0-only */
/* On-device AC6955F output route and snd-vf320 48 kHz playback setup. */
#ifndef VF_PLAYBACK_H
#define VF_PLAYBACK_H
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sound/asound.h>
#include <termios.h>
#include <unistd.h>
/* ---- AC6955F companion ---------------------------------------------- */

static inline int companion_open(void)
{
	struct termios t;
	int fd = open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return -1;
	if (tcgetattr(fd, &t)) {
		close(fd);
		return -1;
	}
	cfmakeraw(&t);
	t.c_iflag = 0;
	t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS | HUPCL);
	t.c_cflag |= CS8 | CLOCAL | CREAD;
	cfsetispeed(&t, B115200);
	cfsetospeed(&t, B115200);
	if (tcsetattr(fd, TCSANOW, &t)) {
		close(fd);
		return -1;
	}
	tcflush(fd, TCIFLUSH);
	return fd;
}

/* Frame: ac 69 size16 id=0 cmd len payload sum16 (sum over all but the sum). */
static inline void companion_send(int fd, uint8_t cmd, uint8_t value, int verbose)
{
	uint8_t f[10] = { 0xac, 0x69, 10, 0, 0, cmd, 1, value, 0, 0 }, r[64];
	unsigned sum = 0, i;
	ssize_t n;
	int got = 0, tries;

	if (fd < 0)
		return;
	for (i = 0; i < 8; i++)
		sum += f[i];
	f[8] = (uint8_t)sum;
	f[9] = (uint8_t)(sum >> 8);
	if (write(fd, f, sizeof(f)) != (ssize_t)sizeof(f))
		perror("vf-play: companion write");
	for (tries = 0; tries < 12; tries++) {	/* ~120 ms for the reply */
		struct pollfd p = { fd, POLLIN, 0 };

		if (poll(&p, 1, 10) > 0) {
			n = read(fd, r + got, sizeof(r) - (size_t)got);
			if (n > 0)
				got += (int)n;
		}
	}
	if (verbose) {
		fprintf(stderr, "companion %02x=%u reply[%d]:", cmd, value, got);
		for (i = 0; i < (unsigned)got; i++)
			fprintf(stderr, " %02x", r[i]);
		fputc('\n', stderr);
	}
}

/* ---- ALSA (raw ioctls, no alsa-lib on the target) --------------------- */

static inline int ctl_set(int fd, const char *name, long value)
{
	struct snd_ctl_elem_value e;

	memset(&e, 0, sizeof(e));
	e.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)e.id.name, sizeof(e.id.name), "%s", name);
	e.value.integer.value[0] = value;
	return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &e);
}

static inline void hw_mask(struct snd_pcm_hw_params *p, int key, unsigned value)
{
	struct snd_mask *m = &p->masks[key - SNDRV_PCM_HW_PARAM_FIRST_MASK];

	memset(m, 0, sizeof(*m));
	m->bits[value / 32] = 1u << (value % 32);
}

static inline void hw_int(struct snd_pcm_hw_params *p, int key, unsigned value)
{
	struct snd_interval *i = &p->intervals[key - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];

	i->min = i->max = value;
	i->integer = 1;
}

static inline int pcm_configure_buffer(int fd, unsigned buffer_frames, unsigned start_frames)
{
	struct snd_pcm_hw_params p;
	struct snd_pcm_sw_params sw;
	unsigned i;

	memset(&p, 0, sizeof(p));
	for (i = 0; i < sizeof(p.masks) / sizeof(p.masks[0]); i++)
		memset(&p.masks[i], 0xff, sizeof(p.masks[i]));
	for (i = 0; i < sizeof(p.intervals) / sizeof(p.intervals[0]); i++)
		p.intervals[i].max = UINT_MAX;
	hw_mask(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	hw_mask(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	hw_mask(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
	hw_int(&p, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
	hw_int(&p, SNDRV_PCM_HW_PARAM_FRAME_BITS, 32);
	hw_int(&p, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
	hw_int(&p, SNDRV_PCM_HW_PARAM_RATE, 48000);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 256);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 1024);
	hw_int(&p, SNDRV_PCM_HW_PARAM_PERIODS, buffer_frames / 256);
	hw_int(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, buffer_frames);
	hw_int(&p, SNDRV_PCM_HW_PARAM_BUFFER_BYTES, buffer_frames * 4);
	p.rmask = UINT_MAX;
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p))
		return -1;
	memset(&sw, 0, sizeof(sw));
	sw.period_step = 1;
	sw.avail_min = 256;
	sw.xfer_align = 8;
	sw.start_threshold = start_frames;
	sw.stop_threshold = buffer_frames;
	sw.boundary = buffer_frames;
	while (sw.boundary <= ((unsigned long)LONG_MAX - buffer_frames) / 2)
		sw.boundary *= 2;
	if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw))
		return -1;
	return ioctl(fd, SNDRV_PCM_IOCTL_PREPARE);
}

static inline int pcm_configure(int fd)
{
	return pcm_configure_buffer(fd, 1024, 512);
}

#endif
