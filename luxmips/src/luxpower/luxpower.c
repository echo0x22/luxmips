/* SPDX-License-Identifier: GPL-2.0-only */
/* luxpower: sleep, wake and power off for the VF320 (HiChip D3100), and its panel keys.
 *
 *   luxpower sleep [--panel]  light, picture and sound off; what it changed goes to
 *                             /run/luxpower.state (--panel: the panel supply T04 too)
 *   luxpower wake             everything back as it was, the light (companion C6) last
 *   luxpower off              sleep plus the panel supply: only a power cycle brings it back
 *   luxpower poweroff         off, then /sbin/poweroff (sync, unmount, halt)
 *   luxpower status           the registers involved, decoded
 *   luxpower panel [--watch]  the panel keys on SAR ADC channel 0 as the input device
 *                             "LuxMIPS panel keys"; --watch prints the levels instead
 *
 * The order is the vendor's (docs/linux/reverse/STANDBY_POWER.md 1.1, 8.1): PWM0 duty 0,
 * companion C6 = 0 (LED driver enable PC7), GPIO backlight L01 = 0, [panel supply T04 = 1],
 * graphics layer and video plane off, companion C7 = 1 (amplifier mute), 200 ms, amplifier
 * enable T05 = 0. Wake: T05, [T04], L01, picture, PWM, 200 ms after T05 the unmute (only when
 * a program has the speaker open), C6 = 1 last. Nothing else is touched: no Bluetooth power
 * opcode (0x03 is not proven safe, AC6955F.md 2), no fan (it has no control), Wi-Fi stays up.
 * Every write is a read-modify-write of one bit, or the PWM's one counter word, after checking
 * that the pad is still a GPIO output and the PWM is routed as the loader left it: on a board
 * that does not look like the VF320 nothing is written. Registers and evidence:
 * docs/linux/POWER_KEY_SLEEP_2026-11-28.md.
 *
 * -DLUXPOWER_HOST (make host, test/test_luxpower.py): the registers are files under
 * $LUXPOWER_ROOT, the companion is a log, the panel reads its levels from a file. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define SYS_PHYS 0x18800000u /* clocks, GPIO, pinmux */
#define APB_PHYS 0x18818000u /* south bridge page: PWM 0x410.., SAR ADC 0x400.. */
#define DE_PHYS 0x18808000u  /* display engine HD: video plane 0x190, graphics layer 0x300 */

#define GATE0 0x060          /* 1 = gated: */
#define GATE_ADC (1u << 12)  /*   the SAR ADC */
#define GATE_APB (1u << 28)  /*   the south-bridge APB (PWM, SAR ADC registers) */
#define PWM_CTRL 0x410
#define PWM_CH0 0x414        /* byte: bit 7 channel enable, bit 4 polarity */
#define PWM_DUTY 0x41c       /* PWM0 [31:16] high, [15:0] low counter (27 MHz ticks) */
#define ADC_CH0 0x4d0        /* byte: read_data_2[0] */

#define STATE "/run/luxpower.state"
#define LAMP_PREF "/var/lib/luxmips/lamp"

static volatile uint32_t *sys, *apb, *de;
static int verbose = 1;

#define R(b, off) ((b)[(off) / 4])
static uint8_t rb(volatile uint32_t *b, unsigned off) { return ((volatile uint8_t *)b)[off]; }

static void msleep(int ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
	while (nanosleep(&t, &t) && errno == EINTR)
		;
}

static uint32_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)((uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u);
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	va_list ap;
	if (!verbose)
		return;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

/* ---------------------------------------------------------------- where things are */
#ifdef LUXPOWER_HOST
static char root[400];
static const char *path(const char *p)
{
	static char buf[4][600];
	static int k;
	k = (k + 1) & 3;
	snprintf(buf[k], sizeof(buf[k]), "%s%s", root, p);
	return buf[k];
}
static volatile uint32_t *map_file(const char *name)
{
	int fd = open(path(name), O_RDWR);
	void *m;
	if (fd < 0)
		return NULL;
	m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	return m == MAP_FAILED ? NULL : m;
}
static int map_registers(int writable)
{
	(void)writable;
	sys = map_file("/sys.bin");
	apb = map_file("/apb.bin");
	de = map_file("/de.bin");
	return sys && apb && de ? 0 : -1;
}
#else
static const char *path(const char *p) { return p; }

/* the device tree's compatible: NUL-separated strings, one of them "hichip,hc16xx-d3100" */
static int d3100(void)
{
	char buf[256];
	FILE *f = fopen("/proc/device-tree/compatible", "re");
	size_t n, i;
	if (!f)
		return 0;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	for (i = 0; i < n; i += strlen(buf + i) + 1)
		if (!strcmp(buf + i, "hichip,hc16xx-d3100"))
			return 1;
	return 0;
}

static int map_registers(int writable)
{
	int fd, prot = PROT_READ | (writable ? PROT_WRITE : 0);
	void *s, *a, *d;
	if (!d3100()) {
		fprintf(stderr, "luxpower: not a HiChip D3100 (device tree compatible)\n");
		return -1;
	}
	fd = open("/dev/mem", (writable ? O_RDWR : O_RDONLY) | O_SYNC | O_CLOEXEC);
	if (fd < 0) {
		perror("luxpower: /dev/mem");
		return -1;
	}
	s = mmap(NULL, 4096, prot, MAP_SHARED, fd, SYS_PHYS);
	a = mmap(NULL, 4096, prot, MAP_SHARED, fd, APB_PHYS);
	d = mmap(NULL, 4096, prot, MAP_SHARED, fd, DE_PHYS);
	close(fd);
	if (s == MAP_FAILED || a == MAP_FAILED || d == MAP_FAILED) {
		perror("luxpower: mmap");
		return -1;
	}
	sys = s;
	apb = a;
	de = d;
	return 0;
}
#endif

/* ---------------------------------------------------------------- pads (docs/soc/system.md 2.8)
 * GPIO bank L at SYS 0x044, bank T at 0x344: +0x10 output value, +0x14 direction (1 = out);
 * pinmux one byte per pad, [3:0] = 0 is GPIO. */
struct pad {
	const char *name;
	unsigned out, dir, bit, mux;
};
static const struct pad L01 = { "L01", 0x054, 0x058, 1, 0x4a1 }; /* lcd-backlight-gpios-rtos <0x01 0>: 1 = on */
static const struct pad T04 = { "T04", 0x354, 0x358, 4, 0x564 }; /* lcd-power-gpios-rtos <0x64 1>: 0 = powered */
static const struct pad T05 = { "T05", 0x354, 0x358, 5, 0x565 }; /* amplifier enable: 1 = on */

static int pad_ok(const struct pad *p)
{
	return (rb(sys, p->mux) & 15) == 0 && (R(sys, p->dir) >> p->bit & 1);
}
static int pad_get(const struct pad *p) { return R(sys, p->out) >> p->bit & 1; }
static void pad_set(const struct pad *p, int v)
{
	uint32_t w = R(sys, p->out);
	R(sys, p->out) = v ? w | (1u << p->bit) : w & ~(1u << p->bit);
}
static int pad_level(const struct pad *p) { return pad_ok(p) ? pad_get(p) : -1; } /* -1: not a GPIO output */

/* PWM0 on T00 as the loader routes it for the light (PWM_FAN_LED_THERMAL.md, lamp.c) */
static int pwm_ok(void)
{
	return !(R(sys, GATE0) & GATE_APB) && (rb(sys, 0x560) & 15) == 4 &&
	       (R(apb, PWM_CTRL) >> 16) == 0xc001 && (rb(apb, PWM_CH0) & 0x90) == 0x80;
}

/* the display engine (DE_VIDEO_PLANE.md; luxcast/vplane.h vp_off, vp_graphics) */
static int de_plane(void) { return R(de, 0x190) >> 21 & 1; }
static int de_gfx(void) { return R(de, 0x300) & 1; }
static void de_plane_set(int on)
{
	uint32_t c = R(de, 0x190);
	R(de, 0x190) = c | 1; /* hold: shadow -> active at the next vsync after release */
	c = on ? c | (1u << 21) : c & ~(1u << 21);
	R(de, 0x190) = c | 1;
	R(de, 0x190) = c & ~1u;
}
static void de_gfx_set(int on)
{
	R(de, 0x350) = R(de, 0x350) | 1;
	R(de, 0x300) = on ? R(de, 0x300) | 1 : R(de, 0x300) & ~1u;
	R(de, 0x350) = R(de, 0x350) & ~1u;
}

/* ---------------------------------------------------------------- the companion (ttyS1)
 * Frame ac 69 size16 id cmd len payload sum16 (AC6955F.md 1-2); the chip answers a command
 * with the 9-byte ACK ac 69 09 00 00 00 00 1e 01. vf-play and the receivers use the same
 * port; one write() is one frame, so frames do not interleave. A reply another reader took
 * first only costs a resend (C6 and C7 are idempotent). 1 = acknowledged, 0 = no ACK seen. */
#ifdef LUXPOWER_HOST
static int companion(uint8_t cmd, uint8_t value)
{
	FILE *f = fopen(path("/companion.log"), "a");
	if (f) {
		fprintf(f, "%02X=%d\n", cmd, value);
		fclose(f);
	}
	return 1;
}
#else
static int tty = -2;
static int companion(uint8_t cmd, uint8_t value)
{
	static const uint8_t ack[9] = { 0xac, 0x69, 0x09, 0, 0, 0, 0, 0x1e, 0x01 };
	uint8_t f[10] = { 0xac, 0x69, 10, 0, 0, cmd, 1, value, 0, 0 };
	unsigned sum = 0, i;
	int tries;

	if (tty == -2) {
		struct termios t;
		tty = open("/dev/ttyS1", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
		if (tty >= 0 && !tcgetattr(tty, &t)) {
			cfmakeraw(&t);
			t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS | HUPCL);
			t.c_cflag |= CS8 | CLOCAL | CREAD;
			cfsetispeed(&t, B115200);
			cfsetospeed(&t, B115200);
			if (tcsetattr(tty, TCSANOW, &t)) {
				close(tty);
				tty = -1;
			}
		} else if (tty >= 0) {
			close(tty);
			tty = -1;
		}
		if (tty < 0)
			perror("luxpower: /dev/ttyS1");
		else
			tcflush(tty, TCIFLUSH);	/* (old replies) */
	}
	if (tty < 0)
		return 0;
	for (i = 0; i < 8; i++)
		sum += f[i];
	f[8] = (uint8_t)sum;
	f[9] = (uint8_t)(sum >> 8);
	for (tries = 0; tries < 3; tries++) {
		uint8_t buf[96];
		size_t have = 0;
		uint32_t t0 = now_ms();

		if (write(tty, f, sizeof(f)) != (ssize_t)sizeof(f))
			return 0;
		while ((int32_t)(now_ms() - t0) < 150) {
			struct pollfd p = { tty, POLLIN, 0 };
			ssize_t n;

			if (poll(&p, 1, 20) <= 0)
				continue;
			n = read(tty, buf + have, sizeof(buf) - have);
			if (n <= 0)
				continue;
			have += (size_t)n;
			for (i = 0; i + sizeof(ack) <= have; i++)
				if (!memcmp(buf + i, ack, sizeof(ack)))
					return 1;
			if (have > sizeof(buf) - 16) { /* keep the tail: an ACK may straddle */
				memmove(buf, buf + have - 8, 8);
				have = 8;
			}
		}
	}
	return 0;
}
#endif

static const char *acked(int ok) { return ok ? "acknowledged" : "NOT acknowledged"; }

/* Does a program have the speaker open (ALSA playback device)? Then it was playing, and the
 * amplifier is unmuted on wake; otherwise it stays muted (the next player unmutes it itself:
 * vf-play and the receivers send C7 = 0 when they start). */
static int pcm_open(void)
{
#ifdef LUXPOWER_HOST
	return !access(path("/pcm-open"), F_OK);
#else
	DIR *proc = opendir("/proc");
	struct dirent *p;
	int found = 0;

	while (proc && !found && (p = readdir(proc))) {
		char dir[64], link[300], target[64];
		DIR *fds;
		struct dirent *f;

		if (p->d_name[0] < '1' || p->d_name[0] > '9' || atoi(p->d_name) == (int)getpid())
			continue;
		snprintf(dir, sizeof(dir), "/proc/%s/fd", p->d_name);
		if (!(fds = opendir(dir)))
			continue;
		while (!found && (f = readdir(fds))) {
			ssize_t n;
			snprintf(link, sizeof(link), "%s/%s", dir, f->d_name);
			n = readlink(link, target, sizeof(target) - 1);
			if (n > 0) {
				target[n] = 0;
				found = !strcmp(target, "/dev/snd/pcmC0D0p");
			}
		}
		closedir(fds);
	}
	if (proc)
		closedir(proc);
	return found;
#endif
}

/* ---------------------------------------------------------------- what sleep changed */
struct state {
	int asleep;
	long pwm, dark_pwm; /* -1: not touched */
	int l01, t04, t05;  /* the level before, -1: not touched */
	int plane, gfx;     /* the layers before, -1: not touched */
	int c6, c7;         /* sent (and whether it was acknowledged): -1 not sent */
};

static void state_clear(struct state *s)
{
	*s = (struct state){ 0, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
}

static int state_read(struct state *s)
{
	FILE *f = fopen(path(STATE), "re");
	char line[96], k[24];
	long v;

	state_clear(s);
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, " %23[a-z0-9_] = %li", k, &v) == 2) {
			if (!strcmp(k, "asleep")) s->asleep = (int)v;
			else if (!strcmp(k, "pwm")) s->pwm = v;
			else if (!strcmp(k, "dark_pwm")) s->dark_pwm = v;
			else if (!strcmp(k, "l01")) s->l01 = (int)v;
			else if (!strcmp(k, "t04")) s->t04 = (int)v;
			else if (!strcmp(k, "t05")) s->t05 = (int)v;
			else if (!strcmp(k, "plane")) s->plane = (int)v;
			else if (!strcmp(k, "gfx")) s->gfx = (int)v;
			else if (!strcmp(k, "c6")) s->c6 = (int)v;
			else if (!strcmp(k, "c7")) s->c7 = (int)v;
		}
	fclose(f);
	return 1;
}

static int state_write(const struct state *s)
{
	char tmp[600];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.tmp", path(STATE));
	if (!(f = fopen(tmp, "we")))
		return -1;
	fprintf(f, "# luxpower: what sleep changed; luxpower wake puts it back\n"
		   "asleep=%d\npwm=%ld\ndark_pwm=%ld\nl01=%d\nt04=%d\nt05=%d\nplane=%d\ngfx=%d\nc6=%d\nc7=%d\n",
		s->asleep, s->pwm, s->dark_pwm, s->l01, s->t04, s->t05, s->plane, s->gfx, s->c6, s->c7);
	if (fclose(f) || rename(tmp, path(STATE)))
		return -1;
	return 0;
}

/* ---------------------------------------------------------------- sleep, wake, off */
static int do_sleep(int panel)
{
	struct state s;
	int had = state_read(&s) && s.asleep;

	if (!had) {
		/* 1. the light's dimming input: PWM0 high counter 0, the period unchanged */
		if (pwm_ok()) {
			uint32_t w = R(apb, PWM_DUTY), total = (w >> 16) + (w & 0xffff);
			s.pwm = w;
			s.dark_pwm = total;
			R(apb, PWM_DUTY) = total;
			say("light: PWM0 %08lx -> %08x\n", s.pwm, R(apb, PWM_DUTY));
		} else
			say("light: PWM0 not routed as the loader left it: left alone\n");
		/* 2. the LED driver's enable (companion PC7) */
		s.c6 = companion(0xc6, 0);
		say("light: companion C6=0 %s\n", acked(s.c6));
		/* 3. the GPIO backlight line */
		if (pad_ok(&L01)) {
			s.l01 = pad_get(&L01);
			pad_set(&L01, 0);
		}
		say("light: L01 %d -> %d\n", s.l01, pad_level(&L01));
	}
	/* 4. the panel supply: only for power off (or --panel), Linux cannot repeat the loader's panel SPI init */
	if (panel && s.t04 < 0 && pad_ok(&T04)) {
		s.t04 = pad_get(&T04);
		pad_set(&T04, 1);
		say("panel: T04 %d -> %d (supply off)\n", s.t04, pad_get(&T04));
	}
	if (!had) {
		/* 5. the picture: graphics layer and video plane */
		s.gfx = de_gfx();
		s.plane = de_plane();
		if (s.gfx)
			de_gfx_set(0);
		if (s.plane)
			de_plane_set(0);
		say("picture: graphics %d -> %d, plane %d -> %d\n", s.gfx, de_gfx(), s.plane, de_plane());
		/* 6. sound: mute, 200 ms, amplifier off (the vendor's order and delay) */
		s.c7 = companion(0xc7, 1);
		msleep(200);
		if (pad_ok(&T05)) {
			s.t05 = pad_get(&T05);
			pad_set(&T05, 0);
		}
		say("sound: companion C7=1 %s, T05 %d -> %d\n", acked(s.c7), s.t05, pad_level(&T05));
		s.asleep = 1;
	}
	if (state_write(&s)) {
		perror("luxpower: " STATE);
		return 1;
	}
	return 0;
}

/* the lamp level LuxMenu saved (5..100 %), else 100 */
static int lamp_percent(void)
{
	FILE *f = fopen(path(LAMP_PREF), "re");
	int v = 100;
	if (f) {
		if (fscanf(f, "%d", &v) != 1 || v < 5 || v > 100)
			v = 100;
		fclose(f);
	}
	return v;
}

static int do_wake(void)
{
	struct state s;
	uint32_t amp_t;
	int c6, c7 = -1;

	if (!state_read(&s) || !s.asleep) {
		/* nothing recorded (a sleep that crashed, or none): the loader's run state */
		state_clear(&s);
		s.l01 = 1;
		s.t05 = 1;
		s.t04 = pad_ok(&T04) && pad_get(&T04) ? 0 : -1;
		if (pwm_ok() && !(R(apb, PWM_DUTY) >> 16)) {
			uint32_t total = R(apb, PWM_DUTY) & 0xffff, hi;
			if (total) {
				hi = (total * (uint32_t)lamp_percent() + 50) / 100;
				s.dark_pwm = R(apb, PWM_DUTY);
				s.pwm = (long)(hi << 16 | (total - hi));
			}
		}
		say("wake: no record of a sleep, restoring the run state\n");
	}
	/* 1. the amplifier back on, still muted */
	if (s.t05 >= 0 && pad_ok(&T05))
		pad_set(&T05, s.t05);
	amp_t = now_ms();
	/* 2. the panel supply, if sleep (or off) cut it */
	if (s.t04 >= 0 && pad_ok(&T04)) {
		pad_set(&T04, s.t04);
		msleep(50);
	}
	/* 3. the GPIO backlight line */
	if (s.l01 >= 0 && pad_ok(&L01))
		pad_set(&L01, s.l01);
	/* 4. the picture, unless someone has drawn since (the menu reclaiming the screen) */
	if (!de_gfx() && !de_plane()) {
		if (s.plane > 0)
			de_plane_set(1);
		if (s.gfx > 0)
			de_gfx_set(1);
	}
	/* 5. the light's dimming input, unless its owner changed it meanwhile */
	if (s.pwm >= 0 && pwm_ok() && R(apb, PWM_DUTY) == (uint32_t)s.dark_pwm)
		R(apb, PWM_DUTY) = (uint32_t)s.pwm;
	/* 6. unmute after the amplifier has settled, if something is playing */
	{
		int left = 200 - (int)(now_ms() - amp_t);
		if (left > 0)
			msleep(left);
	}
	if (pcm_open())
		c7 = companion(0xc7, 0);
	/* 7. the LED driver last */
	c6 = companion(0xc6, 1);
	say("wake: T05=%d T04=%d L01=%d graphics=%d plane=%d PWM0=%08x C7=0 %s, C6=1 %s\n",
	    pad_level(&T05), pad_level(&T04), pad_level(&L01), de_gfx(), de_plane(), R(apb, PWM_DUTY),
	    c7 < 0 ? "not needed" : acked(c7), acked(c6));
	unlink(path(STATE));
	return 0;
}

static int do_status(void)
{
	struct state s;
	uint32_t w = R(apb, PWM_DUTY);
	unsigned hi = w >> 16, lo = w & 0xffff;

	printf("PWM0 %08x (%s, duty %u%%)\n", w, pwm_ok() ? "routed" : "NOT routed",
	       hi + lo ? (hi * 100 + (hi + lo) / 2) / (hi + lo) : 0);
	printf("L01 %d (%s), GPIO backlight: 1 = on\n", pad_get(&L01), pad_ok(&L01) ? "GPIO out" : "NOT a GPIO output");
	printf("T04 %d (%s), panel supply: 0 = powered\n", pad_get(&T04), pad_ok(&T04) ? "GPIO out" : "NOT a GPIO output");
	printf("T05 %d (%s), amplifier enable: 1 = on\n", pad_get(&T05), pad_ok(&T05) ? "GPIO out" : "NOT a GPIO output");
	printf("graphics layer %d, video plane %d\n", de_gfx(), de_plane());
	if (!(R(sys, GATE0) & (GATE_ADC | GATE_APB)))
		printf("SAR ADC channel 0: %u\n", rb(apb, ADC_CH0));
	if (state_read(&s))
		printf("%s: asleep=%d pwm=%#lx l01=%d t04=%d t05=%d plane=%d gfx=%d c6=%d c7=%d\n", STATE, s.asleep,
		       (unsigned long)s.pwm, s.l01, s.t04, s.t05, s.plane, s.gfx, s.c6, s.c7);
	return 0;
}

/* ---------------------------------------------------------------- the panel keys
 * SAR ADC channel 0 (ADC_KEYS.md): the loader has initialised it and leaves it converting; the
 * key ladder idles at 1890 mV, each key pulls it into one window of the DT's key-adc@0 map.
 * Levels are scaled by the idle reading (the vendor's dynamic calibration in short): mV =
 * raw * 1890 / idle. A key counts after two equal samples in a row (80 ms at 25 Hz). */
#define PANEL_MS 40
static const struct {
	int lo, hi, code;
	const char *name;
} win[] = {
	{ 0, 100, KEY_POWER, "POWER" },   { 201, 485, KEY_OK, "OK" },     { 486, 774, KEY_EXIT, "EXIT" },
	{ 775, 1040, KEY_RIGHT, "RIGHT" }, { 1041, 1350, KEY_MENU, "MENU" }, { 1351, 1550, KEY_LEFT, "LEFT" },
};
#define NWIN (int)(sizeof(win) / sizeof(win[0]))

static volatile sig_atomic_t stop;
static void on_stop(int s) { (void)s; stop = 1; }

#ifdef LUXPOWER_HOST
static FILE *samples;
static int adc_read(void)
{
	int v;
	if (!samples)
		samples = fopen(path("/adc.txt"), "re");
	if (!samples || fscanf(samples, "%d", &v) != 1)
		return -2; /* the end of the recording */
	return v;
}
#else
static int adc_read(void)
{
	if (R(sys, GATE0) & (GATE_ADC | GATE_APB))
		return -1; /* SAR ADC or south-bridge clock gated: no reading */
	return rb(apb, ADC_CH0);
}
#endif

static int window_of(int mv)
{
	int i;
	for (i = 0; i < NWIN; i++)
		if (mv >= win[i].lo && mv <= win[i].hi)
			return i;
	return -1;
}

static int ui = -1;
static void emit(int type, int code, int value)
{
#ifdef LUXPOWER_HOST
	if (type == EV_KEY)
		printf("key %d %d\n", code, value);
	(void)ui;
#else
	struct input_event ev;
	memset(&ev, 0, sizeof(ev));
	ev.type = (unsigned short)type;
	ev.code = (unsigned short)code;
	ev.value = value;
	if (ui >= 0 && write(ui, &ev, sizeof(ev)) < 0) {
		close(ui); /* (uinput went away: made again below) */
		ui = -1;
	}
#endif
}

static int uinput_make(void)
{
#ifdef LUXPOWER_HOST
	ui = 1;
	return 0;
#else
	struct uinput_setup us;
	int i;

	ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (ui < 0)
		return -1;
	ioctl(ui, UI_SET_EVBIT, EV_KEY);
	ioctl(ui, UI_SET_EVBIT, EV_REP);
	for (i = 0; i < NWIN; i++)
		ioctl(ui, UI_SET_KEYBIT, win[i].code);
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_HOST;
	us.id.vendor = 0x4c58; /* "LX", as luxremote */
	us.id.product = 0x5300;
	us.id.version = 1;
	snprintf(us.name, sizeof(us.name), "LuxMIPS panel keys");
	if (ioctl(ui, UI_DEV_SETUP, &us) || ioctl(ui, UI_DEV_CREATE)) {
		close(ui);
		ui = -1;
		return -1;
	}
	emit(EV_REP, REP_DELAY, 500); /* as rc-core repeats the remote */
	emit(EV_REP, REP_PERIOD, 125);
	return 0;
#endif
}

static int do_panel(int watch)
{
	int idle = 0, cand = -2, count = 0, cur = -1, last_raw = -1, tries = 0, held_msg = 0, idle_n = 0, idle_sum = 0;
	struct timespec next;
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_stop;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	setvbuf(stdout, NULL, _IOLBF, 0);
	clock_gettime(CLOCK_MONOTONIC, &next);
	while (!stop) {
		int raw = adc_read(), mv, w;

		if (raw == -2)
			break;
		if (!watch && ui < 0 && (tries++ % 50) == 0 && uinput_make() == 0)	/* (uinput.ko may load later) */
			fprintf(stderr, "luxpower panel: input device \"LuxMIPS panel keys\" ready\n");
		if (raw >= 0 && !idle) {
			/* the first reading above the top window is the idle level (a held key would read low) */
			if (raw >= 200)
				idle = raw;
			else if (!held_msg++)
				fprintf(stderr, "luxpower panel: a key seems held at start (raw %d): waiting\n", raw);
		}
		if (raw >= 0 && idle) {
			mv = raw * 1890 / idle;
			w = window_of(mv);
			if (mv > 1700) { /* idle: follow the ladder's slow drift (supply, temperature) */
				idle_sum += raw;
				if (++idle_n >= 64) {
					idle = (idle * 3 + (idle_sum + 32) / 64 + 2) / 4;
					idle_n = idle_sum = 0;
				}
			}
			if (watch && raw != last_raw)
				printf("raw %3d  %4d mV  %s\n", raw, mv, w >= 0 ? win[w].name : mv > 1550 ? "idle" : "-");
			last_raw = raw;
			if (w == cand)
				count++;
			else {
				cand = w;
				count = 1;
			}
			if (count == 2 && cand != cur) {
				if (cur >= 0 && !watch) {
					emit(EV_KEY, win[cur].code, 0);
					emit(EV_SYN, SYN_REPORT, 0);
				}
				if (cand >= 0) {
					fprintf(stderr, "luxpower panel: %s (raw %d, %d mV, idle %d)\n", win[cand].name, raw, mv, idle);
					if (!watch) {
						emit(EV_KEY, win[cand].code, 1);
						emit(EV_SYN, SYN_REPORT, 0);
					}
				}
				cur = cand;
			}
		}
#ifndef LUXPOWER_HOST
		next.tv_nsec += PANEL_MS * 1000000L;
		if (next.tv_nsec >= 1000000000L) {
			next.tv_sec++;
			next.tv_nsec -= 1000000000L;
		}
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR && !stop)
			;
#endif
	}
	if (cur >= 0 && !watch) {
		emit(EV_KEY, win[cur].code, 0);
		emit(EV_SYN, SYN_REPORT, 0);
	}
#ifndef LUXPOWER_HOST
	if (ui >= 0) {
		ioctl(ui, UI_DEV_DESTROY);
		close(ui);
	}
#endif
	return 0;
}

/* ---------------------------------------------------------------- */
static int usage(void)
{
	fprintf(stderr, "usage: luxpower sleep [--panel] | wake | off | poweroff | status | panel [--watch]\n");
	return 2;
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "";
	int writable = strcmp(cmd, "status") && strcmp(cmd, "panel"), i, panel = 0, watch = 0;

	for (i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--panel"))
			panel = 1;
		else if (!strcmp(argv[i], "--watch"))
			watch = 1;
		else if (!strcmp(argv[i], "-q"))
			verbose = 0;
		else
			return usage();
	}
	if (!*cmd || !strcmp(cmd, "-h") || !strcmp(cmd, "--help"))
		return usage();
#ifdef LUXPOWER_HOST
	snprintf(root, sizeof(root), "%s", getenv("LUXPOWER_ROOT") ? getenv("LUXPOWER_ROOT") : ".");
#endif
	if (map_registers(writable))
		return 1;
	if (!strcmp(cmd, "sleep"))
		return do_sleep(panel);
	if (!strcmp(cmd, "wake"))
		return do_wake();
	if (!strcmp(cmd, "off") || !strcmp(cmd, "poweroff")) {
		int rc = do_sleep(1);
		if (strcmp(cmd, "poweroff"))
			return rc;
		sync();
#ifdef LUXPOWER_HOST
		printf("would run /sbin/poweroff\n");
		return rc;
#else
		execl("/sbin/poweroff", "poweroff", (char *)NULL);
		perror("luxpower: /sbin/poweroff");
		return 1;
#endif
	}
	if (!strcmp(cmd, "status"))
		return do_status();
	if (!strcmp(cmd, "panel"))
		return do_panel(watch);
	return usage();
}
