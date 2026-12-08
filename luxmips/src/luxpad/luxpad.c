/* SPDX-License-Identifier: GPL-2.0-only */
/* luxpad: controller setup for LuxMIPS. Shows a drawing of the controller with the next control
 * pulsing in amber and a one-line instruction; whatever the person presses is recorded, so nobody
 * has to know what "L1" or "Options" means. Writes
 * /var/lib/luxmips/pad-VVVV-PPPP.map ("name key|abs code [sign]"; ../luxpadmap.h reads it and
 * names the file for a controller on another driver than hid-generic) and prints it.
 *   luxpad [ASSETS]    default /usr/share/luxmips/luxpad.dat (made by mkassets.py); the lines in the
 *                      system language come from luxpad-lang/<code>.lpt next to it (load_lang())
 * Draws on the 1280x720x32 console framebuffer (rows bottom-up: the panel is upside down) with
 * the text console put into KD_GRAPHICS; the remote's BACK leaves. */
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../luxpadmap.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

#define SW 1280
#define SH 720
#define IMG_X 260
#define IMG_Y 110
#define AMBER 0xffb428u
#define GREEN 0x7bc15du

#define MAXSTEPS 32

struct mask { int w, h; const uint8_t *a; };
struct step { int x, y, r, kind; char name[17]; struct mask text; int type, code, sign, done; };

static uint32_t *fbm, *base, *canvas;
static int ttyfd = -1;
static const uint8_t *img; static int img_w, img_h;
static struct mask title, done_text, footer;
static struct step steps[MAXSTEPS];
static int nsteps;

static uint32_t now_ms(void)	/* integer: a double here cost the 74Kc (no FPU) kernel FPU emulation */
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);
}

static void restore(void)
{
	if (fbm)
		memset(fbm, 0, SW * SH * 4);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_TEXT);	/* the console repaints itself */
}
static void on_signal(int s) { restore(); signal(s, SIG_DFL); raise(s); }

static void blend(uint32_t *buf, int x, int y, uint32_t col, int a)
{
	uint32_t d;
	int r, g, b;

	if (x < 0 || y < 0 || x >= SW || y >= SH || a <= 0)
		return;
	d = buf[y * SW + x];
	if (a > 255) a = 255;
	r = (((d >> 16) & 255) * (255 - a) + ((col >> 16) & 255) * a) / 255;
	g = (((d >> 8) & 255) * (255 - a) + ((col >> 8) & 255) * a) / 255;
	b = ((d & 255) * (255 - a) + (col & 255) * a) / 255;
	buf[y * SW + x] = 0xff000000u | r << 16 | g << 8 | b;
}

static void text(uint32_t *buf, const struct mask *m, int cx, int y, uint32_t col)	/* centred at cx */
{
	int x0 = cx - m->w / 2, i, j;

	for (j = 0; j < m->h; j++)
		for (i = 0; i < m->w; i++)
			blend(buf, x0 + i, y + j, col, m->a[j * m->w + i]);
}

static unsigned isqrt(unsigned v)		/* integer square root: the 74Kc has no FPU */
{
	unsigned r = 0, bit = 1u << 30;

	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return r;
}

/* anti-aliased ring, radius r16 and width w16 in 1/16 pixel, integer only */
static void ring(uint32_t *buf, int cx, int cy, int r16, int w16, uint32_t col, int alpha)
{
	int R = (r16 + w16) / 16 + 2, x, y;
	int in16 = r16 - w16 / 2 - 16, in2 = in16 > 0 ? (in16 / 16) * (in16 / 16) : 0;

	for (y = -R; y <= R; y++)
		for (x = -R; x <= R; x++) {
			int d2 = x * x + y * y, dist16, cov;

			if (d2 < in2 || d2 > R * R)
				continue;
			dist16 = (int)isqrt((unsigned)d2 * 256);
			cov = w16 / 2 + 8 - (dist16 > r16 ? dist16 - r16 : r16 - dist16);
			if (cov > 0)
				blend(buf, cx + x, cy + y, col, alpha * (cov > 16 ? 16 : cov) / 16);
		}
}

static void dot(uint32_t *buf, int cx, int cy, int r, uint32_t col)
{
	int x, y;

	for (y = -r; y <= r; y++)
		for (x = -r; x <= r; x++)
			if (x * x + y * y <= r * r)
				blend(buf, cx + x, cy + y, col, 255);
}

static void present(int x0, int y0, int w, int h)	/* canvas -> framebuffer, bottom-up */
{
	int y;

	if (x0 < 0) { w += x0; x0 = 0; }
	if (y0 < 0) { h += y0; y0 = 0; }
	if (x0 + w > SW) w = SW - x0;
	if (y0 + h > SH) h = SH - y0;
	for (y = y0; y < y0 + h; y++)
		memcpy(&fbm[(SH - 1 - y) * SW + x0], &canvas[y * SW + x0], (size_t)w * 4);
}

static void compose_base(int cur)
{
	int x, y, i;

	for (i = 0; i < SW * SH; i++)
		base[i] = 0xff0c0e10u;			/* Ashen Ember, the console's background */
	for (y = 0; y < img_h; y++)
		for (x = 0; x < img_w; x++) {
			const uint8_t *p = img + 4 * (y * img_w + x);

			blend(base, IMG_X + x, IMG_Y + y, p[2] << 16 | p[1] << 8 | p[0], p[3]);
		}
	text(base, &title, SW / 2, 34, 0xf5f3ef);
	for (i = 0; i < nsteps; i++) {
		if (steps[i].done)
			dot(base, IMG_X + steps[i].x, IMG_Y + steps[i].y, 6, GREEN);
		dot(base, SW / 2 - (nsteps - 1) * 14 + i * 28, 650, i == cur ? 7 : 5,
		    steps[i].done ? GREEN : i == cur ? AMBER : 0x3a3c40);
	}
	if (cur < nsteps)
		text(base, &steps[cur].text, SW / 2, 568, 0xf5f3ef);
	else
		text(base, &done_text, SW / 2, 568, GREEN);
	text(base, &footer, SW / 2, 678, 0x8a8c90);
	memcpy(canvas, base, SW * SH * 4);
	present(0, 0, SW, SH);
}

/* luxpad.dat (mkassets.py): "LPD1", the block count, then 'I' (the drawing), 'T' (text lines:
 * title, done, footer, then one per step) and 'S' (steps) blocks. Each block is checked against
 * the file's size and the step table's: a cut or damaged file is refused, not read past. */
static int load(const char *path)
{
	struct stat st;
	uint8_t *d;
	int fd = open(path, O_RDONLY), n, i, texts = 0;
	size_t o = 8, size;

	if (fd < 0 || fstat(fd, &st))
		return -1;
	size = (size_t)st.st_size;
	d = size >= 8 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	if (d == MAP_FAILED || memcmp(d, "LPD1", 4))
		return -1;
	n = d[4] | d[5] << 8;
	for (i = 0; i < n; i++) {
		char k;
		int w, h;

		if (size - o < 5)
			return -1;
		k = d[o];
		w = d[o + 1] | d[o + 2] << 8;
		h = d[o + 3] | d[o + 4] << 8;
		if (k == 'I') {
			if ((size_t)w * h * 4 > size - o - 5)
				return -1;
			img = d + o + 5; img_w = w; img_h = h;
			o += 5 + (size_t)w * h * 4;
		} else if (k == 'T') {
			struct mask m = { w, h, d + o + 5 };

			if ((size_t)w * h > size - o - 5 || (texts >= 3 && nsteps >= MAXSTEPS))
				return -1;
			if (texts == 0) title = m;
			else if (texts == 1) done_text = m;
			else if (texts == 2) footer = m;
			else steps[nsteps].text = m;
			texts++;
			o += 5 + (size_t)w * h;
		} else if (k == 'S') {
			struct step *s;

			if (size - o < 9 + 16 || nsteps >= MAXSTEPS)
				return -1;
			s = &steps[nsteps++];
			s->x = w; s->y = h; s->r = d[o + 5] | d[o + 6] << 8; s->kind = d[o + 7] | d[o + 8] << 8;
			memcpy(s->name, d + o + 9, 16);
			o += 9 + 16;
		} else {
			return -1;
		}
	}
	return nsteps ? 0 : -1;
}

/* one line of a language pack (mkassets.py rle()), decoded into a mask of its own; 0, or -1 when the
 * data runs out or a run passes the end of a row */
static int unrle(const uint8_t *p, const uint8_t *end, int w, int h, uint8_t *out)
{
	int y, x, n, b;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x += n) {
			if (p >= end)
				return -1;
			b = *p++;
			n = b < 64 ? b + 1 : b < 128 ? b - 63 : b - 127;
			if (x + n > w || (b >= 128 && end - p < n))
				return -1;
			if (b < 128)
				memset(out + y * w + x, b < 64 ? 0 : 255, (size_t)n);
			else {
				memcpy(out + y * w + x, p, (size_t)n);
				p += n;
			}
		}
	return 0;
}

/* The lines in the system language (luxi18n.h: LuxMenu's choice): luxpad-lang/<code>.lpt next to
 * the assets, decoded once (about 600 KB while luxpad runs). English, no pack or a damaged one:
 * the English lines of luxpad.dat stay. */
static void load_lang(const char *assets)
{
	struct mask m[3 + MAXSTEPS];
	const char *slash = strrchr(assets, '/');
	char path[400];
	uint8_t *d = NULL;
	FILE *f;
	long size;
	size_t o = 8;
	int n, i, k = 0;

	lx_i18n_open("luxpad");
	if (!strcmp(lx_lang(), "en"))
		return;
	snprintf(path, sizeof(path), "%.*sluxpad-lang/%s.lpt", slash ? (int)(slash - assets + 1) : 0, assets, lx_lang());
	if (!(f = fopen(path, "rb")))
		return;
	if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 8 && size < (16 << 20) && !fseek(f, 0, SEEK_SET) &&
	    (d = malloc((size_t)size)) && fread(d, 1, (size_t)size, f) == (size_t)size && !memcmp(d, "LPT1", 4) &&
	    (n = d[4] | d[5] << 8) == 3 + nsteps) {
		for (k = 0; k < n; k++) {
			uint32_t len;

			if ((size_t)size - o < 9 || d[o] != 'R')
				break;
			m[k].w = d[o + 1] | d[o + 2] << 8;
			m[k].h = d[o + 3] | d[o + 4] << 8;
			len = d[o + 5] | d[o + 6] << 8 | d[o + 7] << 16 | (uint32_t)d[o + 8] << 24;
			o += 9;
			if (len > (size_t)size - o || !(m[k].a = malloc((size_t)m[k].w * m[k].h + 1)))
				break;
			if (unrle(d + o, d + o + len, m[k].w, m[k].h, (uint8_t *)m[k].a)) {
				free((void *)m[k].a);
				break;
			}
			o += len;
		}
		if (k == n) {
			title = m[0]; done_text = m[1]; footer = m[2];
			for (i = 0; i < nsteps; i++)
				steps[i].text = m[3 + i];
		} else
			for (i = 0; i < k; i++)
				free((void *)m[i].a);
	}
	fclose(f);
	free(d);
}

/* Every input device but a controller's motion sensor, into pf. The first controller is
 * grabbed and its identity read (it names the map file); a controller's separate "Touchpad"
 * device (hid-playstation) sets touch_dev. Returns how many are open. */
static int open_inputs(struct pollfd *pf, int max, int *pad, struct luxpad_map *padmap, int *touch_dev)
{
	struct dirent *de;
	char path[300];
	DIR *dir = opendir("/dev/input");
	int npf = 0;

	*pad = -1;
	*touch_dev = 0;
	while (dir && (de = readdir(dir)) && npf < max) {
		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		pf[npf].fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);	/* the loop in main drains each device */
		pf[npf].events = POLLIN;
		if (pf[npf].fd < 0)
			continue;
		if (luxpad_is_motion_sensor(pf[npf].fd)) {	/* a controller's accelerometer: never a control */
			close(pf[npf].fd);
			continue;
		}
		if (*pad < 0 && luxpad_is_gamepad(pf[npf].fd)) {
			*pad = npf;
			luxpad_map_load(pf[npf].fd, padmap);	/* for its identity: the file name in save_map() */
			ioctl(pf[npf].fd, EVIOCGRAB, 1);
		} else if (luxpad_is_pad_touchpad(pf[npf].fd)) {
			*touch_dev = 1;		/* hid-playstation: the touchpad click is this device's */
		}
		npf++;
	}
	return npf;
}

/* the pulsing ring around step s, ms into the animation: only its box is redrawn */
static void draw_pulse(const struct step *s, uint32_t ms)
{
	int cx = IMG_X + s->x, cy = IMG_Y + s->y, R = s->r + 18, y;
	int x0 = cx - R < 0 ? 0 : cx - R, x1 = cx + R >= SW ? SW - 1 : cx + R;
	int t = (int)(ms % 800), pulse = t < 400 ? t * 64 / 400 : (800 - t) * 64 / 400;	/* triangle wave 0..64, 0.8 s */

	for (y = cy - R; y <= cy + R; y++)
		if (y >= 0 && y < SH)
			memcpy(&canvas[y * SW + x0], &base[y * SW + x0], (size_t)(x1 - x0 + 1) * 4);
	ring(canvas, cx, cy, (s->r + 4) * 16 + pulse * 6 * 16 / 64, 4 * 16, AMBER, 140 + 115 * pulse / 64);
	present(cx - R, cy - R, 2 * R + 1, 2 * R + 1);
}

/* An event of the controller while step cur waits: 1 when it records the step. A key step takes
 * a press no earlier step has; an axis step takes a stick or D-pad pushed to its end (not a
 * trigger, not an axis an earlier step has), once the axis recorded before it is back near its
 * centre. */
static struct input_absinfo pad_abs[ABS_HAT0Y + 1];	/* the controller's ranges and rest positions */
static int waiting_center;				/* the axis recorded last + 1, until it is back near its centre */

static int record(int cur, const struct input_event *ev)
{
	struct step *s = &steps[cur];
	int j;

	if (s->kind == 0 && ev->type == EV_KEY && ev->value == 1) {
		for (j = 0; j < cur; j++)
			if (steps[j].type == EV_KEY && steps[j].code == ev->code)
				return 0;
		s->type = EV_KEY; s->code = ev->code; s->done = 1;
		return 1;
	}
	if (s->kind == 1 && ev->type == EV_ABS && ev->code <= ABS_HAT0Y) {
		const struct input_absinfo *a = &pad_abs[ev->code];
		int half = (a->maximum - a->minimum) / 2, mid = (a->maximum + a->minimum + 1) / 2;
		int dev = half ? (ev->value - mid) * 100 / half : 0;

		if (a->maximum > 1 && (a->value - a->minimum) * 4 < a->maximum - a->minimum)
			return 0;		/* rests at its low end: trigger travel, not a stick */
		if (waiting_center) {		/* the last stick must come back first */
			if (ev->code == waiting_center - 1 && dev < 30 && dev > -30 && !(a->maximum == 1 && ev->value))
				waiting_center = 0;
			return 0;
		}
		for (j = 0; j < cur; j++)
			if (steps[j].type == EV_ABS && steps[j].code == ev->code)
				return 0;
		if (dev > 70 || dev < -70 || (a->maximum == 1 && ev->value)) {
			s->type = EV_ABS; s->code = ev->code; s->sign = dev < 0 || ev->value < 0 ? -1 : 1; s->done = 1;
			waiting_center = ev->code + 1;
			return 1;
		}
	}
	return 0;
}

/* the map file ("name key|abs code sign" per step), named by ../luxpadmap.h */
static int save_map(const struct luxpad_map *padmap)
{
	char mapfile[128];
	FILE *f;
	int i;

	mkdir(LUXPAD_MAP_DIR, 0755);
	luxpad_map_path(padmap, mapfile, sizeof(mapfile));
	f = fopen(mapfile, "w");
	for (i = 0; f && i < nsteps; i++)
		fprintf(f, "%s %s %d %d\n", steps[i].name, steps[i].type == EV_KEY ? "key" : "abs", steps[i].code, steps[i].sign);
	if (!f || fclose(f)) {			/* fclose flushes: a full disk shows up here */
		fprintf(stderr, "luxpad: cannot write %s\n", mapfile);
		sleep(3);
		return 1;
	}
	printf("saved %s\n", mapfile);
	sleep(3);
	return 0;
}

int main(int argc, char **argv)
{
	struct pollfd pf[16];
	int npf, pad, cur = 0, i, fbfd, touch_dev;
	struct fb_var_screeninfo v;
	struct luxpad_map padmap;
	uint32_t t0 = now_ms();

	if (load(argc > 1 ? argv[1] : "/usr/share/luxmips/luxpad.dat"))
		return fprintf(stderr, "luxpad: cannot read assets\n"), 1;
	load_lang(argc > 1 ? argv[1] : "/usr/share/luxmips/luxpad.dat");
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &v) || v.bits_per_pixel != 32 || v.xres != SW || v.yres != SH)
		return fprintf(stderr, "luxpad: needs the 1280x720x32 console framebuffer\n"), 1;
	fbm = mmap(NULL, SW * SH * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	base = malloc(SW * SH * 4);
	canvas = malloc(SW * SH * 4);
	if (fbm == MAP_FAILED || !base || !canvas)
		return 1;
	npf = open_inputs(pf, 16, &pad, &padmap, &touch_dev);
	if (pad < 0)
		return fprintf(stderr, "luxpad: no controller found (plug it into USB)\n"), 1;
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
	atexit(restore);
	signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGHUP, on_signal);
	compose_base(0);
	/* Ranges and rest positions, read only now: usbhid polls a controller only while someone has
	 * it open, so right after our open() the values can still be the initial zeros. */
	for (i = 0; i <= ABS_HAT0Y; i++)
		ioctl(pf[pad].fd, EVIOCGABS(i), &pad_abs[i]);

	while (cur < nsteps) {
		if (touch_dev && !strcmp(steps[cur].name, "touchpad")) {
			/* the controller itself has no such button: nothing to press or record
			 * (code 0 is skipped by ../luxpadmap.h) */
			steps[cur].type = EV_KEY; steps[cur].code = 0; steps[cur].done = 1;
			compose_base(++cur);
			continue;
		}
		draw_pulse(&steps[cur], now_ms() - t0);
		if (poll(pf, npf, 40) <= 0)
			continue;
		for (i = 0; i < npf; i++) {
			struct input_event ev;

			if (!(pf[i].revents & POLLIN))
				continue;
			while (read(pf[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
				const struct step *s = &steps[cur];

				if (i != pad) {				/* the remote: BACK leaves */
					if (ev.type == EV_KEY && ev.value == 1 && (ev.code == KEY_EXIT || ev.code == KEY_BACK))
						return 2;
					continue;
				}
				if (cur >= nsteps)
					break;
				if (!record(cur, &ev))
					continue;
				printf("%-12s %s 0x%03x%s\n", s->name, s->type == EV_KEY ? "key" : "abs", s->code,
				       s->type == EV_ABS ? (s->sign < 0 ? " -" : " +") : "");
				fflush(stdout);
				compose_base(++cur);
			}
		}
	}
	return save_map(&padmap);
}
