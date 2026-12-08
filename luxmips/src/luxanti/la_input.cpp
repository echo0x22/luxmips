/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti input: the VF320 infrared remote, a USB game controller (DualSense on hid-generic),
 * USB keyboards and mice (all /dev/input/event*, grabbed with EVIOCGRAB while the game runs),
 * the controlling terminal when started from SSH, and test scripts (LUXANTI_SCRIPT).
 *
 * Everything becomes ordinary Luanti input (keys with SDL scancodes, mouse buttons, relative
 * mouse motion for the camera, gamepad buttons/axes), so Luanti's own key settings apply.
 * An IR remote sends one key at a time, so the D-pad has two modes, switched with INPUT:
 *
 *   key        playing                              a Luanti menu / inventory is open
 *   up/down    WALK: walk (W/S)  LOOK: look up/down  move the pointer
 *   left/right turn (slow for 1/4 s, then faster)    move the pointer
 *   input      switch WALK <-> LOOK                 -
 *   ok         place / use (right mouse button)     click (left mouse button)
 *   back       dig (left mouse button)              close (Escape)
 *   play       jump (Space)                         right click (split a stack)
 *   vol- vol+  previous / next hotbar slot          scroll (mouse wheel)
 *   mute       inventory (I)                        close the inventory (I)
 *   menu       pause menu (Escape, on release)      close (Escape)
 *   menu held 0.7 s, or menu then input within 0.7 s: the LuxMIPS system panel
 *
 * Controller: Luanti's own gamepad bindings while playing (left stick walks, right stick looks,
 * cross jumps, circle sneaks, square = aux1, triangle inventory, R2 digs, L2 places, L1/R1
 * hotbar, options pauses, D-pad: up zoom, down drop, left fly, right screenshot); in menus the
 * left stick / D-pad move the pointer, cross clicks, square right-clicks, circle closes, L1/R1
 * scroll. PS or the touchpad opens the system panel.
 *
 * System panel (rule for every LuxMIPS game): the game is frozen (modal loop here; the build
 * wraps clock_gettime, so Luanti's client and server threads see no time pass), silent; VOLUME
 * (luxvol.h), RESUME, EXIT GAME (Luanti saves the world and quits). */
#include "luxanti.h"
#include "la_irr.h"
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

#define PANEL_HOLD_MS	700	/* menu held this long: system panel */
#define PANEL_SEQ_MS	700	/* menu tapped, then input within this time: system panel */
#define REPEAT_DELAY	400	/* hotbar / wheel repeat while a key is held */
#define REPEAT_MS	180
#define TERM_HOLD_MS	140	/* terminal keys: released after this long without a repeat */
#define MOUSE_SENS	0.2f	/* Luanti's default mouse_sensitivity: degrees per mouse unit */

volatile int la_quiet;

/* ---- remote keys (RK_* from luxgame.h) ---- */

/* what a held remote key does (so that its release undoes exactly that) */
enum { ACT_NONE, ACT_KEY, ACT_MOUSE, ACT_TURN, ACT_LOOK, ACT_POINTER, ACT_REPEAT };
static struct rkey {
	uint8_t down, act;
	uint8_t sc;			/* ACT_KEY / ACT_REPEAT: scancode; ACT_MOUSE: button 1/3 */
	int8_t wheel;			/* ACT_REPEAT: wheel step instead of a key */
	uint32_t since, last_rep;
} rk[RK_N];

/* SDL scancodes (USB HID usages) used here */
#define SC_A 4
#define SC_B 5
#define SC_D 7
#define SC_I 12
#define SC_N 17
#define SC_S 22
#define SC_W 26
#define SC_ENTER 40
#define SC_ESC 41
#define SC_SPACE 44

static int mode = LA_WALK;
static uint32_t menu_since, menu_tapped;	/* 0 = none */
static int menu_tap_paused;			/* the last short MENU opened the pause menu */
static float look_dx, look_dy;			/* camera motion (mouse units) accumulated this frame */
static float ptr_fx, ptr_fy;			/* pointer sub-pixel remainder */
static int panel_open, panel_request, panel_sel, panel_dirty, vol_level, vol_muted;
static int panel_pad_dir = -1;
static uint32_t panel_pad_since, panel_pad_repeat;
static int quit_request;
static uint32_t last_tick;

/* ---- devices ---- */
#define MAX_DEV 16
#define DEV_REMOTE	1
#define DEV_KEYBOARD	2
#define DEV_MOUSE	4
#define DEV_PAD		8
static struct dev { int fd, kind; char node[24]; struct luxmenu_pad_focus focus; } devs[MAX_DEV];
static int ndev, use_devices;
static uint32_t last_scan;
static int kbd_shift, kbd_ctrl;

/* ---- terminal ---- */
static struct termios term_orig;
static int term_raw;
static struct { int r; uint32_t until; } term_held[4];

static int pad_used;

/*########################################################################################################################*
*-----------------------------------------------------Luanti events-------------------------------------------------------*
*#########################################################################################################################*/
static void post_key(int sc, int down, wchar_t ch = 0)
{
	SEvent ev{};
	Keycode k = la_key_from_scancode((u32)sc);

	ev.EventType = EET_KEY_INPUT_EVENT;
	ev.KeyInput.Key = std::holds_alternative<EKEY_CODE>(k) ? std::get<EKEY_CODE>(k) : (EKEY_CODE)KEY_UNKNOWN;
	ev.KeyInput.Char = ch;
	ev.KeyInput.SystemKeyCode = (u32)sc;
	ev.KeyInput.PressedDown = down != 0;
	ev.KeyInput.Shift = kbd_shift != 0;
	ev.KeyInput.Control = kbd_ctrl != 0;
	la_post_event(ev);
}

static void tap_key(int sc)
{
	post_key(sc, 1);
	post_key(sc, 0);
}

static u32 mouse_buttons;

/* a mouse event at (x, y), with the buttons held now */
static SEvent mouse_at(EMOUSE_INPUT_EVENT what, int x, int y)
{
	SEvent ev{};

	ev.EventType = EET_MOUSE_INPUT_EVENT;
	ev.MouseInput.Event = what;
	ev.MouseInput.X = x;
	ev.MouseInput.Y = y;
	ev.MouseInput.ButtonStates = mouse_buttons;
	return ev;
}

/* ... at the pointer */
static SEvent mouse_here(EMOUSE_INPUT_EVENT what)
{
	int x, y;

	la_cursor_get(&x, &y);
	return mouse_at(what, x, y);
}

/* button: 1 left, 2 middle, 3 right (Luanti's MOUSE_BUTTON_n) */
static void post_button(int button, int down)
{
	EMOUSE_INPUT_EVENT what;

	if (down)
		mouse_buttons |= 1u << (button - 1);
	else
		mouse_buttons &= ~(1u << (button - 1));
	switch (button) {
	case 1: what = down ? EMIE_LMOUSE_PRESSED_DOWN : EMIE_LMOUSE_LEFT_UP; break;
	case 3: what = down ? EMIE_RMOUSE_PRESSED_DOWN : EMIE_RMOUSE_LEFT_UP; break;
	default: what = down ? EMIE_MMOUSE_PRESSED_DOWN : EMIE_MMOUSE_LEFT_UP; break;
	}
	SEvent ev = mouse_here(what);

	ev.MouseInput.Button = (u32)button;
	la_post_event(ev);
}

static void post_wheel(int step)
{
	SEvent ev = mouse_here(EMIE_MOUSE_WHEEL);

	ev.MouseInput.Wheel = step > 0 ? 1.0f : -1.0f;
	la_post_event(ev);
}

/* pointer motion: at (x, y) now, (dx, dy) since the last one */
static void post_moved(int x, int y, int dx, int dy)
{
	SEvent ev = mouse_at(EMIE_MOUSE_MOVED, x, y);

	ev.MouseInput.XRel = dx;
	ev.MouseInput.YRel = dy;
	la_post_event(ev);
}

/* the pointer in menus, absolute */
static void post_pointer(int dx, int dy)
{
	int x, y, w, h;

	la_cursor_get(&x, &y);
	la_game_size(&w, &h);
	x = x + dx < 0 ? 0 : x + dx >= w ? w - 1 : x + dx;
	y = y + dy < 0 ? 0 : y + dy >= h ? h - 1 : y + dy;
	la_cursor_set(x, y);
	post_moved(x, y, dx, dy);
}

/* relative motion in the game: the camera */
static void post_look(int dx, int dy)
{
	int x, y;

	if (!dx && !dy)
		return;
	la_cursor_get(&x, &y);
	post_moved(x, y, dx, dy);
}

static void post_pad_button(GamepadButton b, int down)
{
	SEvent ev{};

	ev.EventType = EET_GAMEPAD_BUTTON_EVENT;
	ev.GamepadButtonEvent.ID = 0;
	ev.GamepadButtonEvent.Button = b;
	ev.GamepadButtonEvent.PressedDown = down != 0;
	la_post_event(ev);
}

static void post_pad_axis(GamepadAxis a, int value)
{
	SEvent ev{};

	ev.EventType = EET_GAMEPAD_AXIS_EVENT;
	ev.GamepadAxisEvent.ID = 0;
	ev.GamepadAxisEvent.Axis = a;
	ev.GamepadAxisEvent.Value = (s16)(value > 32767 ? 32767 : value < -32768 ? -32768 : value);
	la_post_event(ev);
}

static int in_menu(void) { return !la_cursor_relative(); }

/*########################################################################################################################*
*---------------------------------------------------------Remote----------------------------------------------------------*
*#########################################################################################################################*/
static void key_release(int r)
{
	struct rkey *k = &rk[r];

	if (k->act == ACT_KEY)
		post_key(k->sc, 0);
	else if (k->act == ACT_MOUSE)
		post_button(k->sc, 0);
	k->act = ACT_NONE;
}

static void release_all(void)
{
	for (int r = 0; r < RK_N; r++)
		key_release(r);
	look_dx = look_dy = 0;
}

int la_input_mode(void) { return mode; }

static void set_mode(int m)
{
	if (m == mode)
		return;
	if (rk[RK_UP].act == ACT_KEY)
		key_release(RK_UP);
	if (rk[RK_DOWN].act == ACT_KEY)
		key_release(RK_DOWN);
	mode = m;
	la_legend_dirty();
}

static void hold_key(int r, int sc)
{
	rk[r].act = ACT_KEY;
	rk[r].sc = (uint8_t)sc;
	post_key(sc, 1);
}

static void hold_button(int r, int b)
{
	rk[r].act = ACT_MOUSE;
	rk[r].sc = (uint8_t)b;
	post_button(b, 1);
}

static void repeat_key(int r, int sc, int wheel)
{
	rk[r].act = ACT_REPEAT;
	rk[r].sc = (uint8_t)sc;
	rk[r].wheel = (int8_t)wheel;
	if (wheel)
		post_wheel(wheel);
	else
		tap_key(sc);
}

static void press_game(int r)
{
	switch (r) {
	case RK_UP: if (mode == LA_WALK) hold_key(r, SC_W); else rk[r].act = ACT_LOOK; break;
	case RK_DOWN: if (mode == LA_WALK) hold_key(r, SC_S); else rk[r].act = ACT_LOOK; break;
	case RK_LEFT: case RK_RIGHT: rk[r].act = ACT_TURN; break;
	case RK_OK: hold_button(r, 3); break;		/* place / use */
	case RK_BACK: hold_button(r, 1); break;		/* dig */
	case RK_PLAY: hold_key(r, SC_SPACE); break;	/* jump */
	case RK_VOLDN: repeat_key(r, SC_B, 0); break;	/* hotbar previous */
	case RK_VOLUP: repeat_key(r, SC_N, 0); break;	/* hotbar next */
	case RK_MUTE: tap_key(SC_I); break;		/* inventory */
	case RK_INPUT: set_mode(!mode); break;
	}
}

static void press_menu(int r)
{
	switch (r) {
	case RK_UP: case RK_DOWN: case RK_LEFT: case RK_RIGHT: rk[r].act = ACT_POINTER; break;
	case RK_OK: hold_button(r, 1); break;		/* click */
	case RK_PLAY: hold_button(r, 3); break;		/* right click */
	case RK_BACK: tap_key(SC_ESC); break;		/* close */
	case RK_VOLDN: repeat_key(r, 0, 1); break;	/* scroll */
	case RK_VOLUP: repeat_key(r, 0, -1); break;
	case RK_MUTE: tap_key(SC_I); break;		/* closes the inventory */
	}
}

static void menu_short(void)
{
	menu_tap_paused = !in_menu();
	tap_key(SC_ESC);				/* pause menu, or closes the open menu */
}

static void panel_key(int r, int value);

static void remote_event(int r, int value, uint32_t now)
{
	if (r < 0)
		return;
	if (value == 1)
		pad_used = 0;			/* the legend follows the last device used */
	if (panel_open) {
		if (value != 2)
			rk[r].down = (uint8_t)value;
		panel_key(r, value);
		return;
	}
	if (value == 2)
		return;
	if (value == 1) {
		if (rk[r].down)
			return;
		rk[r].down = 1;
		rk[r].since = rk[r].last_rep = now;
		if (r == RK_MENU) {
			menu_since = now ? now : 1;
			return;
		}
		/* MENU tapped, then INPUT: the panel (the remote cannot send both at once). Undo
		 * the pause menu the tap opened first. */
		if (r == RK_INPUT && menu_tapped && now - menu_tapped < PANEL_SEQ_MS) {
			menu_tapped = 0;
			if (menu_tap_paused && in_menu())
				tap_key(SC_ESC);
			panel_request = 1;
			return;
		}
		if (in_menu())
			press_menu(r);
		else
			press_game(r);
		return;
	}
	if (!rk[r].down)
		return;
	rk[r].down = 0;
	key_release(r);
	if (r == RK_MENU && menu_since) {
		menu_since = 0;
		menu_short();
		menu_tapped = now ? now : 1;
	}
}

/* turn/look rate while a D-pad key is held: 35 deg/s for the first quarter second (a tap
 * turns a few degrees, enough to aim at a node), then ramping up to 120 deg/s */
static int turn_rate(uint32_t held)
{
	if (held < 250)
		return 35;
	held -= 250;
	return held >= 500 ? 120 : 35 + (int)(held * 85 / 500);
}

/* pointer speed in menus: 60 px/s, ramping to 260 px/s (the picture is 288 px wide) */
static int ptr_rate(uint32_t held)
{
	if (held < 200)
		return 60;
	held -= 200;
	return held >= 600 ? 260 : 60 + (int)(held * 200 / 600);
}

static void remote_tick(uint32_t now, float dt)
{
	if (menu_since && now - menu_since >= PANEL_HOLD_MS) {
		menu_since = 0;
		menu_tapped = 0;
		panel_request = 1;
	}
	for (int r = 0; r < RK_N; r++) {
		struct rkey *k = &rk[r];

		if (!k->down)
			continue;
		if (k->act == ACT_REPEAT && now - k->since >= REPEAT_DELAY && now - k->last_rep >= REPEAT_MS) {
			k->last_rep = now;
			if (k->wheel)
				post_wheel(k->wheel);
			else
				tap_key(k->sc);
		}
		if ((k->act == ACT_TURN || k->act == ACT_LOOK) && !in_menu()) {
			float d = (float)turn_rate(now - k->since) * dt / MOUSE_SENS;

			if (r == RK_LEFT) look_dx -= d;
			if (r == RK_RIGHT) look_dx += d;
			if (r == RK_UP) look_dy -= d;
			if (r == RK_DOWN) look_dy += d;
		}
		if (k->act == ACT_POINTER && in_menu()) {
			float d = (float)ptr_rate(now - k->since) * dt;

			if (r == RK_LEFT) ptr_fx -= d;
			if (r == RK_RIGHT) ptr_fx += d;
			if (r == RK_UP) ptr_fy -= d;
			if (r == RK_DOWN) ptr_fy += d;
		}
		/* a key held across a menu opening or closing changes its meaning: drop it */
		if ((k->act == ACT_POINTER && !in_menu()) || ((k->act == ACT_TURN || k->act == ACT_LOOK) && in_menu()))
			k->act = ACT_NONE;
	}
}

/*########################################################################################################################*
*-----------------------------------------------------System panel--------------------------------------------------------*
*#########################################################################################################################*/
static void vol_change(int step)
{
	luxgame_vol_change(&vol_level, &vol_muted, step, la_standin, LA_NAME);
}

#define PANEL_ITEMS 3	/* VOLUME, RESUME, EXIT GAME */
static void panel_key(int r, int value)
{
	if (value == 0)
		return;
	/* held keys repeat only where that makes sense: selection and volume */
	if (value == 2 && r != RK_UP && r != RK_DOWN && r != RK_LEFT && r != RK_RIGHT && r != RK_VOLDN && r != RK_VOLUP)
		return;
	panel_dirty = 1;
	switch (r) {
	case RK_UP: panel_sel = (panel_sel + PANEL_ITEMS - 1) % PANEL_ITEMS; break;
	case RK_DOWN: panel_sel = (panel_sel + 1) % PANEL_ITEMS; break;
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
			quit_request = 1;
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
static void pad_tick(uint32_t now, float dt);
static void pad_release(void);

/* Modal: the game does not run while the panel is open (its clock is paused, so that it does
 * not catch up on the missed time afterwards). */
static void panel_run(void)
{
	if (panel_open)
		return;
	release_all();
	pad_release();
	panel_pad_dir = -1;
	luxvol_load(&vol_level, &vol_muted);
	panel_open = 1;
	panel_sel = 0;
	panel_dirty = 1;
	la_quiet = 1;
	la_clock_pause(1);
	la_legend_dirty();
	fprintf(stderr, LA_NAME ": system panel\n");
	while (panel_open) {
		uint32_t now = la_now_ms();
		panel_request = 0;
		poll_sources(now);
		if (panel_open)
			pad_tick(now, 0);
		if (panel_dirty && panel_open) {
			la_panel_draw(panel_sel, vol_level, vol_muted);
			panel_dirty = 0;
		}
		la_display_flush();
		usleep(15000);
	}
	la_clock_pause(0);
	memset(rk, 0, sizeof(rk));	/* keys still held come back as fresh presses */
	menu_since = menu_tapped = 0;
	la_quiet = 0;
	la_legend_dirty();		/* the bars show the game's legend again */
	fprintf(stderr, LA_NAME ": system panel closed%s\n", quit_request ? ": exit game" : "");
}

int la_input_menu(void)
{
	return panel_open ? 2 : in_menu() ? 1 : 0;
}

/*########################################################################################################################*
*-------------------------------------------------Keyboard and mouse------------------------------------------------------*
*#########################################################################################################################*/
/* Linux KEY_* -> SDL scancode (USB HID usage) */
static int linux_to_sc(unsigned code)
{
	static const char qrow[] = "QWERTYUIOP", arow[] = "ASDFGHJKL", zrow[] = "ZXCVBNM";

	if (code >= KEY_1 && code <= KEY_9) return 30 + (int)(code - KEY_1);
	if (code >= KEY_Q && code <= KEY_P) return 4 + (qrow[code - KEY_Q] - 'A');
	if (code >= KEY_A && code <= KEY_L) return 4 + (arow[code - KEY_A] - 'A');
	if (code >= KEY_Z && code <= KEY_M) return 4 + (zrow[code - KEY_Z] - 'A');
	if (code >= KEY_F1 && code <= KEY_F10) return 58 + (int)(code - KEY_F1);
	switch (code) {
	case KEY_0: return 39;
	case KEY_ENTER: case KEY_KPENTER: return 40;
	case KEY_ESC: return 41;
	case KEY_BACKSPACE: return 42;
	case KEY_TAB: return 43;
	case KEY_SPACE: return 44;
	case KEY_MINUS: return 45;
	case KEY_EQUAL: return 46;
	case KEY_LEFTBRACE: return 47;
	case KEY_RIGHTBRACE: return 48;
	case KEY_BACKSLASH: return 49;
	case KEY_SEMICOLON: return 51;
	case KEY_APOSTROPHE: return 52;
	case KEY_GRAVE: return 53;
	case KEY_COMMA: return 54;
	case KEY_DOT: return 55;
	case KEY_SLASH: return 56;
	case KEY_CAPSLOCK: return 57;
	case KEY_F11: return 68;
	case KEY_F12: return 69;
	case KEY_SYSRQ: return 70;
	case KEY_PAUSE: return 72;
	case KEY_INSERT: return 73;
	case KEY_HOME: return 74;
	case KEY_PAGEUP: return 75;
	case KEY_DELETE: return 76;
	case KEY_END: return 77;
	case KEY_PAGEDOWN: return 78;
	case KEY_RIGHT: return 79;
	case KEY_LEFT: return 80;
	case KEY_DOWN: return 81;
	case KEY_UP: return 82;
	case KEY_LEFTCTRL: return 224;
	case KEY_LEFTSHIFT: return 225;
	case KEY_LEFTALT: return 226;
	case KEY_RIGHTCTRL: return 228;
	case KEY_RIGHTSHIFT: return 229;
	case KEY_RIGHTALT: return 230;
	}
	return 0;
}

/* US layout characters for text fields (chat) */
static wchar_t key_char(unsigned code, int shift)
{
	static const char lo[] = "1234567890-=qwertyuiop[]asdfghjkl;'`\\zxcvbnm,./";
	static const char hi[] = "!@#$%^&*()_+QWERTYUIOP{}ASDFGHJKL:\"~|ZXCVBNM<>?";
	static const unsigned keys[] = {
		KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0, KEY_MINUS, KEY_EQUAL,
		KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P, KEY_LEFTBRACE, KEY_RIGHTBRACE,
		KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L, KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE,
		KEY_BACKSLASH, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M, KEY_COMMA, KEY_DOT, KEY_SLASH,
	};

	if (code == KEY_SPACE)
		return L' ';
	for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (keys[i] == code)
			return (wchar_t)(shift ? hi[i] : lo[i]);
	return 0;
}

static void kbd_event(unsigned code, int value)
{
	int sc = linux_to_sc(code);

	if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT)
		kbd_shift = value != 0;
	if (code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL)
		kbd_ctrl = value != 0;
	if (sc)
		post_key(sc, value != 0, value ? key_char(code, kbd_shift) : 0);
}

static void mouse_rel(unsigned code, int value)
{
	if (code == REL_WHEEL) {
		post_wheel(value);
		return;
	}
	if (code != REL_X && code != REL_Y)
		return;
	if (in_menu())
		post_pointer(code == REL_X ? value : 0, code == REL_Y ? value : 0);
	else if (code == REL_X)
		look_dx += (float)value;
	else
		look_dy += (float)value;
}

/*########################################################################################################################*
*--------------------------------------------------Game controller--------------------------------------------------------*
*#########################################################################################################################*/
/* button and axis codes: ../luxpadmap.h (luxpad's map file, else the layout of the driver) */
enum { P_CROSS, P_CIRCLE, P_SQUARE, P_TRIANGLE, P_L1, P_R1, P_L2, P_R2, P_OPTIONS, P_CREATE, P_PS, P_TOUCH, P_N };	/* = LUXPAD_* */
#define PAD_DEAD	14	/* % of the stick range */

static struct {
	int dev;			/* devs[] index, -1 none */
	int code[P_N];
	int lx, ly, rx, ry, hx, hy;
	int min[ABS_CNT], max[ABS_CNT], val[ABS_CNT];
	uint8_t held[P_N];		/* button state as last sent */
	int sent[6];			/* axis values as last sent (game) */
	int hat_x, hat_y;		/* D-pad as last sent */
	uint32_t ptr_since;
} pad = { -1, {}, 0, 0, 0, 0, 0, 0, {}, {}, {}, {}, {}, 0, 0, 0 };

int la_input_pad(void) { return pad.dev >= 0 && pad_used; }

static void pad_open(int fd, int idx)
{
	struct luxpad_map m;

	pad.dev = idx;
	pad_used = 1;
	for (int i = 0; i <= ABS_HAT3Y; i++) {
		struct input_absinfo a;

		if (!ioctl(fd, EVIOCGABS(i), &a)) {
			pad.min[i] = a.minimum;
			pad.max[i] = a.maximum;
			pad.val[i] = a.value;
		}
	}
	luxpad_map_load(fd, &m);
	for (int i = 0; i < P_N; i++)
		pad.code[i] = m.btn[i];
	pad.lx = m.lx; pad.ly = m.ly; pad.rx = m.rx; pad.ry = m.ry; pad.hx = m.hx; pad.hy = m.hy;
	fprintf(stderr, LA_NAME ": controller %04x:%04x %s%s\n", m.vendor, m.product, m.driver[0] ? m.driver : "(no driver)",
		m.from_file ? " (luxpad map)" : "");
}

/* -100..100 with a dead zone */
static int pad_axis(int code)
{
	int mid, half, v;

	if (code < 0 || code >= ABS_CNT)
		return 0;
	mid = (pad.max[code] + pad.min[code] + 1) / 2;
	half = (pad.max[code] - pad.min[code]) / 2;
	if (half <= 0)
		return 0;
	v = (pad.val[code] - mid) * 100 / half;
	if (v > -PAD_DEAD && v < PAD_DEAD)
		return 0;
	return v > 100 ? 100 : v < -100 ? -100 : v;
}

/* P_* -> Luanti's gamepad button; COUNT: none (L2/R2 are axes, PS/touchpad open the panel) */
static const GamepadButton pad_gb[P_N] = { GamepadButton::SOUTH, GamepadButton::EAST, GamepadButton::WEST,
	GamepadButton::NORTH, GamepadButton::LEFT_SHOULDER, GamepadButton::RIGHT_SHOULDER, GamepadButton::COUNT,
	GamepadButton::COUNT, GamepadButton::START, GamepadButton::BACK, GamepadButton::COUNT, GamepadButton::COUNT };

/* one D-pad axis (-1, 0, 1) as Luanti's two buttons; *sent: as last sent */
static void pad_hat(int v, int *sent, GamepadButton neg, GamepadButton pos)
{
	if (v == *sent)
		return;
	if (*sent)
		post_pad_button(*sent < 0 ? neg : pos, 0);
	if (v)
		post_pad_button(v < 0 ? neg : pos, 1);
	*sent = v;
}

/* everything the controller holds goes up (menu opens or closes, panel, unplugged) */
static void pad_release(void)
{
	for (int i = 0; i < P_N; i++)
		if (pad.held[i] && pad_gb[i] != GamepadButton::COUNT)
			post_pad_button(pad_gb[i], 0);
	for (int a = 0; a < 6; a++)
		if (pad.sent[a])
			post_pad_axis((GamepadAxis)a, 0);
	pad_hat(0, &pad.hat_y, GamepadButton::DPAD_UP, GamepadButton::DPAD_DOWN);
	pad_hat(0, &pad.hat_x, GamepadButton::DPAD_LEFT, GamepadButton::DPAD_RIGHT);
	memset(pad.held, 0, sizeof(pad.held));
	memset(pad.sent, 0, sizeof(pad.sent));
}

static void pad_button(int which, int down)
{
	if (panel_open) {				/* the panel takes remote keys */
		if (down)
			panel_key(which == P_CROSS ? RK_OK : which == P_L1 ? RK_VOLDN : which == P_R1 ? RK_VOLUP : RK_BACK, 1);
		return;
	}
	if (which == P_PS || which == P_TOUCH) {
		if (down) {
			pad_release();
			panel_request = 1;
		}
		return;
	}
	if (in_menu()) {
		if (pad.held[which] && !down) {	/* held from the game: release it there */
			if (pad_gb[which] != GamepadButton::COUNT)
				post_pad_button(pad_gb[which], 0);
			pad.held[which] = 0;
			return;
		}
		switch (which) {
		case P_CROSS: post_button(1, down); break;		/* click */
		case P_SQUARE: post_button(3, down); break;		/* right click */
		case P_CIRCLE: case P_OPTIONS: if (down) tap_key(SC_ESC); break;
		case P_TRIANGLE: if (down) tap_key(SC_I); break;	/* closes the inventory */
		case P_L1: if (down) post_wheel(1); break;
		case P_R1: if (down) post_wheel(-1); break;
		}
		return;
	}
	if (which == P_L2 || which == P_R2) {			/* digital triggers: full axis */
		int a = which == P_L2 ? (int)GamepadAxis::LEFT_TRIGGER : (int)GamepadAxis::RIGHT_TRIGGER;

		post_pad_axis((GamepadAxis)a, down ? 32767 : 0);
		pad.sent[a] = down ? 32767 : 0;
		pad.held[which] = (uint8_t)down;
		return;
	}
	if (pad_gb[which] != GamepadButton::COUNT && pad.held[which] != down) {
		post_pad_button(pad_gb[which], down);
		pad.held[which] = (uint8_t)down;
	}
}

static void pad_event(const struct input_event *ev, uint32_t now)
{
	if (ev->type == EV_SYN && ev->code == SYN_REPORT && panel_open) {
		pad_tick(now, 0); /* press and release can arrive in the same poll */
	} else if (ev->type == EV_KEY && ev->value != 2) {
		int i;

		for (i = 0; i < P_N && pad.code[i] != ev->code; i++)
			;
		if (i < P_N) {
			if (!pad_used)
				la_legend_dirty();
			pad_used = 1;
			pad_button(i, ev->value);
		}
	} else if (ev->type == EV_ABS && ev->code < ABS_CNT) {
		pad.val[ev->code] = ev->value;
		if (ev->code == pad.hx || ev->code == pad.hy || (pad_axis(ev->code) && (ev->code == pad.lx || ev->code == pad.ly || ev->code == pad.rx || ev->code == pad.ry))) {
			if (!pad_used)
				la_legend_dirty();
			pad_used = 1;
		}
	}
}

/* once per frame: sticks and D-pad -> gamepad axes/buttons (game) or the pointer (menus) */
static void pad_tick(uint32_t now, float dt)
{
	int lx, ly, hx, hy;

	if (pad.dev < 0)
		return;
	lx = pad_axis(pad.lx);
	ly = pad_axis(pad.ly);
	hx = pad.val[pad.hx] < 0 ? -1 : pad.val[pad.hx] > 0 ? 1 : 0;
	hy = pad.val[pad.hy] < 0 ? -1 : pad.val[pad.hy] > 0 ? 1 : 0;
	if (panel_open) {
		int dir = hy < 0 || ly <= -50 ? RK_UP : hy > 0 || ly >= 50 ? RK_DOWN : hx < 0 || lx <= -50 ? RK_LEFT :
			  hx > 0 || lx >= 50 ? RK_RIGHT : -1;

		if (dir >= 0 && dir != panel_pad_dir) {
			panel_key(dir, 1);
			panel_pad_since = panel_pad_repeat = now;
		} else if (dir >= 0 && now - panel_pad_since >= REPEAT_DELAY && now - panel_pad_repeat >= REPEAT_MS) {
			panel_key(dir, 2);
			panel_pad_repeat = now;
		}
		panel_pad_dir = dir;
		return;
	}
	if (in_menu()) {
		/* the pointer: stick quadratic up to 300 px/s, D-pad like the remote's */
		float vx = (float)(lx * (lx < 0 ? -lx : lx)) / 10000.0f * 300.0f;
		float vy = (float)(ly * (ly < 0 ? -ly : ly)) / 10000.0f * 300.0f;

		if (hx || hy) {
			if (!pad.ptr_since)
				pad.ptr_since = now;
			vx += (float)(hx * ptr_rate(now - pad.ptr_since));
			vy += (float)(hy * ptr_rate(now - pad.ptr_since));
		} else {
			pad.ptr_since = 0;
		}
		ptr_fx += vx * dt;
		ptr_fy += vy * dt;
		if (pad.sent[0] || pad.sent[1] || pad.sent[2] || pad.sent[3])
			pad_release();		/* the game must not keep walking under the menu */
		return;
	}
	{
		int vals[4] = { lx * 327, ly * 327, pad_axis(pad.rx) * 327, pad_axis(pad.ry) * 327 };

		for (int a = 0; a < 4; a++)
			if (vals[a] != pad.sent[a]) {
				post_pad_axis((GamepadAxis)a, vals[a]);
				pad.sent[a] = vals[a];
			}
	}
	pad_hat(hx, &pad.hat_x, GamepadButton::DPAD_LEFT, GamepadButton::DPAD_RIGHT);
	pad_hat(hy, &pad.hat_y, GamepadButton::DPAD_UP, GamepadButton::DPAD_DOWN);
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
		int fd, kind = 0, known = 0;

		if (strncmp(de->d_name, "event", 5))
			continue;
		for (int i = 0; i < ndev; i++)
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
		else if (HAS(ev, EV_KEY) && HAS(keys, KEY_A) && HAS(keys, KEY_Z) && HAS(keys, KEY_SPACE))
			kind |= DEV_KEYBOARD;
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
		if (kind & DEV_PAD)
			pad_open(fd, ndev);
		snprintf(devs[ndev].node, sizeof(devs[ndev].node), "%.20s", de->d_name);
		ndev++;
		fprintf(stderr, LA_NAME ": %s \"%s\":%s%s%s%s\n", path, name, kind & DEV_REMOTE ? " remote" : "",
			kind & DEV_KEYBOARD ? " keyboard" : "", kind & DEV_MOUSE ? " mouse" : "", kind & DEV_PAD ? " controller" : "");
	}
	if (dir)
		closedir(dir);
}

static void poll_devices(uint32_t now)
{
	struct input_event ev;

	if (use_devices && now - last_scan > 3000) {	/* plugged in later */
		last_scan = now;
		scan_devices();
	}
	for (int i = 0; i < ndev; i++) {
		ssize_t n;

		while ((n = luxmenu_pad_read(devs[i].kind & DEV_PAD ? &devs[i].focus : NULL, devs[i].fd, &ev)) == (ssize_t)sizeof(ev)) {
			if (devs[i].kind & DEV_PAD) {
				pad_event(&ev, now);
				continue;
			}
			if (ev.type == EV_KEY) {
				int r = (devs[i].kind & DEV_REMOTE) ? luxgame_remote_code(ev.code) : -1;

				if (r >= 0)
					remote_event(r, ev.value, now);
				else if (ev.code == BTN_LEFT || ev.code == BTN_RIGHT || ev.code == BTN_MIDDLE)
					post_button(ev.code == BTN_LEFT ? 1 : ev.code == BTN_RIGHT ? 3 : 2, ev.value != 0);
				else if ((devs[i].kind & DEV_KEYBOARD) && ev.value != 2)
					kbd_event(ev.code, ev.value);
			} else if (ev.type == EV_REL) {
				mouse_rel(ev.code, ev.value);
			}
		}
		if (n < 0 && errno == ENODEV) {	/* unplugged */
			if (devs[i].kind & DEV_PAD) {
				pad_release();
				pad.dev = -1;
				pad_used = 0;
				fprintf(stderr, LA_NAME ": controller unplugged\n");
			}
			close(devs[i].fd);
			devs[i] = devs[--ndev];
			if (pad.dev == ndev)
				pad.dev = i;
			release_all();
			i--;
		}
	}
}

/*########################################################################################################################*
*--------------------------------------------------SSH terminal-----------------------------------------------------------*
*#########################################################################################################################*/
/* arrows = D-pad, Enter = OK, Backspace = BACK, m = MENU, i/Tab = INPUT, p/Space = PLAY,
 * -/+ = VOL, 0 = MUTE, Esc = Escape, Ctrl-C quits; terminals send no key-up: a key is released
 * TERM_HOLD_MS after its last repeat */
static void term_open(void)
{
	struct termios t;

	if (!isatty(0) || tcgetattr(0, &term_orig))
		return;
	t = term_orig;
	t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
	t.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	if (!tcsetattr(0, TCSANOW, &t)) {
		term_raw = 1;
		fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
	}
}

static void term_key(int r, uint32_t now)
{
	int i, free_slot = -1;

	for (i = 0; i < 4; i++) {
		if (term_held[i].until && term_held[i].r == r) {
			term_held[i].until = now + TERM_HOLD_MS;
			return;
		}
		if (!term_held[i].until && free_slot < 0)
			free_slot = i;
	}
	if (free_slot < 0)
		return;
	term_held[free_slot].r = r;
	term_held[free_slot].until = now + TERM_HOLD_MS;
	remote_event(r, 1, now);
}

static void poll_terminal(uint32_t now)
{
	unsigned char buf[64];
	ssize_t n;

	for (int i = 0; i < 4; i++)
		if (term_held[i].until && (int32_t)(now - term_held[i].until) >= 0) {
			term_held[i].until = 0;
			remote_event(term_held[i].r, 0, now);
		}
	if (!term_raw)
		return;
	while ((n = read(0, buf, sizeof(buf))) > 0) {
		for (ssize_t i = 0; i < n; i++) {
			unsigned char c = buf[i];

			if (c == 3) {
				quit_request = 1;
			} else if (c == 27 && i + 2 < n && buf[i + 1] == '[') {
				switch (buf[i + 2]) {
				case 'A': term_key(RK_UP, now); break;
				case 'B': term_key(RK_DOWN, now); break;
				case 'C': term_key(RK_RIGHT, now); break;
				case 'D': term_key(RK_LEFT, now); break;
				}
				i += 2;
			} else if (c == 27) {
				tap_key(SC_ESC);
			} else if (c == '\r' || c == '\n') {
				term_key(RK_OK, now);
			} else if (c == 127 || c == 8) {
				term_key(RK_BACK, now);
			} else if (c == 'm') {
				term_key(RK_MENU, now);
			} else if (c == 'i' || c == '\t') {
				term_key(RK_INPUT, now);
			} else if (c == 'p' || c == ' ') {
				term_key(RK_PLAY, now);
			} else if (c == '-') {
				term_key(RK_VOLDN, now);
			} else if (c == '+' || c == '=') {
				term_key(RK_VOLUP, now);
			} else if (c == '0') {
				term_key(RK_MUTE, now);
			}
		}
	}
}

/*########################################################################################################################*
*------------------------------------------------------Test scripts-------------------------------------------------------*
*#########################################################################################################################*/
/* LUXANTI_SCRIPT=file: one command per line, run while the game runs (the clock starts when
 * the game has the mouse, i.e. after loading):
 *   wait MS | press KEY | release KEY | tap KEY [MS] | shot NAME | mode walk|look | quit
 * KEY: a remote key (UP DOWN LEFT RIGHT OK BACK MENU INPUT PLAY VOLDN VOLUP MUTE). */
static FILE *script;
static uint32_t script_at;
static struct { int r; uint32_t until; } script_tap;

static int remote_by_name(const char *n)
{
	for (int r = 0; r < RK_N; r++)
		if (!strcmp(n, luxgame_rk_names[r]))
			return r;
	return -1;
}

static void script_poll(uint32_t now)
{
	char line[128], cmd[16], arg[64];
	int ms;

	if (!script)
		return;
	if (script_tap.until && (int32_t)(now - script_tap.until) >= 0) {
		remote_event(script_tap.r, 0, now);
		script_tap.until = 0;
	}
	if (!script_at) {
		if (!la_cursor_relative())
			return;			/* still loading */
		script_at = now;
	}
	while ((int32_t)(now - script_at) >= 0 && !script_tap.until) {
		if (!fgets(line, sizeof(line), script)) {
			fclose(script);
			script = NULL;
			return;
		}
		arg[0] = '\0';
		ms = 0;
		if (sscanf(line, "%15s %63s %d", cmd, arg, &ms) < 1 || cmd[0] == '#')
			continue;
		fprintf(stderr, LA_NAME ": script: %s", line);
		if (!strcmp(cmd, "wait")) {
			script_at = now + (uint32_t)atoi(arg);
		} else if (!strcmp(cmd, "press") || !strcmp(cmd, "release")) {
			remote_event(remote_by_name(arg), cmd[0] == 'p', now);
		} else if (!strcmp(cmd, "tap")) {
			script_tap.r = remote_by_name(arg);
			if (script_tap.r >= 0) {
				remote_event(script_tap.r, 1, now);
				script_tap.until = now + (uint32_t)(ms > 0 ? ms : 80);
			}
		} else if (!strcmp(cmd, "shot")) {
			la_shot(arg);
		} else if (!strcmp(cmd, "mode")) {
			set_mode(!strcmp(arg, "look") ? LA_LOOK : LA_WALK);
		} else if (!strcmp(cmd, "quit")) {
			quit_request = 1;
		}
	}
}

/*########################################################################################################################*
*---------------------------------------------------------Frame-----------------------------------------------------------*
*#########################################################################################################################*/
void la_input_init(void)
{
	const char *s = getenv("LUXANTI_SCRIPT");

	/* The stand-in (laptop/qemu) never touches /dev/input unless asked: EVIOCGRAB would take the
	 * laptop's keyboard. */
	use_devices = !la_standin || (getenv("LUXANTI_INPUT") && atoi(getenv("LUXANTI_INPUT")));
	if (use_devices)
		scan_devices();
	if (!la_standin || getenv("LUXANTI_TERMINAL"))
		term_open();
	if (s && *s && !(script = fopen(s, "r")))
		fprintf(stderr, LA_NAME ": cannot open script %s\n", s);
	last_tick = la_now_ms();
}

void la_input_close(void)
{
	if (term_raw) {
		tcsetattr(0, TCSANOW, &term_orig);
		term_raw = 0;
	}
	for (int i = 0; i < ndev; i++) {
		ioctl(devs[i].fd, EVIOCGRAB, 0);
		close(devs[i].fd);
	}
	ndev = 0;
}

static void poll_sources(uint32_t now)
{
	poll_devices(now);
	poll_terminal(now);
	script_poll(now);
}

/* every frame, from the device's run(); 1 = leave the game */
int la_input_poll(void)
{
	uint32_t now = la_now_ms();
	float dt = (float)(now - last_tick) / 1000.0f;
	static int was_menu;
	int menu = in_menu();

	last_tick = now;
	if (dt > 0.1f)
		dt = 0.1f;
	if (menu != was_menu) {		/* a menu opened or closed: held game/menu actions end */
		release_all();
		pad_release();
		ptr_fx = ptr_fy = 0;
		was_menu = menu;
		la_legend_dirty();
	}
	poll_sources(now);
	remote_tick(now, dt);
	pad_tick(now, dt);

	/* the benchmark turns the camera steadily (24 deg/s) */
	if (la_bench_active() && !menu)
		look_dx += 24.0f * dt / MOUSE_SENS;
	if (!menu) {
		int dx = (int)look_dx, dy = (int)look_dy;

		post_look(dx, dy);
		look_dx -= (float)dx;
		look_dy -= (float)dy;
	} else {
		int dx = (int)ptr_fx, dy = (int)ptr_fy;

		if (dx || dy)
			post_pointer(dx, dy);
		ptr_fx -= (float)dx;
		ptr_fy -= (float)dy;
	}
	if (panel_request) {
		panel_request = 0;
		panel_run();
	}
	return quit_request;
}
