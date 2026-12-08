/* SPDX-License-Identifier: GPL-2.0-only */
/* luxremote input: three uinput devices, so the menu, the games, luxplay, luxvol, luxterm and
 * the text console read the phone exactly like their own hardware (nothing in them changes).
 *
 *   "LuxRemote remote"    the 13 keys of the rc-vf320 keymap plus Source and Settings
 *                         (KEY_SWITCHVIDEOMODE, KEY_SETUP) and nothing else, so every program
 *                         classifies it as the infrared remote (LuxMenu: KEY_OK and no KEY_A;
 *                         luxcube: OK/MENU/HOME and no letters). Kernel autorepeat 500/125 ms,
 *                         the values rc-core gives the real remote.
 *   "LuxRemote keyboard"  a US PC keyboard (no KEY_OK, so never "the remote"); autorepeat
 *                         250/33 ms like a USB keyboard. Text is typed on it as key presses.
 *   "LuxRemote touchpad"  relative mouse: X/Y, wheel, three buttons.
 *
 * The devices are created at start and live as long as the daemon: programs that scan
 * /dev/input only when they start (luxdoom, luxplay) find them. The drm1 kernel has no
 * CONFIG_INPUT_UINPUT: kmod/ builds uinput.ko out of tree (README). With -DLR_HOST the events
 * are written to stderr instead (tests on the laptop must not type into the laptop). */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>
#include "lr.h"

static const unsigned short remote_keys[] = {
	KEY_POWER, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK, KEY_MENU, KEY_HOME, KEY_PLAY,
	KEY_EXIT, KEY_VOLUMEDOWN, KEY_VOLUMEUP, KEY_MUTE, KEY_SWITCHVIDEOMODE, KEY_SETUP,
};
static const char *const dev_names[D_N] __attribute__((unused)) = { "LuxRemote remote", "LuxRemote keyboard", "LuxRemote touchpad" };

static int fd[D_N] = { -1, -1, -1 };
static unsigned char allowed[D_N][KEY_CNT / 8 + 1];
const char *uin_err = "";
void (*uin_hook)(int dev, int code, int value);

#define SETB(a, b) ((a)[(b) / 8] |= (unsigned char)(1u << ((b) % 8)))
#define HASB(a, b) (((a)[(b) / 8] >> ((b) % 8)) & 1)

static void allow_init(void)
{
	unsigned i;
	int c;

	memset(allowed, 0, sizeof(allowed));
	for (i = 0; i < sizeof(remote_keys) / sizeof(remote_keys[0]); i++)
		SETB(allowed[D_REMOTE], remote_keys[i]);
	for (c = KEY_ESC; c <= KEY_KPDOT; c++)
		SETB(allowed[D_KBD], c);
	{
		static const unsigned short more[] = {
			KEY_102ND, KEY_F11, KEY_F12, KEY_KPENTER, KEY_RIGHTCTRL, KEY_KPSLASH, KEY_SYSRQ,
			KEY_RIGHTALT, KEY_HOME, KEY_UP, KEY_PAGEUP, KEY_LEFT, KEY_RIGHT, KEY_END, KEY_DOWN,
			KEY_PAGEDOWN, KEY_INSERT, KEY_DELETE, KEY_PAUSE, KEY_LEFTMETA, KEY_RIGHTMETA,
		};

		for (i = 0; i < sizeof(more) / sizeof(more[0]); i++)
			SETB(allowed[D_KBD], more[i]);
	}
	SETB(allowed[D_MOUSE], BTN_LEFT);
	SETB(allowed[D_MOUSE], BTN_RIGHT);
	SETB(allowed[D_MOUSE], BTN_MIDDLE);
}

int uin_allowed(int dev, int code)
{
	return dev >= 0 && dev < D_N && code > 0 && code < KEY_CNT && HASB(allowed[dev], code);
}

static void emit(int dev, int type, int code, int value)
{
#ifdef LR_HOST
	if (type != EV_SYN || opt_verbose > 1)
		fprintf(stderr, "uinput %s %d %d %d\n", dev == D_REMOTE ? "remote" : dev == D_KBD ? "kbd" : "mouse", type, code, value);
#else
	struct input_event ev;

	if (fd[dev] < 0)
		return;
	memset(&ev, 0, sizeof(ev));
	ev.type = (unsigned short)type;
	ev.code = (unsigned short)code;
	ev.value = value;
	if (write(fd[dev], &ev, sizeof(ev)) != sizeof(ev) && opt_verbose)
		logf_("uinput write: %s", strerror(errno));
#endif
}

#ifndef LR_HOST
static int create(int dev, const char *path)
{
	struct uinput_setup us;
	int f = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC), c;

	if (f < 0)
		return -1;
	if (dev == D_MOUSE) {
		ioctl(f, UI_SET_EVBIT, EV_REL);
		ioctl(f, UI_SET_RELBIT, REL_X);
		ioctl(f, UI_SET_RELBIT, REL_Y);
		ioctl(f, UI_SET_RELBIT, REL_WHEEL);
		ioctl(f, UI_SET_RELBIT, REL_HWHEEL);
	} else {
		ioctl(f, UI_SET_EVBIT, EV_REP);
	}
	ioctl(f, UI_SET_EVBIT, EV_KEY);
	for (c = 1; c < KEY_CNT; c++)
		if (HASB(allowed[dev], c))
			ioctl(f, UI_SET_KEYBIT, c);
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor = 0x4c58;			/* "LX" */
	us.id.product = (unsigned short)(0x5200 + dev);
	us.id.version = 1;
	snprintf(us.name, sizeof(us.name), "%s", dev_names[dev]);
	if (ioctl(f, UI_DEV_SETUP, &us) || ioctl(f, UI_DEV_CREATE)) {
		close(f);
		return -1;
	}
	return f;
}
#endif

int uin_open(void)
{
	allow_init();
#ifdef LR_HOST
	fd[0] = fd[1] = fd[2] = 1;
	return 0;
#else
	{
		const char *path = access("/dev/uinput", F_OK) ? "/dev/input/uinput" : "/dev/uinput";
		int d;

		for (d = 0; d < D_N; d++) {
			fd[d] = create(d, path);
			if (fd[d] < 0) {
				uin_err = errno == ENOENT ? "no /dev/uinput (modprobe uinput)" : strerror(errno);
				uin_close();
				return -1;
			}
		}
		/* the real remote's repeat (rc-core: 500 ms, then every 125 ms) */
		emit(D_REMOTE, EV_REP, REP_DELAY, 500);
		emit(D_REMOTE, EV_REP, REP_PERIOD, 125);
		return 0;
	}
#endif
}

void uin_close(void)
{
	int d;

	for (d = 0; d < D_N; d++) {
#ifndef LR_HOST
		if (fd[d] >= 0) {
			ioctl(fd[d], UI_DEV_DESTROY);
			close(fd[d]);
		}
#endif
		fd[d] = -1;
	}
}

int uin_key(int dev, int code, int value)
{
	if (!uin_allowed(dev, code) || value < 0 || value > 1)
		return -1;
	emit(dev, EV_KEY, code, value);
	emit(dev, EV_SYN, SYN_REPORT, 0);
	if (uin_hook)
		uin_hook(dev, code, value);
	return 0;
}

void uin_tap(int dev, int code)
{
	uin_key(dev, code, 1);
	uin_key(dev, code, 0);
}

void uin_rel(int dx, int dy, int wheel, int hwheel)
{
	if (dx) emit(D_MOUSE, EV_REL, REL_X, dx);
	if (dy) emit(D_MOUSE, EV_REL, REL_Y, dy);
	if (wheel) emit(D_MOUSE, EV_REL, REL_WHEEL, wheel);
	if (hwheel) emit(D_MOUSE, EV_REL, REL_HWHEEL, hwheel);
	if (dx || dy || wheel || hwheel)
		emit(D_MOUSE, EV_SYN, SYN_REPORT, 0);
}

/* US layout: printable ASCII -> key code, bit 15 = with shift */
#define S 0x8000
static const unsigned short ascii[95] = {
	KEY_SPACE, KEY_1 | S, KEY_APOSTROPHE | S, KEY_3 | S, KEY_4 | S, KEY_5 | S, KEY_7 | S, KEY_APOSTROPHE,	/*  !"#$%&' */
	KEY_9 | S, KEY_0 | S, KEY_8 | S, KEY_EQUAL | S, KEY_COMMA, KEY_MINUS, KEY_DOT, KEY_SLASH,		/* ()*+,-./ */
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,				/* 0-9 */
	KEY_SEMICOLON | S, KEY_SEMICOLON, KEY_COMMA | S, KEY_EQUAL, KEY_DOT | S, KEY_SLASH | S, KEY_2 | S,	/* :;<=>?@ */
	KEY_A | S, KEY_B | S, KEY_C | S, KEY_D | S, KEY_E | S, KEY_F | S, KEY_G | S, KEY_H | S, KEY_I | S,
	KEY_J | S, KEY_K | S, KEY_L | S, KEY_M | S, KEY_N | S, KEY_O | S, KEY_P | S, KEY_Q | S, KEY_R | S,
	KEY_S | S, KEY_T | S, KEY_U | S, KEY_V | S, KEY_W | S, KEY_X | S, KEY_Y | S, KEY_Z | S,
	KEY_LEFTBRACE, KEY_BACKSLASH, KEY_RIGHTBRACE, KEY_6 | S, KEY_MINUS | S, KEY_GRAVE,			/* [\]^_` */
	KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M,
	KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
	KEY_LEFTBRACE | S, KEY_BACKSLASH | S, KEY_RIGHTBRACE | S, KEY_GRAVE | S,				/* {|}~ */
};
#undef S

int uin_type_char(uint32_t cp)
{
	int code, shift;

	if (cp == '\n' || cp == '\r')
		code = KEY_ENTER, shift = 0;
	else if (cp == '\t')
		code = KEY_TAB, shift = 0;
	else if (cp == 8)
		code = KEY_BACKSPACE, shift = 0;
	else if (cp >= 0x20 && cp < 0x7f)
		code = ascii[cp - 0x20] & 0x7fff, shift = ascii[cp - 0x20] >> 15;
	else
		return -1;
	if (shift)
		uin_key(D_KBD, KEY_LEFTSHIFT, 1);
	uin_tap(D_KBD, code);
	if (shift)
		uin_key(D_KBD, KEY_LEFTSHIFT, 0);
	return 0;
}
