/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu input on the projector: every /dev/input/event* device.
 *   remote    rc-vf320 (13 keys; INPUT=KEY_HOME, SETTINGS=KEY_MENU, BACK=KEY_EXIT); holding a key
 *             autorepeats (value 2), key-up comes ~110 ms after the last repeat
 *   panel     the projector's own keys ("LuxMIPS panel keys", ../luxpower): read as the remote
 *   keyboard  arrows, Enter, Esc/Backspace, Home, media keys
 *   gamepad   D-pad = the hat axes (repeated here in software), cross = OK, circle = back,
 *             options = menu, PS = home, L1/R1 = up/down, right stick = pointer; which code is
 *             which: ../luxpadmap.h. A controller's motion-sensor device is not opened; the
 *             touchpad device hid-playstation adds counts as a mouse button (click = OK)
 * While the menu is in front every device is grabbed (EVIOCGRAB), so nothing reaches the
 * text console behind it or the luxvol daemon (the menu shows volume itself). New devices are
 * picked up through inotify on /dev/input. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "lm.h"
#include "../luxpadmap.h"

#define NDEV 16
#define BIT(arr, b) ((arr[(b) / (8 * sizeof(long))] >> ((b) % (8 * sizeof(long)))) & 1)

struct dev {
	int fd, pad, remote, vf320_ir, system_remote, owns_grab, rx, ry;		/* rx, ry: pointer motion since the last SYN */
	char path[40];
	int hat_x, hat_y, hx, hy;		/* axis codes, current value */
	int b_ok, b_back, b_menu, b_home, b_l1, b_r1, b_play;	/* b_play: triangle = PLAY (find, refresh) */
	int amin[2], amax[2];
	int st_x, st_y, sx, sy;			/* left stick: axis codes, current direction */
	int rs_x, rs_y, rv[2];			/* right stick (the pointer): axis codes, deflection -256..256 */
	int smin[4], smax[4];			/* ranges: left x, y, right x, y */
};
static struct dev devs[NDEV];
static int ndev, grabbed, managed, inofd = -1;
static int ufd = -1;
static void uinput_open(void);

static void set_grab(struct dev *d, int on)
{
	if (d->owns_grab != !!on && !ioctl(d->fd, EVIOCGRAB, !!on))
		d->owns_grab = !!on;
}

#define QN 64
static struct key_ev q[QN];
static unsigned qr, qw;
static struct { int key; uint32_t since, next; int on; } hat_rep[4];	/* software repeat for the pad's D-pad */

/* pointer motion: merged into a move still waiting in the queue (the gyro sends ~60 a second) */
static void push_ptr(int dx, int dy)
{
	if (qw != qr && q[(qw - 1) % QN].key == K_PTR) {
		q[(qw - 1) % QN].dx += dx;
		q[(qw - 1) % QN].dy += dy;
		return;
	}
	if (qw - qr >= QN)
		return;
	q[qw % QN] = (struct key_ev){ K_PTR, 1, 3, now_ms(), dx, dy, 0 };
	qw++;
}

static void push(int key, int value, int remote)
{
	if (key == K_NONE || qw - qr >= QN)
		return;
	q[qw % QN].key = key; q[qw % QN].value = value; q[qw % QN].remote = remote; q[qw % QN].t = now_ms();
	q[qw % QN].dx = q[qw % QN].dy = q[qw % QN].raw = 0;
	qw++;
}

#include "keymap.h"

/* Which code is which control: ../luxpadmap.h (luxpad's map file when there is one, else the
 * layout of the driver: hid-generic's DualSense codes or the gamepad convention). */
static void pad_map(struct dev *d)
{
	struct luxpad_map m;
	int ax[4], i;

	luxpad_map_load(d->fd, &m);
	d->b_ok = m.btn[LUXPAD_CROSS]; d->b_back = m.btn[LUXPAD_CIRCLE]; d->b_menu = m.btn[LUXPAD_OPTIONS];
	d->b_home = m.btn[LUXPAD_PS]; d->b_l1 = m.btn[LUXPAD_L1]; d->b_r1 = m.btn[LUXPAD_R1];
	d->b_play = m.btn[LUXPAD_TRIANGLE];
	d->hat_x = m.hx; d->hat_y = m.hy;
	d->st_x = m.lx; d->st_y = m.ly;
	d->rs_x = m.rx; d->rs_y = m.ry;
	ax[0] = d->st_x; ax[1] = d->st_y; ax[2] = d->rs_x; ax[3] = d->rs_y;
	for (i = 0; i < 4; i++) {
		struct input_absinfo a;

		if (!ioctl(d->fd, EVIOCGABS(ax[i]), &a) && a.maximum > a.minimum) {
			d->smin[i] = a.minimum; d->smax[i] = a.maximum;
		} else {
			d->smin[i] = d->smax[i] = 0;	/* not there */
		}
	}
}

static void add_dev(const char *name)
{
	unsigned long keys[KEY_CNT / (8 * sizeof(long)) + 1];
	struct dev *d;
	int i, fd;
	char path[40];

	snprintf(path, sizeof(path), "/dev/input/%s", name);
	for (i = 0; i < ndev; i++)
		if (!strcmp(devs[i].path, path))
			return;
	if (ndev == NDEV || (fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
		return;
	if (luxpad_is_motion_sensor(fd)) {	/* a controller's accelerometer: a flood of events for nobody */
		close(fd);
		return;
	}
	d = &devs[ndev];
	memset(d, 0, sizeof(*d));
	d->fd = fd;
	snprintf(d->path, sizeof(d->path), "%s", path);
	memset(keys, 0, sizeof(keys));
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	{
		char nm[64] = "";

		ioctl(fd, EVIOCGNAME(sizeof(nm)), nm);
		/* the projector's own keys (luxpower panel: SAR ADC channel 0) mean what the remote's do */
		d->vf320_ir = !strcmp(nm, "HiChip HC16xx infrared receiver") || !strcmp(nm, "LuxMIPS panel keys");
		d->system_remote = d->vf320_ir || !strcmp(nm, "LuxRemote remote");
		if (!strcmp(nm, "LuxPad remote")) {	/* our own (below): never read it back */
			close(fd);
			snprintf(d->path, sizeof(d->path), "%s", path);
			d->fd = -1;
			return;
		}
	}
	d->remote = BIT(keys, KEY_OK) && !BIT(keys, KEY_A);
	if (luxpad_is_gamepad(fd)) {
		d->pad = 1;
		pad_map(d);
		for (i = 0; i < 2; i++) {
			struct input_absinfo a;

			if (!ioctl(fd, EVIOCGABS(i ? d->hat_y : d->hat_x), &a)) {
				d->amin[i] = a.minimum; d->amax[i] = a.maximum;
			} else {
				d->amin[i] = -1; d->amax[i] = 1;
			}
		}
	}
	set_grab(d, grabbed || (managed && d->system_remote));
	ndev++;
	if (opt_verbose)
		fprintf(stderr, "luxmenu: input %s%s%s\n", path, d->remote ? " (remote)" : "", d->pad ? " (gamepad)" : "");
}

static void drop_dev(int i)
{
	close(devs[i].fd);
	devs[i] = devs[--ndev];
}

void input_rescan(void)
{
	DIR *dir = opendir("/dev/input");
	struct dirent *de;

	while (dir && (de = readdir(dir)))
		if (!strncmp(de->d_name, "event", 5))
			add_dev(de->d_name);
	if (dir)
		closedir(dir);
}

int input_open(void)
{
	inofd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (inofd >= 0 && inotify_add_watch(inofd, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
		close(inofd);
		inofd = -1;
	}
	uinput_open();
	input_rescan();
	return ndev;
}

void input_grab(int on)
{
	int i;

	grabbed = on;
	for (i = 0; i < ndev; i++)
		set_grab(&devs[i], on || (managed && devs[i].system_remote));
}

int input_fds(int *fds, int max)
{
	int i, n = 0;

	for (i = 0; i < ndev && n < max; i++)
		fds[n++] = devs[i].fd;
	if (inofd >= 0 && n < max)
		fds[n++] = inofd;
	return n;
}

static void dir_set(int axis, int dir, int *cur)
{
	int k, neg = axis ? K_UP : K_LEFT, pos = axis ? K_DOWN : K_RIGHT;

	if (dir == *cur)
		return;
	if (*cur) {
		k = *cur < 0 ? neg : pos;
		push(k, 0, 2);
		hat_rep[k - K_UP].on = 0;
	}
	*cur = dir;
	if (dir) {
		k = dir < 0 ? neg : pos;
		push(k, 1, 2);
		hat_rep[k - K_UP].on = 1;
		hat_rep[k - K_UP].since = now_ms();
		hat_rep[k - K_UP].next = now_ms() + 420;
	}
}

static void hat(struct dev *d, int axis, int value)
{
	int mid = (d->amin[axis] + d->amax[axis]) / 2;

	dir_set(axis, value < mid ? -1 : value > mid ? 1 : 0, axis ? &d->hy : &d->hx);
}

/* -256..256 of a stick axis (i: left x, y, right x, y) */
static int stick_norm(struct dev *d, int i, int value)
{
	int mid = (d->smin[i] + d->smax[i]) / 2, half = (d->smax[i] - d->smin[i]) / 2;

	return half > 0 ? (value - mid) * 256 / half : 0;
}

/* the left stick works like the D-pad: past 62 % a direction, back under 37 % none */
static void stick(struct dev *d, int axis, int value)
{
	int n = stick_norm(d, axis, value), *cur = axis ? &d->sy : &d->sx;
	int dir = n > 160 ? 1 : n < -160 ? -1 : (n > -96 && n < 96) ? 0 : *cur;

	dir_set(axis, dir, cur);
}

/* ---------------------------------------------------------------- the pad as a remote for apps
 * Apps the menu launches that do not read the pad themselves (the player, the console, ...)
 * get it as a remote: "LuxPad remote", a uinput device sending the IR remote's key codes.
 * Games that read the pad (Pad=yes, Games by default) get nothing translated, so no doubled
 * input; nor does an app that grabs the pad (then the menu reads nothing at all). */
static void uinput_open(void)
{
	static const int codes[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK, KEY_EXIT, KEY_BACK, KEY_MENU, KEY_HOME,
				     KEY_PLAYPAUSE, KEY_PLAY, KEY_POWER, KEY_ENTER, KEY_ESC };
	struct uinput_setup us;
	unsigned i;

	if (ufd >= 0)
		return;
	if ((ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
		return;
	ioctl(ufd, UI_SET_EVBIT, EV_KEY);
	/* The physical remote already sends repeat events. */
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
		ioctl(ufd, UI_SET_KEYBIT, codes[i]);
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor = 0x4c78;			/* "Lx" */
	us.id.product = 0x0001;
	snprintf(us.name, sizeof(us.name), "LuxPad remote");
	if (ioctl(ufd, UI_DEV_SETUP, &us) || ioctl(ufd, UI_DEV_CREATE)) {
		close(ufd);
		ufd = -1;
	}
}

static unsigned char forwarded[KEY_CNT];

static void forward_key(int code, int value)
{
	struct input_event events[2] = {{ .type = EV_KEY, .code = code, .value = value },
					{ .type = EV_SYN, .code = SYN_REPORT }};
	if (ufd >= 0 && write(ufd, events, sizeof(events)) == sizeof(events))
		forwarded[code] = value != 0;
}

void input_app_release(void)
{
	for (int i = 1; i < KEY_CNT; i++)
		if (forwarded[i]) forward_key(i, 0);
}

void input_app_mode(int on)
{
	if (!on) input_app_release();
	uinput_open();
	managed = on && ufd >= 0;
	input_grab(!on);
}

void input_app_forward(const struct key_ev *ev)
{
	if (ev->raw > 0 && ev->raw < KEY_CNT && (ev->value == 1 || forwarded[ev->raw]))
		forward_key(ev->raw, ev->value);
}

void input_pad_remote(int key, int value)	/* for apps: the IR remote's codes */
{
	input_pad_keys(key, value, 0);
}

void input_pad_keys(int key, int value, int console)
{
	static const int code[K_COUNT] = { [K_UP] = KEY_UP, [K_DOWN] = KEY_DOWN, [K_LEFT] = KEY_LEFT, [K_RIGHT] = KEY_RIGHT,
					   [K_OK] = KEY_OK, [K_BACK] = KEY_EXIT, [K_MENU] = KEY_MENU, [K_HOME] = KEY_HOME,
					   [K_PLAY] = KEY_PLAYPAUSE };
	struct input_event ev[2];

	int c;

	if (key <= K_NONE || key >= K_COUNT || !code[key])
		return;
	c = console && key == K_OK ? KEY_ENTER : console && key == K_BACK ? KEY_ESC : code[key];
	uinput_open();
	if (ufd < 0)
		return;
	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_KEY; ev[0].code = (unsigned short)c; ev[0].value = value;
	ev[1].type = EV_SYN; ev[1].code = SYN_REPORT;
	if (write(ufd, ev, sizeof(ev)) < 0) {
		close(ufd);			/* (uinput went away) */
		ufd = -1;
	}
}

/* the right stick moves the pointer: speed by deflection past a dead zone, while held */
int input_active(void)
{
	int i;

	for (i = 0; i < ndev; i++)
		if (devs[i].pad && (abs(devs[i].rv[0]) > 40 || abs(devs[i].rv[1]) > 40))
			return 1;
	return 0;
}

static void stick_pointer(void)
{
	static uint32_t last;
	static int acc[2];
	uint32_t t = now_ms();
	int i, dt = last ? (int)(t - last) : 0, mv[2] = { 0, 0 }, j;

	last = t;
	if (dt <= 0 || dt > 60)
		return;
	for (i = 0; i < ndev; i++)
		for (j = 0; j < 2; j++) {
			int v = devs[i].pad ? devs[i].rv[j] : 0, a = abs(v);

			if (a > 40)			/* up to ~700 px/s at full tilt, eased (squared) */
				mv[j] += (v > 0 ? 1 : -1) * (a - 40) * (a - 40) * 480 / (216 * 216);
		}
	for (j = 0; j < 2; j++) {
		acc[j] += mv[j] * dt;			/* device units x 1000 (1.5 px each) */
		mv[j] = acc[j] / 1000;
		acc[j] -= mv[j] * 1000;
	}
	if (mv[0] || mv[1])
		push_ptr(mv[0], mv[1]);
}

static void poll_devices(void)
{
	struct input_event ev;
	int i, gone = 0;

	if (inofd >= 0) {
		char buf[512];

		if (read(inofd, buf, sizeof(buf)) > 0)
			input_rescan();
	}
	for (i = 0; i < ndev; i++) {
		struct dev *d = &devs[i];
		ssize_t r;

		while ((r = read(d->fd, &ev, sizeof(ev))) == sizeof(ev)) {
			if (d->pad) {
				if (ev.type == EV_KEY && ev.value != 2) {
					int c = (int)ev.code;
					int k = c == d->b_ok ? K_OK : c == d->b_back ? K_BACK : c == d->b_menu ? K_MENU :
						c == d->b_home ? K_HOME : c == d->b_l1 ? K_UP : c == d->b_r1 ? K_DOWN :
						c == d->b_play ? K_PLAY : map_key(ev.code, 0);

					push(k, ev.value, 2);
				} else if (ev.type == EV_ABS && (ev.code == d->hat_x || ev.code == d->hat_y)) {
					hat(d, ev.code == d->hat_y, ev.value);
				} else if (ev.type == EV_ABS && (ev.code == d->st_x || ev.code == d->st_y) && d->smax[ev.code == d->st_y]) {
					stick(d, ev.code == d->st_y, ev.value);
				} else if (ev.type == EV_ABS && (ev.code == d->rs_x || ev.code == d->rs_y) && d->smax[2 + (ev.code == d->rs_y)]) {
					d->rv[ev.code == d->rs_y] = stick_norm(d, 2 + (ev.code == d->rs_y), ev.value);
				}
				continue;
			}
			if (ev.type == EV_REL) {		/* a mouse, the phone's touchpad or air mouse */
				if (ev.code == REL_X)
					d->rx += ev.value;
				else if (ev.code == REL_Y)
					d->ry += ev.value;
				else if (ev.code == REL_WHEEL && ev.value) {
					push(ev.value > 0 ? K_UP : K_DOWN, 1, 3);
					push(ev.value > 0 ? K_UP : K_DOWN, 0, 3);
				}
			} else if (ev.type == EV_SYN && ev.code == SYN_REPORT && (d->rx || d->ry)) {
				push_ptr(d->rx, d->ry);
				d->rx = d->ry = 0;
			} else if (ev.type == EV_KEY && (ev.code == BTN_LEFT || ev.code == BTN_RIGHT)) {
				if (ev.value != 2)
					push(ev.code == BTN_LEFT ? K_OK : K_BACK, ev.value, 3);
			} else if (ev.type == EV_KEY) {
				unsigned before = qw;
				push(map_key(ev.code, d->vf320_ir), ev.value, d->remote);
				if (before != qw && managed && d->system_remote && d->owns_grab)
					q[before % QN].raw = ev.code;
			}
		}
		if (r < 0 && errno != EAGAIN && errno != EINTR) {	/* unplugged (ENODEV) or broken */
			drop_dev(i--);
			gone = 1;
		}
	}
	/* a device recreated under the same node (luxremote restarts its uinput devices) shows up
	 * before its old fd fails, and inotify has already been read: look again */
	if (gone)
		input_rescan();
	stick_pointer();
	for (i = 0; i < 4; i++)
		if (hat_rep[i].on && (int32_t)(now_ms() - hat_rep[i].next) >= 0) {
			push(K_UP + i, 2, 2);
			hat_rep[i].next = now_ms() + 110;
		}
}

/* is this fd one of the input devices (not inotify, not anything else)? */
int input_is_dev(int fd)
{
	int i;

	for (i = 0; i < ndev; i++)
		if (devs[i].fd == fd)
			return 1;
	return 0;
}

/* read what the devices have; 1 when it made a key or pointer event (not just noise) */
int input_pending(void)
{
	if (qr == qw)
		poll_devices();
	return qr != qw || input_active();
}

int input_read(struct key_ev *e)
{
	if (qr == qw)
		poll_devices();
	if (qr == qw)
		return 0;
	*e = q[qr++ % QN];
	return 1;
}

void input_flush(void)
{
	struct input_event ev;
	int i;

	for (i = 0; i < ndev; i++)
		while (read(devs[i].fd, &ev, sizeof(ev)) == sizeof(ev))
			;
	qr = qw;
	memset(hat_rep, 0, sizeof(hat_rep));
	for (i = 0; i < ndev; i++)
		devs[i].hx = devs[i].hy = 0;
}

const char *key_name(int k)
{
	static const char *const n[K_COUNT] = { "none", "up", "down", "left", "right", "ok", "back", "menu", "home",
						 "play", "volup", "voldown", "mute", "power", "pointer", "source", "settings" };

	return k >= 0 && k < K_COUNT ? n[k] : "?";
}
