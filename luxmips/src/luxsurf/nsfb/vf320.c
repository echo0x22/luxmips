/* SPDX-License-Identifier: MIT */
/* libnsfb surface "vf320": the VF320 projector's Linux framebuffer and its input devices.
 *
 * Display: /dev/fb0 in the console mode, 1280x720 ARGB8888 (hc16xx_fb). The panel is mounted
 * upside down, so rows are stored bottom-up: the surface hands libnsfb a pointer to the last row
 * and a negative line length, and every plotter writes the flipped picture directly (no back
 * buffer, no copy). The mapping is cached (HCFBIOSET_MMAP_CACHE, as luxmenu and the games do)
 * and update() writes the touched rows back with one cacheflush(). The graphics layer blends
 * with per-pixel alpha, so the plotters write alpha 0xFF (patches/netsurf-0001-luxsurf.patch).
 * LUXSURF_FB=mem (laptop, qemu-user): the same bottom-up picture in memory, for screenshots.
 *
 * Input: every /dev/input/event* that is a keyboard, a remote or a mouse (game controllers
 * are left to luxmenu, which forwards them as remote keys), new devices through inotify.
 * Remote keys become keys NetSurf has no other use for: OK -> KP_ENTER, BACK -> ESCAPE,
 * PLAY -> F1 (frontends/framebuffer/lux_nav.c gives them their meaning). Key repeats from the
 * kernel (value 2) are passed on as further KEY_DOWN events.
 *
 * Hooks for the frontend: vf320_extra_fd (polled with the devices; input() returns when it is
 * readable), vf320_cursor_hidden, vf320_shot() (PPM of the picture, top-down). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/input.h>

#include "libnsfb.h"
#include "libnsfb_plot.h"
#include "libnsfb_plot_util.h"
#include "libnsfb_event.h"
#include "nsfb.h"
#include "surface.h"
#include "plot.h"
#include "cursor.h"

#ifdef __mips__
#include <sys/cachectl.h>
#else
#define DCACHE 0
static int cacheflush(void *a, int n, int c) { (void)a; (void)n; (void)c; return 0; }
#endif

struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE		_IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE	_IO(13, 4)

#define MAXDEV	16
#define QLEN	64

int vf320_extra_fd = -1;
bool vf320_cursor_hidden = true;
unsigned long vf320_flush_bytes;		/* written back so far (statistics) */
unsigned long vf320_updates;

struct vf {
	int fbfd, cached;
	uint8_t *map;
	size_t map_len;
	int pitch;
	struct fb_var_screeninfo orig;
	int dev[MAXDEV], ndev, ino;
	bool rescan;		/* a device went away: dev_scan() after this poll round */
	nsfb_event_t q[QLEN];
	unsigned qr, qw;
	int shift;
};

static struct vf *vf_of(nsfb_t *n) { return n->surface_priv; }

/* ---------------------------------------------------------------- display */
static int vf_defaults(nsfb_t *nsfb)
{
	nsfb->width = 1280;
	nsfb->height = 720;
	nsfb->format = NSFB_FMT_XRGB8888;
	select_plotters(nsfb);
	return 0;
}

static int fb_open(nsfb_t *nsfb, struct vf *v)
{
	const char *dev = getenv("LUXSURF_FB");
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	struct hcfb_scale unity = { 1280, 720, 1280, 720 };

	if (dev && !strcmp(dev, "mem"))
		return -1;
	v->fbfd = open(dev ? dev : "/dev/fb0", O_RDWR | O_CLOEXEC);
	if (v->fbfd < 0 || ioctl(v->fbfd, FBIOGET_VSCREENINFO, &v->orig))
		goto fail;
	var = v->orig;
	if (var.xres != (unsigned)nsfb->width || var.yres != (unsigned)nsfb->height || var.bits_per_pixel != 32 ||
	    var.yoffset) {
		var.xres = var.xres_virtual = nsfb->width;
		var.yres = var.yres_virtual = nsfb->height;
		var.xoffset = var.yoffset = 0;
		var.bits_per_pixel = 32;
		var.red = (struct fb_bitfield){ 16, 8, 0 };
		var.green = (struct fb_bitfield){ 8, 8, 0 };
		var.blue = (struct fb_bitfield){ 0, 8, 0 };
		var.transp = (struct fb_bitfield){ 24, 8, 0 };
		var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(v->fbfd, FBIOPUT_VSCREENINFO, &var))
			goto fail;
	}
	ioctl(v->fbfd, HCFBIOSET_SCALE, &unity);
	if (ioctl(v->fbfd, FBIOGET_FSCREENINFO, &fix))
		goto fail;
	v->pitch = fix.line_length ? (int)fix.line_length : nsfb->width * 4;
	v->cached = getenv("LUXSURF_UNCACHED") ? 0 : ioctl(v->fbfd, HCFBIOSET_MMAP_CACHE, 1) == 0;
	v->map_len = (size_t)v->pitch * nsfb->height;
	v->map = mmap(NULL, v->map_len, PROT_READ | PROT_WRITE, MAP_SHARED, v->fbfd, 0);
	if (v->map == MAP_FAILED)
		goto fail;
	fprintf(stderr, "vf320: %s %dx%d pitch %d, %s mapping, rows bottom-up\n", dev ? dev : "/dev/fb0",
		nsfb->width, nsfb->height, v->pitch, v->cached ? "cached" : "uncached");
	return 0;
fail:
	perror("vf320: framebuffer");
	if (v->fbfd >= 0)
		close(v->fbfd);
	v->fbfd = -1;
	v->map = NULL;
	return -1;
}

static void dev_scan(struct vf *v);

static int vf_initialise(nsfb_t *nsfb)
{
	struct vf *v = calloc(1, sizeof(*v));

	if (!v)
		return -1;
	v->fbfd = -1;
	v->ino = -1;
	nsfb->surface_priv = v;
	if (nsfb->format != NSFB_FMT_XRGB8888 && nsfb->format != NSFB_FMT_ARGB8888)
		nsfb->format = NSFB_FMT_XRGB8888;
	nsfb->bpp = 32;
	if (fb_open(nsfb, v)) {
		v->pitch = nsfb->width * 4;
		v->map_len = (size_t)v->pitch * nsfb->height;
		v->map = calloc(1, v->map_len);
		if (!v->map)
			return -1;
		fprintf(stderr, "vf320: picture in memory (%dx%d)\n", nsfb->width, nsfb->height);
	}
	/* the last row first: row y lives at map + (height - 1 - y) * pitch */
	nsfb->ptr = v->map + (size_t)(nsfb->height - 1) * v->pitch;
	nsfb->linelen = -v->pitch;
	memset(v->map, 0, v->map_len);
	cacheflush(v->map, (int)v->map_len, DCACHE);
	select_plotters(nsfb);

	v->ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (v->ino >= 0)
		inotify_add_watch(v->ino, "/dev/input", IN_CREATE | IN_ATTRIB);
	dev_scan(v);
	return 0;
}

static int vf_finalise(nsfb_t *nsfb)
{
	struct vf *v = vf_of(nsfb);
	int i;

	if (!v)
		return 0;
	for (i = 0; i < v->ndev; i++)
		close(v->dev[i]);
	if (v->ino >= 0)
		close(v->ino);
	if (v->fbfd >= 0) {
		memset(v->map, 0, v->map_len);
		cacheflush(v->map, (int)v->map_len, DCACHE);
		ioctl(v->fbfd, HCFBIOSET_MMAP_CACHE, 0);
		munmap(v->map, v->map_len);
		close(v->fbfd);
	} else {
		free(v->map);
	}
	free(v);
	nsfb->surface_priv = NULL;
	return 0;
}

static int vf_geometry(nsfb_t *nsfb, int width, int height, enum nsfb_format_e format)
{
	struct vf *v = vf_of(nsfb);

	/* the panel has one mode; before initialise the frontend may still choose */
	if (v && ((width > 0 && width != nsfb->width) || (height > 0 && height != nsfb->height)))
		return -1;
	if (width > 0)
		nsfb->width = width;
	if (height > 0)
		nsfb->height = height;
	if (format == NSFB_FMT_XRGB8888 || format == NSFB_FMT_ARGB8888)
		nsfb->format = format;
	select_plotters(nsfb);
	return 0;
}

/* rows [y0, y1) written back to memory, the display engine reads it from there */
static void flush_rows(nsfb_t *nsfb, int y0, int y1)
{
	struct vf *v = vf_of(nsfb);

	if (y0 < 0)
		y0 = 0;
	if (y1 > nsfb->height)
		y1 = nsfb->height;
	if (!v->cached || y1 <= y0)
		return;
	cacheflush(v->map + (size_t)(nsfb->height - y1) * v->pitch, (y1 - y0) * v->pitch, DCACHE);
	vf320_flush_bytes += (unsigned long)(y1 - y0) * v->pitch;
}

static int vf_claim(nsfb_t *nsfb, nsfb_bbox_t *box)
{
	struct nsfb_cursor_s *c = nsfb->cursor;

	if (c && c->plotted && nsfb_plot_bbox_intersect(box, &c->loc))
		nsfb_cursor_clear(nsfb, c);
	return 0;
}

static int vf_update(nsfb_t *nsfb, nsfb_bbox_t *box)
{
	struct nsfb_cursor_s *c = nsfb->cursor;
	int y0 = box->y0, y1 = box->y1;

	if (c && !c->plotted && !vf320_cursor_hidden) {
		nsfb_cursor_plot(nsfb, c);
		y0 = c->savloc.y0 < y0 ? c->savloc.y0 : y0;
		y1 = c->savloc.y1 > y1 ? c->savloc.y1 : y1;
	}
	vf320_updates++;
	flush_rows(nsfb, y0, y1);
	return 0;
}

static int vf_cursor(nsfb_t *nsfb, struct nsfb_cursor_s *c)
{
	nsfb_bbox_t old;
	int y0, y1;

	if (!c)
		return true;
	old = c->savloc;
	y0 = old.y0;
	y1 = old.y1;
	if (c->plotted)
		nsfb_cursor_clear(nsfb, c);
	if (!vf320_cursor_hidden) {
		nsfb_cursor_plot(nsfb, c);
		if (c->savloc.y0 < y0 || !old.y1)
			y0 = c->savloc.y0;
		if (c->savloc.y1 > y1)
			y1 = c->savloc.y1;
	}
	flush_rows(nsfb, y0, y1);
	return true;
}

/* hide or show the pointer now (the frontend: D-pad use hides it, mouse movement shows it) */
void vf320_cursor_show(nsfb_t *nsfb, bool show)
{
	struct nsfb_cursor_s *c = nsfb->cursor;

	if (vf320_cursor_hidden == !show)
		return;
	vf320_cursor_hidden = !show;
	if (!c)
		return;
	if (!show && c->plotted) {
		nsfb_cursor_clear(nsfb, c);
		flush_rows(nsfb, c->savloc.y0, c->savloc.y1);
	} else if (show) {
		vf_cursor(nsfb, c);
	}
}

/* the picture as a top-down binary PPM */
int vf320_shot(nsfb_t *nsfb, const char *path)
{
	FILE *f = fopen(path, "wb");
	uint8_t *row;
	int x, y;

	if (!f)
		return -1;
	row = malloc((size_t)nsfb->width * 3);
	fprintf(f, "P6\n%d %d\n255\n", nsfb->width, nsfb->height);
	for (y = 0; y < nsfb->height && row; y++) {
		const uint32_t *p = (const uint32_t *)(void *)(nsfb->ptr + (ptrdiff_t)y * nsfb->linelen);

		for (x = 0; x < nsfb->width; x++) {
			row[3 * x] = (uint8_t)(p[x] >> 16);
			row[3 * x + 1] = (uint8_t)(p[x] >> 8);
			row[3 * x + 2] = (uint8_t)p[x];
		}
		fwrite(row, 3, (size_t)nsfb->width, f);
	}
	free(row);
	return fclose(f);
}

/* ---------------------------------------------------------------- input */
#define BIT(a, n) (((a)[(n) / 8] >> ((n) % 8)) & 1)

static bool dev_wanted(int fd)
{
	unsigned char ev[EV_CNT / 8 + 1] = { 0 }, keys[KEY_CNT / 8 + 1] = { 0 }, abs_[ABS_CNT / 8 + 1] = { 0 },
		      prop[INPUT_PROP_CNT / 8 + 1] = { 0 };
	int c;

	ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_)), abs_);
	ioctl(fd, EVIOCGPROP(sizeof(prop)), prop);
	if (BIT(prop, INPUT_PROP_ACCELEROMETER))
		return false;
	/* a game controller: luxmenu turns it into remote keys for apps like this one */
	if (BIT(ev, EV_ABS) && BIT(abs_, ABS_X) && !BIT(keys, BTN_TOUCH) && !BIT(keys, BTN_LEFT))
		for (c = BTN_JOYSTICK; c < BTN_DIGI; c++)
			if (BIT(keys, c))
				return false;
	if (BIT(ev, EV_REL))
		return true;			/* a mouse, the phone's touchpad */
	return BIT(ev, EV_KEY) && (BIT(keys, KEY_A) || BIT(keys, KEY_OK) || BIT(keys, KEY_UP) || BIT(keys, KEY_ENTER));
}

static void dev_scan(struct vf *v)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	int i;

	if (getenv("LUXSURF_NOINPUT"))
		return;
	for (i = 0; i < v->ndev; i++)
		close(v->dev[i]);
	v->ndev = 0;
	while (d && (de = readdir(d)) && v->ndev < MAXDEV) {
		char path[64];
		int fd;

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (dev_wanted(fd)) {
			char name[64] = "";

			ioctl(fd, EVIOCGNAME(sizeof(name)), name);
			fprintf(stderr, "vf320: input %s \"%s\"\n", path, name);
			v->dev[v->ndev++] = fd;
		} else {
			close(fd);
		}
	}
	if (d)
		closedir(d);
}

static void push(struct vf *v, enum nsfb_event_type_e type, int code, int x, int y)
{
	nsfb_event_t *e;

	if (v->qw - v->qr >= QLEN)
		return;
	e = &v->q[v->qw++ % QLEN];
	memset(e, 0, sizeof(*e));
	e->type = type;
	if (type == NSFB_EVENT_MOVE_RELATIVE) {
		e->value.vector.x = x;
		e->value.vector.y = y;
	} else {
		e->value.keycode = code;
	}
}

static int map_key(int code)
{
	static const struct { unsigned short ev, ns; } t[] = {
		{ KEY_ESC, NSFB_KEY_ESCAPE }, { KEY_EXIT, NSFB_KEY_ESCAPE }, { KEY_BACK, NSFB_KEY_ESCAPE },
		{ KEY_OK, NSFB_KEY_KP_ENTER }, { KEY_SELECT, NSFB_KEY_KP_ENTER },
		{ KEY_PLAY, NSFB_KEY_F1 }, { KEY_PLAYPAUSE, NSFB_KEY_F1 }, { KEY_PAUSE, NSFB_KEY_F1 },
		{ KEY_ENTER, NSFB_KEY_RETURN }, { KEY_KPENTER, NSFB_KEY_RETURN },
		{ KEY_BACKSPACE, NSFB_KEY_BACKSPACE }, { KEY_TAB, NSFB_KEY_TAB }, { KEY_SPACE, NSFB_KEY_SPACE },
		{ KEY_DELETE, NSFB_KEY_DELETE }, { KEY_INSERT, NSFB_KEY_INSERT },
		{ KEY_UP, NSFB_KEY_UP }, { KEY_DOWN, NSFB_KEY_DOWN }, { KEY_LEFT, NSFB_KEY_LEFT },
		{ KEY_RIGHT, NSFB_KEY_RIGHT }, { KEY_HOME, NSFB_KEY_HOME }, { KEY_END, NSFB_KEY_END },
		{ KEY_PAGEUP, NSFB_KEY_PAGEUP }, { KEY_PAGEDOWN, NSFB_KEY_PAGEDOWN },
		{ KEY_LEFTSHIFT, NSFB_KEY_LSHIFT }, { KEY_RIGHTSHIFT, NSFB_KEY_RSHIFT },
		{ KEY_LEFTCTRL, NSFB_KEY_LCTRL }, { KEY_RIGHTCTRL, NSFB_KEY_RCTRL },
		{ KEY_LEFTALT, NSFB_KEY_LALT }, { KEY_RIGHTALT, NSFB_KEY_RALT },
		{ KEY_MINUS, NSFB_KEY_MINUS }, { KEY_EQUAL, NSFB_KEY_EQUALS }, { KEY_LEFTBRACE, NSFB_KEY_LEFTBRACKET },
		{ KEY_RIGHTBRACE, NSFB_KEY_RIGHTBRACKET }, { KEY_SEMICOLON, NSFB_KEY_SEMICOLON },
		{ KEY_APOSTROPHE, NSFB_KEY_QUOTE }, { KEY_GRAVE, NSFB_KEY_BACKQUOTE }, { KEY_BACKSLASH, NSFB_KEY_BACKSLASH },
		{ KEY_COMMA, NSFB_KEY_COMMA }, { KEY_DOT, NSFB_KEY_PERIOD }, { KEY_SLASH, NSFB_KEY_SLASH },
		{ BTN_LEFT, NSFB_KEY_MOUSE_1 }, { BTN_RIGHT, NSFB_KEY_MOUSE_3 }, { BTN_MIDDLE, NSFB_KEY_MOUSE_2 },
	};
	static const unsigned short letters[26] = { KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
		KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W,
		KEY_X, KEY_Y, KEY_Z };
	unsigned i;

	for (i = 0; i < 26; i++)
		if (code == letters[i])
			return NSFB_KEY_a + (int)i;
	if (code >= KEY_1 && code <= KEY_9)
		return NSFB_KEY_1 + (code - KEY_1);
	if (code == KEY_0)
		return NSFB_KEY_0;
	if (code >= KEY_F1 && code <= KEY_F10)
		return NSFB_KEY_F1 + (code - KEY_F1);
	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		if (code == t[i].ev)
			return t[i].ns;
	return 0;
}

static void dev_read(struct vf *v, int fd)
{
	struct input_event e[32];
	ssize_t n;
	int i, rx = 0, ry = 0;

	while ((n = read(fd, e, sizeof(e))) > 0) {
		for (i = 0; i < n / (ssize_t)sizeof(e[0]); i++) {
			if (e[i].type == EV_KEY) {
				int k = map_key(e[i].code);

				if (!k)
					continue;
				if (e[i].value == 0)
					push(v, NSFB_EVENT_KEY_UP, k, 0, 0);
				else
					push(v, NSFB_EVENT_KEY_DOWN, k, 0, 0);
			} else if (e[i].type == EV_REL) {
				if (e[i].code == REL_X)
					rx += e[i].value;
				else if (e[i].code == REL_Y)
					ry += e[i].value;
				else if (e[i].code == REL_WHEEL) {
					int k = e[i].value > 0 ? NSFB_KEY_MOUSE_4 : NSFB_KEY_MOUSE_5;

					push(v, NSFB_EVENT_KEY_DOWN, k, 0, 0);
					push(v, NSFB_EVENT_KEY_UP, k, 0, 0);
				}
			} else if (e[i].type == EV_SYN && (rx || ry)) {
				push(v, NSFB_EVENT_MOVE_RELATIVE, 0, rx, ry);
				rx = ry = 0;
			}
		}
	}
	if (n < 0 && errno != EAGAIN && errno != EINTR)
		v->rescan = true;		/* ENODEV: the device went away */
	if (rx || ry)
		push(v, NSFB_EVENT_MOVE_RELATIVE, 0, rx, ry);
}

static bool vf_input(nsfb_t *nsfb, nsfb_event_t *event, int timeout)
{
	struct vf *v = vf_of(nsfb);
	struct pollfd pf[MAXDEV + 2];
	int i, n, r;

	if (v->qr == v->qw) {
		n = 0;
		for (i = 0; i < v->ndev; i++) {
			pf[n].fd = v->dev[i];
			pf[n++].events = POLLIN;
		}
		if (v->ino >= 0) {
			pf[n].fd = v->ino;
			pf[n++].events = POLLIN;
		}
		if (vf320_extra_fd >= 0) {
			pf[n].fd = vf320_extra_fd;
			pf[n++].events = POLLIN;
		}
		r = poll(pf, (nfds_t)n, timeout < 0 ? -1 : timeout);
		if (r <= 0) {
			event->type = NSFB_EVENT_CONTROL;
			event->value.controlcode = NSFB_CONTROL_TIMEOUT;
			return r == 0;
		}
		for (i = 0; i < v->ndev; i++)
			if (pf[i].revents)
				dev_read(v, v->dev[i]);
		if (v->rescan) {
			v->rescan = false;
			dev_scan(v);	/* closes every old descriptor, opens what is still there */
		} else if (v->ino >= 0 && pf[v->ndev].revents) {
			char buf[512];

			while (read(v->ino, buf, sizeof(buf)) > 0)
				;
			usleep(100000);		/* udev/mdev sets the permissions just after */
			dev_scan(v);
		}
	}
	if (v->qr == v->qw)
		return false;
	*event = v->q[v->qr++ % QLEN];
	if (event->type == NSFB_EVENT_MOVE_RELATIVE || event->value.keycode >= NSFB_KEY_MOUSE_1)
		vf320_cursor_show(nsfb, true);
	return true;
}

const nsfb_surface_rtns_t vf320_rtns = {
	.defaults = vf_defaults,
	.initialise = vf_initialise,
	.finalise = vf_finalise,
	.input = vf_input,
	.claim = vf_claim,
	.update = vf_update,
	.cursor = vf_cursor,
	.geometry = vf_geometry,
};

NSFB_SURFACE_DEF(vf320, NSFB_SURFACE_LINUX, &vf320_rtns)
