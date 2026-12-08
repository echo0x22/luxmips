/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade input (luxchess/input.c): every /dev/input/event* device. Gamepads through luxpadmap.h and
 * LuxMenu's focus contract (gamepad_focus.h: no input while the system drawer is open), everything else
 * (the remote forwarded by LuxMenu, keyboards, the phone's touchpad) by key code; keys become actions
 * for dispatch() in main.c, the pointer goes to pointer_event(). A held direction repeats after
 * rep_delay ms every rep_rate ms (the remote repeats by itself); a game may change both. */
#define _GNU_SOURCE
#include "arcade.h"
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/input.h>
#define LUXMENU_GAME_INPUT
#include "../luxmenu/gamepad_focus.h"

#define MAX_IN 24
static struct indev {
	int fd, pad, dir, hat[2], stick[2], mid[2], thr[2];
	struct luxpad_map map;
	struct luxmenu_pad_focus focus;
} in[MAX_IN];
static int n_in, rep_action, ptr_x = SW / 2, ptr_y = SH / 2;
int rep_delay = 320, rep_rate = 110;
static uint64_t rep_next;

#ifndef LUXARCADE_HOST
void input_open(void)
{
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	while (d && (e = readdir(d)) && n_in < MAX_IN) {
		char p[300];
		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (luxpad_is_motion_sensor(fd)) {
			close(fd);
			continue;
		}
		struct indev *dv = &in[n_in++];
		memset(dv, 0, sizeof(*dv));
		dv->fd = fd;
		if (luxpad_is_gamepad(fd)) {
			struct input_absinfo a;
			dv->pad = 1;
			luxpad_map_load(fd, &dv->map);
			int axes[2] = { dv->map.lx, dv->map.ly };
			for (int k = 0; k < 2; k++)
				if (!ioctl(fd, EVIOCGABS(axes[k]), &a)) {
					dv->mid[k] = (a.minimum + a.maximum) / 2;
					dv->thr[k] = (a.maximum - a.minimum) / 4;
				}
			luxmenu_pad_open(&dv->focus, fd);
		} else {
			ioctl(fd, EVIOCGRAB, 1); /* fails while LuxMenu holds it: it forwards the remote to us */
		}
	}
	if (d)
		closedir(d);
}
#endif

static int key_action(int code)
{
	switch (code) {
	case KEY_UP: return A_UP;
	case KEY_DOWN: return A_DOWN;
	case KEY_LEFT: return A_LEFT;
	case KEY_RIGHT: return A_RIGHT;
	case KEY_OK: case KEY_ENTER: case KEY_KPENTER: case KEY_SPACE: case KEY_SELECT: case BTN_LEFT: return A_OK;
	case KEY_EXIT: case KEY_BACK: case KEY_ESC: case KEY_BACKSPACE: case BTN_RIGHT: return A_BACK;
	case KEY_PLAY: case KEY_PLAYPAUSE: case KEY_PAUSE: case KEY_P: case KEY_F: return A_ALT;
	case KEY_MENU: case KEY_TAB: case KEY_M: case KEY_COMPOSE: return A_MENU;
	case KEY_Z: case KEY_X: case KEY_LEFTCTRL: return A_ALT2;
	}
	return A_NONE;
}

static void pad_dir(struct indev *dv)
{
	int x = dv->hat[0] ? dv->hat[0] : dv->stick[0], y = dv->hat[1] ? dv->hat[1] : dv->stick[1];
	int a = y < 0 ? A_UP : y > 0 ? A_DOWN : x < 0 ? A_LEFT : x > 0 ? A_RIGHT : A_NONE;
	if (a == dv->dir)
		return;
	dv->dir = a;
	rep_action = a;
	if (a) {
		dispatch(a);
		rep_next = now_ms() + rep_delay;
	}
}

static void read_input(struct indev *dv)
{
	struct input_event ev;
	while (luxmenu_pad_read(dv->pad ? &dv->focus : NULL, dv->fd, &ev) == (ssize_t)sizeof(ev)) {
		if (ev.type == EV_KEY) {
			if (dv->pad) {
				int a = A_NONE;
				if (ev.code == BTN_DPAD_UP) a = A_UP;
				else if (ev.code == BTN_DPAD_DOWN) a = A_DOWN;
				else if (ev.code == BTN_DPAD_LEFT) a = A_LEFT;
				else if (ev.code == BTN_DPAD_RIGHT) a = A_RIGHT;
				else if (ev.code == dv->map.btn[LUXPAD_CROSS]) a = A_OK;
				else if (ev.code == dv->map.btn[LUXPAD_CIRCLE]) a = A_BACK;
				else if (ev.code == dv->map.btn[LUXPAD_TRIANGLE] || ev.code == dv->map.btn[LUXPAD_OPTIONS]) a = A_MENU;
				else if (ev.code == dv->map.btn[LUXPAD_SQUARE]) a = A_ALT;
				else if (ev.code == dv->map.btn[LUXPAD_L1] || ev.code == dv->map.btn[LUXPAD_R1]) a = A_ALT2;
				else a = key_action(ev.code); /* a remote or keyboard that also looks like a pad */
				if (a && (ev.value == 1 || (ev.value == 2 && a >= A_UP && a <= A_RIGHT)))
					dispatch(a);
			} else {
				int a = key_action(ev.code);
				if (ev.code == BTN_LEFT && ev.value == 1)
					pointer_event(ptr_x, ptr_y, 1);
				if (a && (ev.value == 1 || (ev.value == 2 && a >= A_UP && a <= A_RIGHT)))
					dispatch(a);
			}
		} else if (ev.type == EV_ABS && dv->pad) {
			if (ev.code == dv->map.hx)
				dv->hat[0] = ev.value < 0 ? -1 : ev.value > 0;
			else if (ev.code == dv->map.hy)
				dv->hat[1] = ev.value < 0 ? -1 : ev.value > 0;
			else if (ev.code == dv->map.lx || ev.code == dv->map.ly) {
				int k = ev.code == dv->map.ly, v = ev.value - dv->mid[k];
				dv->stick[k] = dv->thr[k] && v < -dv->thr[k] ? -1 : dv->thr[k] && v > dv->thr[k] ? 1 : 0;
			} else {
				continue;
			}
			pad_dir(dv);
		} else if (ev.type == EV_REL && (ev.code == REL_X || ev.code == REL_Y)) {
			if (ev.code == REL_X)
				ptr_x = ptr_x + ev.value < 0 ? 0 : ptr_x + ev.value >= SW ? SW - 1 : ptr_x + ev.value;
			else
				ptr_y = ptr_y + ev.value < 0 ? 0 : ptr_y + ev.value >= SH ? SH - 1 : ptr_y + ev.value;
			pointer_event(ptr_x, ptr_y, 0);
		}
	}
}

#ifdef LUXARCADE_HOST
void input_open(void)
{
}
#endif

int input_fds(struct pollfd *pf)
{
	for (int i = 0; i < n_in; i++)
		pf[i] = (struct pollfd){ in[i].fd, POLLIN, 0 };
	return n_in;
}

void input_poll(const struct pollfd *pf, int n)
{
	for (int i = 0; i < n; i++)
		if (pf[i].revents & POLLIN)
			read_input(&in[i]);
}

/* a held direction on a pad repeats */
long input_timeout(uint64_t now, long timeout)
{
	if (rep_action) {
		long d = rep_next > now ? (long)(rep_next - now) : 0;
		timeout = d < timeout ? d : timeout;
	}
	return timeout;
}

void input_tick(uint64_t now)
{
	if (rep_action && now >= rep_next) {
		dispatch(rep_action);
		rep_next = now + rep_rate;
	}
}
