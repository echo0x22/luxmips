/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd input: the VF320 infrared remote, USB keyboards and mice, a USB game controller (all
 * /dev/input/event*, grabbed with EVIOCGRAB while the game runs, rescanned every 3 s for
 * devices plugged in later) and the controlling terminal when started from SSH. Everything
 * becomes events in a small queue that the Java side (LuxInput) reads once per frame with
 * ls_poll(); what a remote key does in the game is decided there (LuxRemote: it depends on
 * SPD's screens).
 *
 * Handled here, because they must work whatever the game does: the LuxMIPS system panel (hold
 * MENU 0.7 s, or MENU then INPUT within 0.7 s, or the controller's PS button) runs as a modal
 * loop inside ls_poll(), so the game is frozen and silent while it is open; and the legend key
 * (INPUT held 0.5 s, the controller's touchpad).
 *
 * SSH terminal (started from a shell): arrows = D-pad, Enter = OK, Backspace = BACK, m = MENU
 * (hold m, or m then i: panel), i/Tab = INPUT, p/Space = PLAY, -/+ = VOL, 0 = MUTE, Esc and
 * letters go to the game as keyboard keys, Ctrl-C quits. Terminals send no key-up: keys are
 * released 140 ms after the last repeat (as in luxcube). */
#include "luxspd.h"
#include "../luxvol/luxvol.h"
#include "../luxgame.h"	/* after luxvol.h: luxgame_vol_change */
#define LUXMENU_GAME_INPUT
#include "../luxmenu/gamepad_focus.h"
#include "../luxpadmap.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>

#define PANEL_HOLD_MS	700
#define PANEL_SEQ_MS	700
#define HELP_HOLD_MS	500
#define TERM_HOLD_MS	140
#define REPEAT_DELAY	400
#define REPEAT_MS	150

/* ---- event queue ---- */
#define QN 256
static int32_t queue[QN][4];
static unsigned q_head, q_tail;

void ls_push_event(int type, int code, int value, int extra)
{
	if (q_tail - q_head >= QN)
		return;			/* full: drop (never in practice, it is read every frame) */
	queue[q_tail % QN][0] = type;
	queue[q_tail % QN][1] = code;
	queue[q_tail % QN][2] = value;
	queue[q_tail % QN][3] = extra;
	q_tail++;
}

/* ---- remote ---- */
static struct { uint8_t down; uint32_t since; } rk[RK_N];
static uint32_t menu_since, menu_tapped;		/* 0 = none */

/* ---- devices ---- */
#define MAX_DEV 16
#define DEV_REMOTE	1
#define DEV_KEYBOARD	2
#define DEV_MOUSE	4
#define DEV_PAD		8
#define DEV_PADTOUCH	16	/* the controller's touchpad as its own device (hid-playstation) */
static struct dev { int fd, kind; char node[24]; struct luxmenu_pad_focus focus; } devs[MAX_DEV];
static int ndev, use_devices, shift_held;
static uint32_t last_scan;

/* ---- terminal ---- */
static struct termios term_orig;
static int term_raw;
static struct { int r; uint32_t until; } term_held[4];

/* ---- system panel ---- */
static int panel_open, panel_request, panel_sel, panel_dirty, vol_level, vol_muted, quit_chosen;
static void panel_run(void);
static void panel_key(int r, int value);

/* ---- game controller ---- */
/* button and axis codes: ../luxpadmap.h (luxpad's map file, else the layout of the driver);
 * PB_CROSS..PB_R3 are LUXPAD_CROSS..LUXPAD_R3 */
#define PAD_DEAD	12	/* % of the stick range */
static struct {
	int dev, used;
	int code[PB_N];
	int lx, ly, rx, ry, hx, hy;
	int min[ABS_CNT], max[ABS_CNT], val[ABS_CNT];
	int sent_axis[4], hat_x, hat_y;
	uint8_t help;
	uint8_t dir_held[4];
	uint32_t dir_since[4], dir_rep[4];
} pad = { .dev = -1 };

int ls_input_help(void)
{
	return pad.help || (rk[RK_INPUT].down && ls_now_ms() - rk[RK_INPUT].since >= HELP_HOLD_MS);
}

/*########################################################################################################################*
*-------------------------------------------------------Remote------------------------------------------------------------*
*#########################################################################################################################*/
static void open_panel(void)
{
	panel_request = 1;
}

static void remote_event(int r, int value, uint32_t now)
{
	static int rem_qs_key[RK_N];
	if (r < 0)
		return;
	if (panel_open) {
		panel_key(r, value);
		return;
	}
	if (value == 2)
		return;			/* the game makes its own repeats */
	if (value == 1) {
		if (rk[r].down)
			return;
		rk[r].down = 1;
		rk[r].since = now;
		if (r == RK_MENU)
			menu_since = now ? now : 1;
		/* MENU tapped, then INPUT: the panel (the remote cannot send both at once) */
		if (r == RK_INPUT && menu_tapped && now - menu_tapped < PANEL_SEQ_MS) {
			menu_tapped = 0;
			rk[r].down = 0;
			open_panel();
			return;
		}
		/* Instant dungeon quickslots on remote: PLAY/VOL+ = Slot 1, VOL- = Slot 2 */
		if (ls_ctx == LS_CTX_WALK && (r == RK_PLAY || r == RK_VOLUP || r == RK_VOLDN)) {
			int k = (r == RK_VOLDN) ? KEY_2 : KEY_1;
			rem_qs_key[r] = k;
			ls_push_event(LS_EV_KEY, k, 1, 0);
			return;
		}
		ls_push_event(LS_EV_REMOTE, r, 1, 0);
		return;
	}
	if (!rk[r].down)
		return;
	rk[r].down = 0;
	if (r == RK_MENU && menu_since) {
		menu_since = 0;
		menu_tapped = now ? now : 1;
	}
	if (rem_qs_key[r]) {
		ls_push_event(LS_EV_KEY, rem_qs_key[r], 0, 0);
		rem_qs_key[r] = 0;
		return;
	}
	ls_push_event(LS_EV_REMOTE, r, 0, 0);
}

static void remote_tick(uint32_t now)
{
	if (menu_since && now - menu_since >= PANEL_HOLD_MS) {
		menu_since = 0;
		menu_tapped = 0;
		open_panel();
	}
}

/*########################################################################################################################*
*-----------------------------------------------------System panel--------------------------------------------------------*
*#########################################################################################################################*/
static void vol_change(int step)
{
	luxgame_vol_change(&vol_level, &vol_muted, step, ls_standin, LS_NAME);
}

static void panel_key(int r, int value)
{
	if (value == 0)
		return;
	/* held keys repeat only where that makes sense: selection and volume */
	if (value == 2 && r != RK_UP && r != RK_DOWN && r != RK_LEFT && r != RK_RIGHT && r != RK_VOLDN && r != RK_VOLUP)
		return;
	panel_dirty = 1;
	switch (r) {
	case RK_UP: panel_sel = (panel_sel + LS_PANEL_ITEMS - 1) % LS_PANEL_ITEMS; break;
	case RK_DOWN: panel_sel = (panel_sel + 1) % LS_PANEL_ITEMS; break;
	case RK_LEFT: case RK_RIGHT: case RK_VOLDN: case RK_VOLUP:
		if (panel_sel == 0 || r == RK_VOLDN || r == RK_VOLUP) {
			vol_change((r == RK_RIGHT || r == RK_VOLUP) ? 1 : -1);
		}
		break;
	case RK_MUTE:
		vol_change(0);
		break;
	case RK_OK:
		if (panel_sel == 1) {
			panel_open = 0;
		} else if (panel_sel == 2) {
			panel_open = 0;
			quit_chosen = 1;
		} else {
			vol_change(0);
		}
		break;
	case RK_BACK: case RK_MENU: case RK_INPUT:
		panel_open = 0;
		break;
	}
}

static void poll_sources(uint32_t now);

/* Modal: the game does not run while the panel is open (we are inside the game's frame). */
static void panel_run(void)
{
	int r;

	panel_request = 0;
	if (panel_open)
		return;
	luxvol_load(&vol_level, &vol_muted);
	panel_open = 1;
	panel_sel = 0;
	panel_dirty = 1;
	ls_quiet = 1;
	fprintf(stderr, LS_NAME ": system panel\n");
	while (panel_open) {
		poll_sources(ls_now_ms());
		if (panel_dirty && panel_open) {
			ls_panel_draw(panel_sel, vol_level, vol_muted);
			panel_dirty = 0;
		}
		ls_display_flush();
		usleep(15000);
	}
	ls_quiet = 0;
	for (r = 0; r < RK_N; r++)	/* keys still held come back as fresh presses */
		rk[r].down = 0;
	menu_since = menu_tapped = 0;
	ls_legend_reset();
	ls_push_event(LS_EV_PANEL, 0, 0, 0);
	if (quit_chosen)
		ls_push_event(LS_EV_QUIT, 0, 0, 0);
	fprintf(stderr, LS_NAME ": system panel closed%s\n", quit_chosen ? ", leaving" : "");
}

/*########################################################################################################################*
*-------------------------------------------------Keyboard and mouse------------------------------------------------------*
*#########################################################################################################################*/
/* US layout characters for text fields */
static int key_char(unsigned code, int shift)
{
	static const char *lower = "1234567890-=qwertyuiop[]asdfghjkl;'`\\zxcvbnm,./";
	static const char *upper = "!@#$%^&*()_+QWERTYUIOP{}ASDFGHJKL:\"~|ZXCVBNM<>?";
	static const unsigned short codes[] = {
		KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0, KEY_MINUS, KEY_EQUAL,
		KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P, KEY_LEFTBRACE, KEY_RIGHTBRACE,
		KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_SEMICOLON, KEY_APOSTROPHE,
		KEY_GRAVE, KEY_BACKSLASH, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M, KEY_COMMA, KEY_DOT,
		KEY_SLASH,
	};
	unsigned i;

	if (code == KEY_SPACE)
		return ' ';
	if (code == KEY_ENTER || code == KEY_KPENTER)
		return '\n';
	if (code == KEY_BACKSPACE)
		return 8;
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
		if (codes[i] == code)
			return shift ? upper[i] : lower[i];
	return 0;
}

static void kbd_event(unsigned code, int value)
{
	if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT)
		shift_held = value != 0;
	ls_push_event(LS_EV_KEY, (int)code, value, value ? key_char(code, shift_held) : 0);
}

/*########################################################################################################################*
*--------------------------------------------------Game controller--------------------------------------------------------*
*#########################################################################################################################*/
static void pad_open(int fd, int idx)
{
	struct luxpad_map m;
	int i;

	pad.dev = idx;
	for (i = 0; i <= ABS_HAT3Y && i < ABS_CNT; i++) {
		struct input_absinfo a;

		if (!ioctl(fd, EVIOCGABS(i), &a)) {
			pad.min[i] = a.minimum;
			pad.max[i] = a.maximum;
			pad.val[i] = a.value;
		}
	}
	luxpad_map_load(fd, &m);
	memset(pad.code, 0, sizeof(pad.code));
	for (i = 0; i < LUXPAD_NBTN && i < PB_N; i++)
		pad.code[i] = m.btn[i];
	pad.lx = m.lx; pad.ly = m.ly; pad.rx = m.rx; pad.ry = m.ry; pad.hx = m.hx; pad.hy = m.hy;
	memset(pad.sent_axis, 0, sizeof(pad.sent_axis));
	pad.hat_x = pad.hat_y = 0;
	ls_push_event(LS_EV_PAD_CONNECT, 0, 1, 0);
	fprintf(stderr, LS_NAME ": controller %04x:%04x %s%s\n", m.vendor, m.product, m.driver[0] ? m.driver : "(no driver)",
		m.from_file ? " (luxpad map)" : "");
}

static void pad_lost(void)
{
	pad.dev = -1;
	pad.help = 0;
	ls_push_event(LS_EV_PAD_CONNECT, 0, 0, 0);
	fprintf(stderr, LS_NAME ": controller unplugged\n");
}

/* -1000..1000 with a dead zone */
static int pad_axis(int code)
{
	int mid, half, v;

	if (code < 0 || code >= ABS_CNT)
		return 0;
	mid = (pad.max[code] + pad.min[code] + 1) / 2;
	half = (pad.max[code] - pad.min[code]) / 2;
	if (half <= 0)
		return 0;
	v = (pad.val[code] - mid) * 1000 / half;
	if (v > -PAD_DEAD * 10 && v < PAD_DEAD * 10)
		return 0;
	return v > 1000 ? 1000 : v < -1000 ? -1000 : v;
}

static void pad_button(int which, int down)
{
	static int pad_qs_key[PB_N];
	if (panel_open) {			/* the panel takes the controller too */
		if (down)
			panel_key(which == PB_CROSS ? RK_OK : which == PB_L1 ? RK_VOLDN : which == PB_R1 ? RK_VOLUP : RK_BACK, 1);
		return;
	}
	if (which == PB_TOUCH) {		/* held: the legend */
		pad.help = (uint8_t)down;
		return;
	}
	if (which == PB_PS) {
		if (down)
			open_panel();
		return;
	}
	/* Instant 1-tap quickslots in dungeon WALK mode: L1/R1/L2/R2 -> Quickslots 1..4 */
	if (!down && which >= 0 && which < PB_N && pad_qs_key[which]) {
		ls_push_event(LS_EV_KEY, pad_qs_key[which], 0, 0);
		pad_qs_key[which] = 0;
		return;
	}
	if (down && ls_ctx == LS_CTX_WALK) {
		int k = which == PB_L1 ? KEY_1 : which == PB_R1 ? KEY_2
		      : which == PB_L2 ? KEY_3 : which == PB_R2 ? KEY_4 : 0;
		if (k) {
			pad_qs_key[which] = k;
			ls_push_event(LS_EV_KEY, k, 1, 0);
			return;
		}
	}
	ls_push_event(LS_EV_PAD_BUTTON, which, down, 0);
}

static void pad_tick(uint32_t now);

static void pad_hat_buttons(int value, int *previous, int negative, int positive)
{
	int dir = (value > 0) - (value < 0);

	if (dir == *previous)
		return;
	if (*previous)
		ls_push_event(LS_EV_PAD_BUTTON, *previous < 0 ? negative : positive, 0, 0);
	if (dir)
		ls_push_event(LS_EV_PAD_BUTTON, dir < 0 ? negative : positive, 1, 0);
	*previous = dir;
}

static void pad_event(const struct input_event *ev, uint32_t now)
{
	int i;

	if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
		if (panel_open)
			pad_tick(now);
		else {
			pad_hat_buttons(pad.val[pad.hx], &pad.hat_x, PB_DLEFT, PB_DRIGHT);
			pad_hat_buttons(pad.val[pad.hy], &pad.hat_y, PB_DUP, PB_DDOWN);
		}
	} else if (ev->type == EV_KEY && ev->value != 2) {
		for (i = 0; i < PB_N && pad.code[i] != ev->code; i++)
			;
		if (i < PB_N)
			pad_button(i, ev->value);
	} else if (ev->type == EV_ABS && ev->code < ABS_CNT) {
		pad.val[ev->code] = ev->value;
	}
}

/* Coalesce analog motion per game poll. The panel also handles held-key repeat here. */
static void pad_tick(uint32_t now)
{
	int codes[4] = { pad.lx, pad.ly, pad.rx, pad.ry }, i, hx, hy;

	if (pad.dev < 0)
		return;
	hx = pad.val[pad.hx] < 0 ? -1 : pad.val[pad.hx] > 0;
	hy = pad.val[pad.hy] < 0 ? -1 : pad.val[pad.hy] > 0;
	if (panel_open) {
		int want[4] = { hy < 0 || pad_axis(pad.ly) < -500, hy > 0 || pad_axis(pad.ly) > 500,
				hx < 0 || pad_axis(pad.lx) < -500, hx > 0 || pad_axis(pad.lx) > 500 };

		for (i = 0; i < 4; i++) {
			if (want[i] && (!pad.dir_held[i] || (now - pad.dir_since[i] >= REPEAT_DELAY && now - pad.dir_rep[i] >= REPEAT_MS))) {
				if (!pad.dir_held[i])
					pad.dir_since[i] = now;
				pad.dir_rep[i] = now;
				panel_key(RK_UP + i, pad.dir_held[i] ? 2 : 1);
			}
			pad.dir_held[i] = (uint8_t)want[i];
		}
		return;
	}
	memset(pad.dir_held, 0, sizeof(pad.dir_held));
	for (i = 0; i < 4; i++) {
		int v = pad_axis(codes[i]);

		if (v != pad.sent_axis[i]) {
			pad.sent_axis[i] = v;
			ls_push_event(LS_EV_PAD_AXIS, i, v, 0);	/* 0 LX, 1 LY, 2 RX, 3 RY */
		}
	}
}

/*########################################################################################################################*
*-------------------------------------------------------Devices-----------------------------------------------------------*
*#########################################################################################################################*/
#define NBITS(n)	((n) / 8 + 1)
#define HAS(bits, b)	((bits)[(b) / 8] >> ((b) % 8) & 1)

static void scan_devices(void)
{
	struct dirent *de;
	DIR *dir = opendir("/dev/input");

	while (dir && (de = readdir(dir)) && ndev < MAX_DEV) {
		unsigned char ev[NBITS(EV_MAX)], keys[NBITS(KEY_MAX)], rel[NBITS(REL_MAX)];
		char path[300], name[64] = "?";
		int fd, i, kind = 0, known = 0;

		if (strncmp(de->d_name, "event", 5))
			continue;
		for (i = 0; i < ndev; i++)
			known |= !strcmp(devs[i].node, de->d_name);
		if (known)
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		memset(ev, 0, sizeof(ev));
		memset(keys, 0, sizeof(keys));
		memset(rel, 0, sizeof(rel));
		ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
		ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel);
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		if (luxpad_is_gamepad(fd) && pad.dev < 0)
			kind |= DEV_PAD;
		else if (luxpad_is_pad_touchpad(fd))
			kind |= DEV_PADTOUCH;
		else if (HAS(ev, EV_KEY) && HAS(keys, KEY_A) && HAS(keys, KEY_Z) && HAS(keys, KEY_SPACE))
			kind |= DEV_KEYBOARD;		/* its arrows/Home are keyboard keys, never the remote's */
		else if (HAS(ev, EV_KEY) && (HAS(keys, KEY_OK) || HAS(keys, KEY_MENU) || HAS(keys, KEY_HOME)))
			kind |= DEV_REMOTE;
		if (HAS(ev, EV_REL) && HAS(rel, REL_X) && HAS(keys, BTN_LEFT))
			kind |= DEV_MOUSE;
		if (!kind) {
			close(fd);
			continue;
		}
		if (kind & DEV_PAD) luxmenu_pad_open(&devs[ndev].focus, fd);
		else ioctl(fd, EVIOCGRAB, 1);
		devs[ndev].fd = fd;
		devs[ndev].kind = kind;
		snprintf(devs[ndev].node, sizeof(devs[ndev].node), "%.20s", de->d_name);
		if (kind & DEV_PAD)
			pad_open(fd, ndev);
		ndev++;
		fprintf(stderr, LS_NAME ": %s \"%s\":%s%s%s%s\n", path, name, kind & DEV_REMOTE ? " remote" : "",
			kind & DEV_KEYBOARD ? " keyboard" : "", kind & DEV_MOUSE ? " mouse" : "", kind & DEV_PAD ? " controller" : "");
	}
	if (dir)
		closedir(dir);
}

static void poll_devices(uint32_t now)
{
	struct input_event ev;
	int i;

	if (!use_devices)
		return;
	if (now - last_scan > 3000) {	/* keyboards, mice, controllers plugged in later */
		last_scan = now;
		scan_devices();
	}
	for (i = 0; i < ndev; i++) {
		ssize_t n;

		while ((n = luxmenu_pad_read(devs[i].kind & DEV_PAD ? &devs[i].focus : NULL, devs[i].fd, &ev)) == (ssize_t)sizeof(ev)) {
			if (devs[i].kind & DEV_PAD) {
				pad_event(&ev, now);
				continue;
			}
			if (devs[i].kind & DEV_PADTOUCH) {	/* only its click: the touchpad button */
				if (ev.type == EV_KEY && ev.code == BTN_LEFT && ev.value != 2 && pad.dev >= 0)
					pad_button(PB_TOUCH, ev.value);
				continue;
			}
			if (ev.type == EV_KEY) {
				int r = (devs[i].kind & DEV_REMOTE) ? luxgame_remote_code(ev.code) : -1;

				if (r >= 0)
					remote_event(r, ev.value, now);
				else if (ev.code == BTN_LEFT || ev.code == BTN_RIGHT || ev.code == BTN_MIDDLE) {
					if (!panel_open && ev.value != 2)
						ls_push_event(LS_EV_MOUSE_BUTTON, ev.code == BTN_LEFT ? 0 : ev.code == BTN_RIGHT ? 1 : 2, ev.value != 0, 0);
				} else if (devs[i].kind & DEV_KEYBOARD) {
					if (panel_open) {	/* keyboard in the panel: arrows/Enter/Esc */
						int pr = ev.code == KEY_UP ? RK_UP : ev.code == KEY_DOWN ? RK_DOWN : ev.code == KEY_LEFT ? RK_LEFT :
							 ev.code == KEY_RIGHT ? RK_RIGHT : ev.code == KEY_ENTER ? RK_OK : ev.code == KEY_ESC ? RK_BACK : -1;

						if (pr >= 0)
							panel_key(pr, ev.value);
					} else {
						kbd_event(ev.code, ev.value);
					}
				}
			} else if (ev.type == EV_REL && !panel_open) {
				if (ev.code == REL_WHEEL)
					ls_push_event(LS_EV_WHEEL, 0, ev.value, 0);
				else if (ev.code == REL_X)
					ls_push_event(LS_EV_MOUSE_MOVE, ev.value, 0, 0);
				else if (ev.code == REL_Y)
					ls_push_event(LS_EV_MOUSE_MOVE, 0, ev.value, 0);
			}
		}
		if (n < 0 && errno == ENODEV) {	/* unplugged */
			if (devs[i].kind & DEV_PAD)
				pad_lost();
			close(devs[i].fd);
			devs[i] = devs[--ndev];
			if (pad.dev == ndev)
				pad.dev = i;
			i--;
		}
	}
}

/*########################################################################################################################*
*------------------------------------------------------SSH terminal-------------------------------------------------------*
*#########################################################################################################################*/
static void term_remote(int r, uint32_t now)
{
	int i, slot = -1;

	for (i = 0; i < 4; i++) {
		if (term_held[i].r == r + 1) {
			term_held[i].until = now + TERM_HOLD_MS;
			remote_event(r, 2, now);
			return;
		}
		if (!term_held[i].r && slot < 0)
			slot = i;
	}
	remote_event(r, 1, now);
	if (slot >= 0) {
		term_held[slot].r = r + 1;
		term_held[slot].until = now + 4 * TERM_HOLD_MS;
	} else {
		remote_event(r, 0, now);
	}
}

static void term_key(int code, int ch)
{
	if (panel_open)
		return;
	ls_push_event(LS_EV_KEY, code, 1, ch);
	ls_push_event(LS_EV_KEY, code, 0, 0);
}

static int letter_code(char c)
{
	static const char *row = "qwertyuiopasdfghjklzxcvbnm";
	static const unsigned char codes[] = { KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P,
		KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M };
	const char *p = strchr(row, c);

	return p ? codes[p - row] : 0;
}

static void poll_terminal(uint32_t now)
{
	unsigned char b[64];
	ssize_t n, i;
	int t;

	if (!term_raw)
		return;
	n = read(0, b, sizeof(b));
	for (i = 0; i < n; i++) {
		unsigned char c = b[i];

		if (c == 0x1b && i + 2 < n && b[i + 1] == '[') {
			c = b[i + 2];
			i += 2;
			if (c >= 'A' && c <= 'D')
				term_remote(c == 'A' ? RK_UP : c == 'B' ? RK_DOWN : c == 'C' ? RK_RIGHT : RK_LEFT, now);
			continue;
		}
		switch (c) {
		case '\r': case '\n': term_remote(RK_OK, now); break;
		case 0x7f: case 8: term_remote(RK_BACK, now); break;
		case 'm': term_remote(RK_MENU, now); break;
		case 'i': case '\t': term_remote(RK_INPUT, now); break;
		case 'p': case ' ': term_remote(RK_PLAY, now); break;
		case '-': term_remote(RK_VOLDN, now); break;
		case '+': case '=': term_remote(RK_VOLUP, now); break;
		case '0': term_remote(RK_MUTE, now); break;
		case 0x1b: term_key(KEY_ESC, 0); break;
		case 3: raise(SIGINT); break;		/* Ctrl-C */
		default:
			if (c >= 'a' && c <= 'z' && letter_code((char)c))
				term_key(letter_code((char)c), c);
			else if (c >= '1' && c <= '9')
				term_key(KEY_1 + (c - '1'), c);
		}
	}
	for (t = 0; t < 4; t++)
		if (term_held[t].r && (int32_t)(now - term_held[t].until) >= 0) {
			remote_event(term_held[t].r - 1, 0, now);
			term_held[t].r = 0;
		}
}

/*########################################################################################################################*
*--------------------------------------------------------Polling----------------------------------------------------------*
*#########################################################################################################################*/
static void poll_sources(uint32_t now)
{
	poll_devices(now);
	poll_terminal(now);
	remote_tick(now);
	pad_tick(now);
}

void ls_input_poll(void)
{
	poll_sources(ls_now_ms());
	if (panel_request)
		panel_run();
}

static int polled;

/* Java: once per frame until it returns 0 */
int32_t ls_poll(void *ev)
{
	if (q_head == q_tail && !polled) {
		polled = 1;
		ls_input_poll();
	}
	if (q_head == q_tail) {
		polled = 0;
		return 0;
	}
	memcpy(ev, queue[q_head % QN], sizeof(queue[0]));
	q_head++;
	return 1;
}

void ls_input_init(void)
{
	const char *in = getenv("LUXSPD_INPUT"), *term = getenv("LUXSPD_TERMINAL");

	/* laptop stand-in: never grab the laptop's keyboard unless asked */
	use_devices = !ls_standin || (in && !strcmp(in, "1"));
	if (use_devices)
		scan_devices();
	last_scan = ls_now_ms();
	if (isatty(0) && (!ls_standin || (term && !strcmp(term, "1"))) && !tcgetattr(0, &term_orig)) {
		struct termios t = term_orig;

		t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
		t.c_cc[VMIN] = 0;
		t.c_cc[VTIME] = 0;
		if (!tcsetattr(0, TCSANOW, &t)) {
			term_raw = 1;
			fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
			fprintf(stderr, LS_NAME ": terminal keys: arrows Enter Backspace, m menu, i input, p play, -/+ vol, 0 mute, Ctrl-C quits\n");
		}
	}
}

void ls_input_close(void)
{
	int i;

	for (i = 0; i < ndev; i++)
		close(devs[i].fd);	/* also releases the grab */
	ndev = 0;
	if (term_raw) {
		fcntl(0, F_SETFL, fcntl(0, F_GETFL) & ~O_NONBLOCK);
		tcsetattr(0, TCSANOW, &term_orig);
		term_raw = 0;
	}
}
