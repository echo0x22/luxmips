/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube input: the VF320 infrared remote, USB keyboards and mice (all /dev/input/event*,
 * grabbed with EVIOCGRAB while the game runs), the controlling terminal when started from SSH,
 * and test scripts (LUXCUBE_SCRIPT) that drive everything on the laptop.
 *
 * The remote is ClassiCube gamepad 0 with its own bindings; the D-pad drives the camera like a
 * mouse. An IR remote sends one key at a time (no chords), so the D-pad has two modes:
 *
 *   key        playing                          in a ClassiCube menu / block picker
 *   up/down    WALK: walk  LOOK: look up/down   move the selection
 *   left/right turn                             move the selection
 *   input      switch WALK <-> LOOK             -
 *   ok         place block                      choose
 *   back       break block                      close
 *   play       jump (fly up when flying)        -
 *   vol- vol+  previous / next hotbar slot      (block picker: slot being filled)
 *   mute       block picker (all blocks)        close the picker
 *   menu       ClassiCube's menu (on release)   close
 *   menu held 0.7 s, or menu then input within 0.7 s: the LuxMIPS system panel
 *
 * Climbing works without jumping (ClassiCube's "full block stepping", on by default here).
 * Turning starts slowly (taps aim) and speeds up while held.
 *
 * System panel (rule for every LuxMIPS game): the game is frozen (the panel runs a modal loop
 * and the game's clock is stopped, see lc_clock_pause), the picture stays as it was and only
 * the panel is redrawn when it changes, sound is silent. VOLUME (left/right on that row, or
 * vol-/vol+ anywhere, mute/ok toggle mute) sets the system volume through luxvol.h; RESUME;
 * EXIT GAME (saves the world). back, menu and input close it. */
#include "Core.h"
#include "Input.h"
#include "InputHandler.h"
#include "Event.h"
#include "Gui.h"
#include "Camera.h"
#include "Game.h"
#include "Window.h"
#include "Inventory.h"
#include "Entity.h"
#include "Picking.h"
#include "World.h"
#include "Block.h"
#include "Chat.h"
#include "Generator.h"
#include "EntityComponents.h"
#include "Platform.h"
#include "String_.h"
#include "luxcube.h"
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
#define REPEAT_DELAY	400	/* menu cursor / hotbar repeat while a key is held */
#define REPEAT_MS	150
#define TERM_HOLD_MS	140	/* terminal keys: released after this long without a repeat */
#define HELP_HOLD_MS	500	/* INPUT held this long shows the legend instead of switching WALK/LOOK */

/* ---- remote keys (RK_* from luxgame.h) ---- */
enum { ACT_NONE, ACT_PAD, ACT_TURN, ACT_LOOK, ACT_REPEAT, ACT_HELP };
static struct rkey {
	uint8_t down, act, pad;		/* pad: virtual gamepad button held by this key */
	uint8_t rep_pad;		/* ACT_REPEAT: button tapped again while held */
	uint32_t since, last_rep;
} rk[RK_N];

static int pad_port = -1, mode = LC_WALK;
static uint32_t menu_since, menu_tapped;	/* 0 = none */
static int menu_tap_paused;			/* the last short MENU opened the pause menu */
static float raw_dx, raw_dy;
volatile int lc_quiet;				/* read by the sound mixer thread */

/* ---- devices ---- */
#define MAX_DEV 16
#define DEV_REMOTE	1
#define DEV_KEYBOARD	2
#define DEV_MOUSE	4
#define DEV_PAD		8
#define DEV_PADTOUCH	16	/* the controller's touchpad as its own device (hid-playstation) */
static struct dev { int fd, kind; char node[24]; struct luxmenu_pad_focus focus; } devs[MAX_DEV];
static int ndev, have_keyboard, use_devices;
static uint32_t last_scan;
static int mouse_x, mouse_y;

/* ---- terminal ---- */
static struct termios term_orig;
static int term_raw;
static struct { int r; uint32_t until; } term_held[4];

/* ---- system panel ---- */
static int panel_open, panel_request, panel_sel, panel_dirty, vol_level, vol_muted;
static uint32_t panel_request_frame;	/* open the panel from this frame on */

static void panel_run(void);
static void script_poll(uint32_t now);
static uint32_t script_frames;

/*########################################################################################################################*
*---------------------------------------------------Virtual gamepad-------------------------------------------------------*
*#########################################################################################################################*/
static BindMapping remote_binds[BIND_COUNT];

void lc_input_pads(void)
{
	remote_binds[BIND_FORWARD].button1      = CCPAD_UP;
	remote_binds[BIND_BACK].button1         = CCPAD_DOWN;
	remote_binds[BIND_JUMP].button1         = CCPAD_2;
	remote_binds[BIND_INVENTORY].button1    = CCPAD_3;
	remote_binds[BIND_DELETE_BLOCK].button1 = CCPAD_L;
	remote_binds[BIND_PLACE_BLOCK].button1  = CCPAD_R;
	remote_binds[BIND_HOTBAR_LEFT].button1  = CCPAD_ZL;
	remote_binds[BIND_HOTBAR_RIGHT].button1 = CCPAD_ZR;
	/* Menus use the pad device's fixed buttons: D-pad = CCPAD_UP.., enter = CCPAD_1,
	 * escape (close) = CCPAD_SELECT, pause = CCPAD_START. */
	pad_port = Gamepad_Connect(0x1C0BE, remote_binds);
}

static void pad_set(int btn, int pressed)
{
	if (pad_port >= 0 && btn)
		Gamepad_SetButton(pad_port, btn, pressed);
}

static void pad_tap(int btn)
{
	pad_set(btn, 1);
	pad_set(btn, 0);
}

static void key_release_pads(int r)
{
	if (rk[r].pad)
		pad_set(rk[r].pad, 0);
	rk[r].pad = 0;
	rk[r].act = ACT_NONE;
}

static void key_hold_pad(int r, int btn)
{
	key_release_pads(r);
	rk[r].pad = (uint8_t)btn;
	rk[r].act = ACT_PAD;
	pad_set(btn, 1);
}

static void key_repeat_pad(int r, int btn)
{
	pad_tap(btn);
	rk[r].act = ACT_REPEAT;
	rk[r].rep_pad = (uint8_t)btn;
}

/* everything the remote holds goes up (panel opens, mode switch, device lost) */
static void release_all(void)
{
	int r;

	for (r = 0; r < RK_N; r++)
		key_release_pads(r);
}

int lc_input_mode(void) { return mode; }

static int pad_help;			/* controller touchpad held */
int lc_input_help(void)
{
	return pad_help || (rk[RK_INPUT].down && rk[RK_INPUT].act == ACT_HELP && lc_now_ms() - rk[RK_INPUT].since >= HELP_HOLD_MS);
}
int lc_input_keyboard(void) { return have_keyboard; }
int lc_input_menu(void) { return panel_open ? 2 : Gui.InputGrab != NULL; }

void lc_input_raw(float *dx, float *dy)
{
	*dx = raw_dx;
	*dy = raw_dy;
	raw_dx = raw_dy = 0.0f;
}

/*########################################################################################################################*
*-------------------------------------------------------Remote------------------------------------------------------------*
*#########################################################################################################################*/
static void set_mode(int m)
{
	int r;

	mode = m;
	for (r = RK_UP; r <= RK_DOWN; r++)	/* a held up/down changes meaning */
		if (rk[r].down) {
			key_release_pads(r);
			if (mode == LC_WALK)
				key_hold_pad(r, r == RK_UP ? CCPAD_UP : CCPAD_DOWN);
			else
				rk[r].act = ACT_LOOK;
		}
}

/* short MENU: ClassiCube's own menu, or close whatever ClassiCube screen is open */
static void menu_short(void)
{
	menu_tap_paused = 0;
	if (Gui.InputGrab) {
		pad_tap(CCPAD_SELECT);
	} else {
		pad_tap(CCPAD_START);
		menu_tap_paused = Gui_GetScreen(GUI_PRIORITY_MENU) != NULL;
	}
}

static void press_game(int r)
{
	switch (r) {
	case RK_UP: case RK_DOWN:
		if (mode == LC_WALK)
			key_hold_pad(r, r == RK_UP ? CCPAD_UP : CCPAD_DOWN);
		else
			rk[r].act = ACT_LOOK;
		break;
	case RK_LEFT: case RK_RIGHT: rk[r].act = ACT_TURN; break;
	case RK_OK:    key_hold_pad(r, CCPAD_R); break;	/* place; held: 4 per second */
	case RK_BACK:  key_hold_pad(r, CCPAD_L); break;	/* break; held: 4 per second */
	case RK_PLAY:  key_hold_pad(r, CCPAD_2); break;	/* jump */
	case RK_INPUT: rk[r].act = ACT_HELP; break;	/* short: WALK/LOOK on release; long: help */
	case RK_VOLDN: key_repeat_pad(r, CCPAD_ZL); break;
	case RK_VOLUP: key_repeat_pad(r, CCPAD_ZR); break;
	case RK_MUTE:  pad_tap(CCPAD_3); break;		/* block picker */
	}
}

static void press_menu(int r)
{
	switch (r) {
	case RK_UP:    key_repeat_pad(r, CCPAD_UP); break;
	case RK_DOWN:  key_repeat_pad(r, CCPAD_DOWN); break;
	case RK_LEFT:  key_repeat_pad(r, CCPAD_LEFT); break;
	case RK_RIGHT: key_repeat_pad(r, CCPAD_RIGHT); break;
	case RK_OK:    pad_tap(CCPAD_1); break;
	case RK_BACK:  pad_tap(CCPAD_SELECT); break;
	case RK_VOLDN: key_repeat_pad(r, CCPAD_ZL); break;
	case RK_VOLUP: key_repeat_pad(r, CCPAD_ZR); break;
	case RK_MUTE:  pad_tap(CCPAD_3); break;		/* closes the picker; backspace in the on-screen keyboard */
	}
}

static void panel_key(int r, int value);
static void pad_note_remote(void);

/* value: 1 press, 0 release, 2 autorepeat (timing is ours, repeats are only used by the panel) */
static void remote_event(int r, int value, uint32_t now)
{
	if (r < 0)
		return;
	if (value == 1)
		pad_note_remote();		/* the legend follows the last device used */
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
			if (menu_tap_paused && Gui_GetScreen(GUI_PRIORITY_MENU))
				pad_tap(CCPAD_SELECT);
			panel_request = 1;
			panel_request_frame = script_frames + 2;	/* let one frame without that menu be drawn */
			return;
		}
		if (Gui.InputGrab)
			press_menu(r);
		else
			press_game(r);
		return;
	}
	if (!rk[r].down)
		return;
	rk[r].down = 0;
	if (rk[r].act == ACT_HELP && now - rk[r].since < HELP_HOLD_MS)
		set_mode(!mode);
	key_release_pads(r);
	if (r == RK_MENU && menu_since) {
		menu_since = 0;
		menu_short();
		menu_tapped = now ? now : 1;
	}
}

/* Turn/look rate while a D-pad key is held: 35 deg/s for the first quarter second (a tap turns
 * ~5-8 degrees, enough to aim at a block), then ramping up to 120 deg/s. */
static int turn_rate(uint32_t held)
{
	if (held < 250)
		return 35;
	held -= 250;
	return held >= 500 ? 120 : 35 + (int)(held * 85 / 500);
}

/* degrees -> ClassiCube raw mouse units (Camera.c: CAMERA_SENSI_FACTOR * sensitivity) */
static float deg_to_raw(float deg)
{
	float per_unit = 0.0002f / 3.0f * 57.29578f * (float)(Camera.Sensitivity ? Camera.Sensitivity : 30);

	return deg / per_unit;
}

static void remote_tick(uint32_t now, float delta)
{
	int r;

	if (menu_since && now - menu_since >= PANEL_HOLD_MS) {
		menu_since = 0;
		menu_tapped = 0;
		panel_request = 1;
		panel_request_frame = script_frames;
	}
	for (r = 0; r < RK_N; r++) {
		struct rkey *k = &rk[r];

		if (!k->down)
			continue;
		if (k->act == ACT_REPEAT && now - k->since >= REPEAT_DELAY && now - k->last_rep >= REPEAT_MS) {
			k->last_rep = now;
			pad_tap(k->rep_pad);
		}
		if ((k->act == ACT_TURN || k->act == ACT_LOOK) && !Gui.InputGrab) {
			float d = deg_to_raw((float)turn_rate(now - k->since) * delta);

			if (r == RK_LEFT) raw_dx -= d;
			if (r == RK_RIGHT) raw_dx += d;
			if (r == RK_UP) raw_dy -= Camera.Invert ? -d : d;
			if (r == RK_DOWN) raw_dy += Camera.Invert ? -d : d;
		}
	}
	/* no sound while ClassiCube's menu (the pause screen etc.) or the panel is open */
	lc_quiet = panel_open || Gui_GetScreen(GUI_PRIORITY_MENU) != NULL;
}

/*########################################################################################################################*
*-----------------------------------------------------System panel--------------------------------------------------------*
*#########################################################################################################################*/
static void vol_change(int step)
{
	luxgame_vol_change(&vol_level, &vol_muted, step, lc_standin, LC_NAME);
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
	case RK_UP: panel_sel = (panel_sel + LC_PANEL_ITEMS - 1) % LC_PANEL_ITEMS; break;
	case RK_DOWN: panel_sel = (panel_sel + 1) % LC_PANEL_ITEMS; break;
	case RK_LEFT: case RK_RIGHT: case RK_VOLDN: case RK_VOLUP:
		if ((panel_sel == 1 || panel_sel == 2) && (r == RK_LEFT || r == RK_RIGHT)) {
			static const int res[] = { 180, 216, 243, 270, 360 };
			int i, cur = 1, dir = r == RK_RIGHT ? 1 : -1;

			if (value == 2)
				break;			/* one step per press: a mode switch takes a moment */
			for (i = 0; i < 5; i++)
				if (res[i] == lc_display_res())
					cur = i;
			if (panel_sel == 1)
				lc_display_set(!lc_display_wide(), lc_display_res());
			else if (cur + dir >= 0 && cur + dir < 5)
				lc_display_set(lc_display_wide(), res[cur + dir]);
		} else if (panel_sel == 0 || r == RK_VOLDN || r == RK_VOLUP) {
			vol_change((r == RK_RIGHT || r == RK_VOLUP) ? 1 : -1);
		}
		break;
	case RK_MUTE:
		vol_change(0);
		break;
	case RK_OK:
		if (panel_sel == 3) {
			panel_open = 0;
		} else if (panel_sel == 4) {
			panel_open = 0;
			lc_quit(1);
		} else if (panel_sel == 1) {
			lc_display_set(!lc_display_wide(), lc_display_res());
		} else if (panel_sel == 0) {
			vol_change(0);
		}
		break;
	case RK_BACK: case RK_MENU: case RK_INPUT:
		panel_open = 0;
		break;
	}
}

static void poll_sources(uint32_t now);
static void pad_tick(uint32_t now, float delta);
static void pad_release(void);

/* Modal: the game does not run while the panel is open. Its clock is paused so that it does
 * not try to catch up on the missed time afterwards. */
static void panel_run(void)
{
	if (panel_open)
		return;
	release_all();
	pad_release();
	luxvol_load(&vol_level, &vol_muted);
	panel_open = 1;
	panel_sel = 0;
	panel_dirty = 1;
	lc_quiet = 1;
	lc_clock_pause(1);
	fprintf(stderr, LC_NAME ": system panel\n");
	while (panel_open) {
		uint32_t now = lc_now_ms();

		panel_request = 0;
		poll_sources(now);
		if (panel_open)
			pad_tick(now, 0);	/* held directions repeat while the game's clock is paused */
		if (panel_dirty && panel_open) {
			lc_panel_draw(panel_sel, vol_level, vol_muted);
			panel_dirty = 0;
		}
		lc_display_flush();
		script_frames++;
		usleep(15000);
	}
	lc_clock_pause(0);
	memset(rk, 0, sizeof(rk));	/* keys still held come back as fresh presses */
	menu_since = menu_tapped = 0;
	lc_panel_closed();
	fprintf(stderr, LC_NAME ": system panel closed\n");
}

/*########################################################################################################################*
*-------------------------------------------------Keyboard and mouse------------------------------------------------------*
*#########################################################################################################################*/
static int cc_key(unsigned code)
{
	static const char qrow[] = "QWERTYUIOP", arow[] = "ASDFGHJKL", zrow[] = "ZXCVBNM";

	if (code >= KEY_1 && code <= KEY_9) return CCKEY_1 + (int)(code - KEY_1);
	if (code >= KEY_Q && code <= KEY_P) return CCKEY_A + (qrow[code - KEY_Q] - 'A');
	if (code >= KEY_A && code <= KEY_L) return CCKEY_A + (arow[code - KEY_A] - 'A');
	if (code >= KEY_Z && code <= KEY_M) return CCKEY_A + (zrow[code - KEY_Z] - 'A');
	if (code >= KEY_F1 && code <= KEY_F10) return CCKEY_F1 + (int)(code - KEY_F1);
	switch (code) {
	case KEY_0: return CCKEY_0;
	case KEY_F11: return CCKEY_F11;
	case KEY_F12: return CCKEY_F12;
	case KEY_ESC: return CCKEY_ESCAPE;
	case KEY_ENTER: return CCKEY_ENTER;
	case KEY_KPENTER: return CCKEY_KP_ENTER;
	case KEY_SPACE: return CCKEY_SPACE;
	case KEY_TAB: return CCKEY_TAB;
	case KEY_BACKSPACE: return CCKEY_BACKSPACE;
	case KEY_CAPSLOCK: return CCKEY_CAPSLOCK;
	case KEY_LEFTSHIFT: return CCKEY_LSHIFT;
	case KEY_RIGHTSHIFT: return CCKEY_RSHIFT;
	case KEY_LEFTCTRL: return CCKEY_LCTRL;
	case KEY_RIGHTCTRL: return CCKEY_RCTRL;
	case KEY_LEFTALT: return CCKEY_LALT;
	case KEY_RIGHTALT: return CCKEY_RALT;
	case KEY_LEFTMETA: return CCKEY_LWIN;
	case KEY_RIGHTMETA: return CCKEY_RWIN;
	case KEY_UP: return CCKEY_UP;
	case KEY_DOWN: return CCKEY_DOWN;
	case KEY_LEFT: return CCKEY_LEFT;
	case KEY_RIGHT: return CCKEY_RIGHT;
	case KEY_INSERT: return CCKEY_INSERT;
	case KEY_DELETE: return CCKEY_DELETE;
	case KEY_HOME: return CCKEY_HOME;
	case KEY_END: return CCKEY_END;
	case KEY_PAGEUP: return CCKEY_PAGEUP;
	case KEY_PAGEDOWN: return CCKEY_PAGEDOWN;
	case KEY_MINUS: return CCKEY_MINUS;
	case KEY_EQUAL: return CCKEY_EQUALS;
	case KEY_LEFTBRACE: return CCKEY_LBRACKET;
	case KEY_RIGHTBRACE: return CCKEY_RBRACKET;
	case KEY_SEMICOLON: return CCKEY_SEMICOLON;
	case KEY_APOSTROPHE: return CCKEY_QUOTE;
	case KEY_GRAVE: return CCKEY_TILDE;
	case KEY_BACKSLASH: return CCKEY_BACKSLASH;
	case KEY_COMMA: return CCKEY_COMMA;
	case KEY_DOT: return CCKEY_PERIOD;
	case KEY_SLASH: return CCKEY_SLASH;
	case KEY_KP0: return CCKEY_KP0;
	case KEY_KP1: return CCKEY_KP1;
	case KEY_KP2: return CCKEY_KP2;
	case KEY_KP3: return CCKEY_KP3;
	case KEY_KP4: return CCKEY_KP4;
	case KEY_KP5: return CCKEY_KP5;
	case KEY_KP6: return CCKEY_KP6;
	case KEY_KP7: return CCKEY_KP7;
	case KEY_KP8: return CCKEY_KP8;
	case KEY_KP9: return CCKEY_KP9;
	case KEY_KPMINUS: return CCKEY_KP_MINUS;
	case KEY_KPPLUS: return CCKEY_KP_PLUS;
	case KEY_KPASTERISK: return CCKEY_KP_MULTIPLY;
	case KEY_KPSLASH: return CCKEY_KP_DIVIDE;
	case KEY_KPDOT: return CCKEY_KP_DECIMAL;
	case KEY_SCROLLLOCK: return CCKEY_SCROLLLOCK;
	case KEY_NUMLOCK: return CCKEY_NUMLOCK;
	case KEY_PAUSE: return CCKEY_PAUSE;
	case KEY_SYSRQ: return CCKEY_PRINTSCREEN;
	case KEY_COMPOSE: return CCKEY_MENU;
	}
	return INPUT_NONE;
}

/* US layout characters for text fields (chat, level names) */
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
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
		if (codes[i] == code)
			return shift ? upper[i] : lower[i];
	return 0;
}

static void kbd_event(unsigned code, int value)
{
	int key = cc_key(code), ch;

	if (key == INPUT_NONE)
		return;
	if (value == 0) {
		Input_SetReleased(key);
		return;
	}
	Input_SetPressed(key);		/* value 2 (autorepeat) arrives as a repeated press */
	ch = key_char(code, Input_IsShiftPressed());
	if (ch && !Input_IsCtrlPressed())
		Event_RaiseInt(&InputEvents.Press, ch);
}

static void mouse_rel(int axis, int v)
{
	if (axis == REL_WHEEL) {
		Mouse_ScrollVWheel((float)v);
		return;
	}
	if (Input.RawMode) {
		if (axis == REL_X) raw_dx += (float)v;
		if (axis == REL_Y) raw_dy += (float)v;
		return;
	}
	if (axis == REL_X) mouse_x += v;
	if (axis == REL_Y) mouse_y += v;
	mouse_x = mouse_x < 0 ? 0 : mouse_x >= Window_Main.Width ? Window_Main.Width - 1 : mouse_x;
	mouse_y = mouse_y < 0 ? 0 : mouse_y >= Window_Main.Height ? Window_Main.Height - 1 : mouse_y;
	Pointer_SetPosition(0, mouse_x, mouse_y);
}

/*########################################################################################################################*
*--------------------------------------------------Game controller--------------------------------------------------------*
*#########################################################################################################################*/
/* A USB controller (button and axis codes: ../luxpadmap.h, luxpad's map file or the layout of
 * the driver) is ClassiCube gamepad 1 with its own bindings,
 * laid out like Minecraft on a console: left stick / D-pad walk, right stick looks, cross jumps,
 * R2 breaks, L2 places, L1/R1 hotbar, triangle blocks, square picks the block in view, circle
 * flies down, create toggles flying, options pauses, PS opens the system panel, the touchpad (held)
 * shows the legend.
 * In menus: stick / D-pad select, cross chooses, circle closes. */
enum { P_CROSS, P_CIRCLE, P_SQUARE, P_TRIANGLE, P_L1, P_R1, P_L2, P_R2, P_OPTIONS, P_CREATE, P_PS, P_TOUCH, P_N };	/* = LUXPAD_* */
enum { D_UP, D_DOWN, D_LEFT, D_RIGHT };
static const int d_btn[4] = { CCPAD_UP, CCPAD_DOWN, CCPAD_LEFT, CCPAD_RIGHT };
static const int d_rk[4] = { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT };
#define PAD_DEAD	14	/* % of the stick range */
#define PAD_WALK	40	/* stick % that counts as a direction */
#define PAD_LOOK_DPS	220	/* look speed at full deflection, deg/s (quadratic curve below that) */

static struct {
	int dev, port, used;		/* devs[] index (-1 none), ClassiCube port, last input came from it */
	int code[P_N];
	int lx, ly, rx, ry, hx, hy;	/* axis codes */
	int min[ABS_CNT], max[ABS_CNT], val[ABS_CNT];
	uint8_t held[4], panel_held[4];	/* gameplay buttons and modal navigation have separate lifetimes */
	uint8_t btn_held[P_N];		/* CCPAD button each physical button holds (0 = none) */
	uint32_t dir_since[4], dir_rep[4];
} pad = { .dev = -1, .port = -1 };
static BindMapping pad_binds[BIND_COUNT];

int lc_input_pad(void) { return pad.dev >= 0 && pad.used; }

static void pad_open(int fd, int idx)
{
	struct luxpad_map m;
	int i;

	pad.dev = idx;
	pad.used = 1;
	for (i = 0; i <= ABS_HAT3Y; i++) {
		struct input_absinfo a;

		if (!ioctl(fd, EVIOCGABS(i), &a)) {
			pad.min[i] = a.minimum;
			pad.max[i] = a.maximum;
			pad.val[i] = a.value;
		}
	}
	luxpad_map_load(fd, &m);
	for (i = 0; i < P_N; i++)
		pad.code[i] = m.btn[i];
	pad.lx = m.lx; pad.ly = m.ly; pad.rx = m.rx; pad.ry = m.ry; pad.hx = m.hx; pad.hy = m.hy;
	if (pad.port < 0) {
		pad_binds[BIND_FORWARD].button1      = CCPAD_UP;
		pad_binds[BIND_BACK].button1         = CCPAD_DOWN;
		pad_binds[BIND_LEFT].button1         = CCPAD_LEFT;
		pad_binds[BIND_RIGHT].button1        = CCPAD_RIGHT;
		pad_binds[BIND_JUMP].button1         = CCPAD_1;
		pad_binds[BIND_FLY_UP].button1       = CCPAD_1;
		pad_binds[BIND_FLY_DOWN].button1     = CCPAD_2;
		pad_binds[BIND_FLY].button1          = CCPAD_CUP;
		pad_binds[BIND_INVENTORY].button1    = CCPAD_3;
		pad_binds[BIND_PICK_BLOCK].button1   = CCPAD_4;
		pad_binds[BIND_DELETE_BLOCK].button1 = CCPAD_ZR;
		pad_binds[BIND_PLACE_BLOCK].button1  = CCPAD_ZL;
		pad_binds[BIND_HOTBAR_LEFT].button1  = CCPAD_L;
		pad_binds[BIND_HOTBAR_RIGHT].button1 = CCPAD_R;
		pad.port = Gamepad_Connect(0x5D5E, pad_binds);
	}
	fprintf(stderr, LC_NAME ": controller %04x:%04x %s%s, ClassiCube pad %d\n", m.vendor, m.product,
		m.driver[0] ? m.driver : "(no driver)", m.from_file ? " (luxpad map)" : "", pad.port);
}

static void pad_note_remote(void) { pad.used = 0; }

static void pad_release(void)
{
	int i;

	memset(pad.panel_held, 0, sizeof(pad.panel_held));
	for (i = 0; i < 4; i++)
		if (pad.held[i]) {
			Gamepad_SetButton(pad.port, d_btn[i], 0);
			pad.held[i] = 0;
		}
	for (i = 0; i < P_N; i++)
		if (pad.btn_held[i]) {
			Gamepad_SetButton(pad.port, pad.btn_held[i], 0);
			pad.btn_held[i] = 0;
		}
}

static void pad_lost(void)
{
	if (pad.port >= 0)
		pad_release();
	pad.dev = -1;
	pad.used = 0;
	pad_help = 0;			/* unplugged with the touchpad held: no release will come */
	fprintf(stderr, LC_NAME ": controller unplugged\n");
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

static void pad_button(int which, int down, uint32_t now)
{
	int btn = 0;

	if (panel_open) {				/* the panel takes remote keys */
		if (down)
			panel_key(which == P_CROSS ? RK_OK : which == P_L1 ? RK_VOLDN : which == P_R1 ? RK_VOLUP : RK_BACK, 1);
		return;
	}
	if (which == P_TOUCH) {			/* held: the legend */
		pad_help = down;
		return;
	}
	if (which == P_PS) {
		if (down) {
			panel_request = 1;
			panel_request_frame = script_frames;
		}
		return;
	}
	if (!down) {
		if (pad.btn_held[which])
			Gamepad_SetButton(pad.port, pad.btn_held[which], 0);
		pad.btn_held[which] = 0;
		return;
	}
	switch (which) {
	case P_CROSS:    btn = CCPAD_1; break;			/* jump; menus: choose */
	case P_CIRCLE:   btn = Gui.InputGrab ? CCPAD_SELECT : CCPAD_2; break;	/* menus: close; flying: down */
	case P_SQUARE:   btn = CCPAD_4; break;			/* pick the block in view */
	case P_TRIANGLE: btn = CCPAD_3; break;			/* block picker */
	case P_L1:       btn = CCPAD_L; break;
	case P_R1:       btn = CCPAD_R; break;
	case P_L2:       btn = CCPAD_ZL; break;			/* place */
	case P_R2:       btn = CCPAD_ZR; break;			/* break */
	case P_OPTIONS:  btn = Gui.InputGrab ? CCPAD_SELECT : CCPAD_START; break;
	case P_CREATE:   btn = CCPAD_CUP; break;		/* toggle flying */
	}
	(void)now;
	if (btn) {
		pad.btn_held[which] = (uint8_t)btn;
		Gamepad_SetButton(pad.port, btn, 1);
	}
}

static void pad_event(const struct input_event *ev, uint32_t now)
{
	int i;

	if (ev->type == EV_SYN && ev->code == SYN_REPORT && panel_open)
		pad_tick(now, 0);	/* retain a short press and release read in the same batch */
	if (pad.port < 0)
		return;
	if (ev->type == EV_KEY && ev->value != 2) {
		for (i = 0; i < P_N && pad.code[i] != ev->code; i++)
			;
		if (i < P_N) {
			pad.used = 1;
			pad_button(i, ev->value, now);
		}
	} else if (ev->type == EV_ABS && ev->code < ABS_CNT) {
		pad.val[ev->code] = ev->value;
		if (ev->code == pad.hx || ev->code == pad.hy || (pad_axis(ev->code) && (ev->code == pad.lx || ev->code == pad.ly || ev->code == pad.rx || ev->code == pad.ry)))
			pad.used = 1;
	}
}

/* once per frame: directions (stick or D-pad) -> virtual buttons, right stick -> camera */
static void pad_tick(uint32_t now, float delta)
{
	int lx, ly, rx, ry, want[4], i;

	if (pad.dev < 0 || pad.port < 0)
		return;
	lx = pad_axis(pad.lx);
	ly = pad_axis(pad.ly);
	want[D_UP] = ly <= -PAD_WALK || pad.val[pad.hy] < 0;
	want[D_DOWN] = ly >= PAD_WALK || pad.val[pad.hy] > 0;
	want[D_LEFT] = lx <= -PAD_WALK || pad.val[pad.hx] < 0;
	want[D_RIGHT] = lx >= PAD_WALK || pad.val[pad.hx] > 0;
	for (i = 0; i < 4; i++) {
		if (panel_open) {			/* edges and repeats as remote keys */
			if (want[i] && (!pad.panel_held[i] || (now - pad.dir_since[i] >= REPEAT_DELAY && now - pad.dir_rep[i] >= REPEAT_MS))) {
				if (!pad.panel_held[i])
					pad.dir_since[i] = now;
				pad.dir_rep[i] = now;
				panel_key(d_rk[i], pad.panel_held[i] ? 2 : 1);
			}
			pad.panel_held[i] = (uint8_t)want[i];
			continue;
		}
		if (want[i] && !pad.held[i]) {
			pad.dir_since[i] = pad.dir_rep[i] = now;
			Gamepad_SetButton(pad.port, d_btn[i], 1);
		} else if (!want[i] && pad.held[i]) {
			Gamepad_SetButton(pad.port, d_btn[i], 0);
		} else if (want[i] && Gui.InputGrab && now - pad.dir_since[i] >= REPEAT_DELAY && now - pad.dir_rep[i] >= REPEAT_MS) {
			pad.dir_rep[i] = now;		/* menus: our own key repeat */
			Gamepad_SetButton(pad.port, d_btn[i], 0);
			Gamepad_SetButton(pad.port, d_btn[i], 1);
		}
		pad.held[i] = (uint8_t)want[i];
	}
	if (panel_open || Gui.InputGrab)
		return;
	rx = pad_axis(pad.rx);
	ry = pad_axis(pad.ry);
	if (rx || ry) {
		/* quadratic: fine aim near the centre, PAD_LOOK_DPS at full deflection */
		float kx = (float)(rx * (rx < 0 ? -rx : rx)) / 10000.0f, ky = (float)(ry * (ry < 0 ? -ry : ry)) / 10000.0f;
		float d = deg_to_raw((float)PAD_LOOK_DPS * delta);

		raw_dx += kx * d;
		raw_dy += (Camera.Invert ? -ky : ky) * d;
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
			kind |= DEV_PAD;		/* game controller */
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
		if (kind & DEV_PAD)
			pad_open(fd, ndev);
		snprintf(devs[ndev].node, sizeof(devs[ndev].node), "%.20s", de->d_name);
		ndev++;
		have_keyboard |= kind & DEV_KEYBOARD;
		fprintf(stderr, LC_NAME ": %s \"%s\":%s%s%s%s\n", path, name, kind & DEV_REMOTE ? " remote" : "",
			kind & DEV_KEYBOARD ? " keyboard" : "", kind & DEV_MOUSE ? " mouse" : "", kind & DEV_PAD ? " controller" : "");
	}
	if (dir)
		closedir(dir);
}

static void poll_devices(uint32_t now)
{
	struct input_event ev;
	int i;

	if (use_devices && now - last_scan > 3000) {	/* USB keyboards/mice plugged in later */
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
				if (ev.type == EV_KEY && ev.code == BTN_LEFT && ev.value != 2 && pad.port >= 0 && pad.dev >= 0) {
					pad.used = 1;
					pad_button(P_TOUCH, ev.value, now);
				}
				continue;
			}
			if (ev.type == EV_KEY) {
				int r = (devs[i].kind & DEV_REMOTE) ? luxgame_remote_code(ev.code) : -1;

				if (r >= 0)
					remote_event(r, ev.value, now);
				else if (ev.code == BTN_LEFT || ev.code == BTN_RIGHT || ev.code == BTN_MIDDLE)
					Input_Set(ev.code == BTN_LEFT ? CCMOUSE_L : ev.code == BTN_RIGHT ? CCMOUSE_R : CCMOUSE_M,
						  ev.value != 0);
				else if (devs[i].kind & DEV_KEYBOARD)
					kbd_event(ev.code, ev.value);
			} else if (ev.type == EV_REL) {
				mouse_rel(ev.code, ev.value);
			}
		}
		if (n < 0 && errno == ENODEV) {	/* unplugged */
			if (devs[i].kind & DEV_PAD)
				pad_lost();
			close(devs[i].fd);
			devs[i] = devs[--ndev];
			if (pad.dev == ndev)
				pad.dev = i;
			release_all();
			Input_Clear();
			i--;
		}
	}
}

/*########################################################################################################################*
*------------------------------------------------------SSH terminal-------------------------------------------------------*
*#########################################################################################################################*/
/* Terminals send no key-up: a key counts as held until TERM_HOLD_MS without a repeat (4x that
 * before the terminal's autorepeat starts). Remote keys: arrows, Enter = OK, Backspace = BACK,
 * m = MENU (hold m, or m then i: system panel), i/Tab = INPUT, p/space = PLAY, -/+ = VOL,
 * 0 = MUTE. Other printable keys and Esc go to ClassiCube as keyboard keys. Ctrl-C quits. */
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

static void term_keyboard(int key, int ch)
{
	Input_SetPressed(key);
	if (ch)
		Event_RaiseInt(&InputEvents.Press, ch);
	Input_SetReleased(key);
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
		case 0x1b: term_keyboard(CCKEY_ESCAPE, 0); break;
		case 3: raise(SIGINT); break;		/* Ctrl-C */
		default:
			if (c >= 'a' && c <= 'z')
				term_keyboard(CCKEY_A + (c - 'a'), c);
			else if (c >= 'A' && c <= 'Z')
				term_keyboard(CCKEY_A + (c - 'A'), c);
			else if (c >= '1' && c <= '9')
				term_keyboard(CCKEY_1 + (c - '1'), c);
			else if (c > ' ' && c < 0x7f && Gui.InputGrab)
				Event_RaiseInt(&InputEvents.Press, c);
		}
	}
	for (t = 0; t < 4; t++)
		if (term_held[t].r && (int32_t)(now - term_held[t].until) >= 0) {
			remote_event(term_held[t].r - 1, 0, now);
			term_held[t].r = 0;
		}
}

/*########################################################################################################################*
*-----------------------------------------------------Test scripts--------------------------------------------------------*
*#########################################################################################################################*/
/* LUXCUBE_SCRIPT=file: one command per line, run in order while the game plays.
 *   wait MS | frames N | world           (world: until a map is loaded and nothing has the input)
 *   press KEY | release KEY | tap KEY [MS]   KEY = UP DOWN LEFT RIGHT OK BACK MENU INPUT PLAY VOLDN VOLUP MUTE
 *   kbd NAME [MS]                         USB keyboard key by ClassiCube name (W, Space, Escape, ...)
 *   look YAW PITCH | pos X Y Z | fly 0/1 | gen SEED [W H L] (and wait for it)
 *   shot NAME | probe [TAG] | memory [TAG] | log TEXT | quit */
static FILE *script;
static int script_line;
static uint32_t script_until, script_frame_until, script_release_at;
static int script_release_r = -1, script_release_kbd, script_wait_world;

static int remote_by_name(const char *s)
{
	int r;

	for (r = 0; r < RK_N; r++)
		if (!strcmp(s, luxgame_rk_names[r]))
			return r;
	return -1;
}

static void probe(const char *tag)
{
	struct Entity *e = &Entities.CurPlayer->Base;
	struct RayTracer *t = &Game_SelectedPos;
	int held = (int)Inventory_SelectedBlock, at = -1, next = -1;

	if (World.Loaded && t->valid && World_Contains(t->pos.x, t->pos.y, t->pos.z))
		at = World_GetBlock(t->pos.x, t->pos.y, t->pos.z);
	if (World.Loaded && t->valid && World_Contains(t->translatedPos.x, t->translatedPos.y, t->translatedPos.z))
		next = World_GetBlock(t->translatedPos.x, t->translatedPos.y, t->translatedPos.z);
	fprintf(stderr, LC_NAME ": PROBE %s gametime=%dms frame=%u mode=%s grab=%s inventory=%d pause=%d panel=%d "
		"pos=%d,%d,%d yaw=%d pitch=%d slot=%d held=%d target=%s%d,%d,%d block=%d free=%d,%d,%d block=%d\n",
		tag, (int)(Game.Time * 1000.0), script_frames, mode == LC_LOOK ? "LOOK" : "WALK", Gui.InputGrab ? "yes" : "no",
		Gui_GetScreen(GUI_PRIORITY_INVENTORY) != NULL, Gui_GetScreen(GUI_PRIORITY_MENU) != NULL, panel_open,
		(int)e->Position.x, (int)e->Position.y, (int)e->Position.z, (int)e->Yaw, (int)e->Pitch,
		Inventory.SelectedIndex, held, t->valid ? "" : "none:", t->pos.x, t->pos.y, t->pos.z, at,
		t->translatedPos.x, t->translatedPos.y, t->translatedPos.z, next);
}

static void script_look(float yaw, float pitch)
{
	struct Entity *e = &Entities.CurPlayer->Base;
	struct LocationUpdate u;

	u.flags = LU_HAS_YAW | LU_HAS_PITCH;
	u.yaw = yaw;
	u.pitch = pitch;
	e->VTABLE->SetLocation(e, &u);
}

static int kbd_by_name(const char *s)
{
	cc_string name = String_FromReadonly(s);
	int i;

	for (i = 0; i < INPUT_COUNT; i++)
		if (Input_StorageNames[i] && String_CaselessEqualsConst(&name, Input_StorageNames[i]))
			return i;
	return INPUT_NONE;
}

static void script_poll(uint32_t now)
{
	char line[256], cmd[32], arg[128];
	int n;

	if (!script)
		return;
	if (script_release_r >= 0 && (int32_t)(now - script_release_at) >= 0) {
		remote_event(script_release_r, 0, now);
		script_release_r = -1;
	}
	if (script_release_kbd && (int32_t)(now - script_release_at) >= 0) {
		Input_SetReleased(script_release_kbd);
		script_release_kbd = 0;
	}
	if (script_release_r >= 0 || script_release_kbd)
		return;
	if ((int32_t)(now - script_until) < 0 || (int32_t)(script_frames - script_frame_until) < 0)
		return;
	if (script_wait_world) {
		if (!World.Loaded || Gui.InputGrab || panel_open)
			return;
		script_wait_world = 0;
	}
	while (fgets(line, sizeof(line), script)) {
		script_line++;
		arg[0] = '\0';
		n = sscanf(line, "%31s %127[^\n]", cmd, arg);
		if (n < 1 || cmd[0] == '#')
			continue;
		fprintf(stderr, LC_NAME ": script %d: %s %s\n", script_line, cmd, arg);
		if (!strcmp(cmd, "wait")) {
			script_until = now + (uint32_t)atoi(arg);
			return;
		} else if (!strcmp(cmd, "frames")) {
			script_frame_until = script_frames + (uint32_t)atoi(arg);
			return;
		} else if (!strcmp(cmd, "world")) {
			script_wait_world = 1;
			return;
		} else if (!strcmp(cmd, "press") || !strcmp(cmd, "release") || !strcmp(cmd, "tap")) {
			char key[16];
			int ms = 120, r;

			if (sscanf(arg, "%15s %d", key, &ms) < 1 || (r = remote_by_name(key)) < 0) {
				fprintf(stderr, LC_NAME ": script: unknown key '%s'\n", arg);
				continue;
			}
			remote_event(r, cmd[0] != 'r', now);
			if (cmd[0] == 't') {
				script_release_r = r;
				script_release_at = now + (uint32_t)ms;
			}
			return;
		} else if (!strcmp(cmd, "kbd")) {
			char key[32];
			int ms = 120, k;

			if (sscanf(arg, "%31s %d", key, &ms) < 1 || (k = kbd_by_name(key)) == INPUT_NONE) {
				fprintf(stderr, LC_NAME ": script: unknown keyboard key '%s'\n", arg);
				continue;
			}
			Input_SetPressed(k);
			script_release_kbd = k;
			script_release_at = now + (uint32_t)ms;
			return;
		} else if (!strcmp(cmd, "look")) {
			float yaw = 0, pitch = 0;
			int y = 0, p = 0;

			sscanf(arg, "%d %d", &y, &p);
			yaw = (float)y;
			pitch = (float)(p < 0 ? p + 360 : p);
			script_look(yaw, pitch);
		} else if (!strcmp(cmd, "gen")) {	/* gen SEED [W H L]: fixed world, then wait for it */
			int seed = 1, w = 128, h = 64, l = 128;

			sscanf(arg, "%d %d %d %d", &seed, &w, &h, &l);
			Gen_Start(&NotchyGen, seed, w, h, l);
			script_wait_world = 1;
			return;
		} else if (!strcmp(cmd, "pos")) {	/* pos X Y Z: teleport (feet position) */
			struct Entity *e = &Entities.CurPlayer->Base;
			struct LocationUpdate u;
			int x = 0, y = 0, z = 0;

			sscanf(arg, "%d %d %d", &x, &y, &z);
			u.flags = LU_HAS_POS | LU_POS_ABSOLUTE_INSTANT;
			u.pos = Vec3_Create3(x + 0.5f, (float)y, z + 0.5f);
			e->VTABLE->SetLocation(e, &u);
		} else if (!strcmp(cmd, "fly")) {	/* fly 1/0: hover (flying + noclip off) */
			struct LocalPlayer *pl = Entities.CurPlayer;

			pl->Hacks.Enabled = pl->Hacks.CanFly = true;
			HacksComp_SetFlying(&pl->Hacks, atoi(arg) != 0);
		} else if (!strcmp(cmd, "shot")) {
			lc_shot(arg);		/* written when this frame is presented */
			return;
		} else if (!strcmp(cmd, "probe")) {
			probe(arg);
		} else if (!strcmp(cmd, "log")) {
			fprintf(stderr, LC_NAME ": LOG %s\n", arg);
		} else if (!strcmp(cmd, "memory")) {
			lc_memory_report(arg);
		} else if (!strcmp(cmd, "quit")) {
			lc_quit(0);
			return;
		} else {
			fprintf(stderr, LC_NAME ": script: unknown command '%s'\n", cmd);
		}
	}
	fprintf(stderr, LC_NAME ": script finished\n");
	fclose(script);
	script = NULL;
}

/*########################################################################################################################*
*--------------------------------------------------------Common-----------------------------------------------------------*
*#########################################################################################################################*/
static void poll_sources(uint32_t now)
{
	poll_devices(now);
	poll_terminal(now);
	script_poll(now);
}

static void on_chat(void *obj, const cc_string *msg, int type)
{
	(void)obj;
	if (msg->length && type == MSG_TYPE_NORMAL)	/* the chat log, also on the console/SSH */
		fprintf(stderr, LC_NAME ": chat: %.*s\n", (int)msg->length, msg->buffer);
}

void lc_input_init(void)
{
	const char *s, *in = getenv("LUXCUBE_INPUT");

	/* The stand-in (laptop) never touches /dev/input unless asked: EVIOCGRAB would take the
	 * laptop's own keyboard away. */
	use_devices = in ? strcmp(in, "0") != 0 : !lc_standin;
	atexit(lc_input_close);			/* also after a crash report: terminal back, grabs released */
	if (use_devices)
		scan_devices();
	last_scan = lc_now_ms();
	Event_Register_(&ChatEvents.ChatReceived, NULL, on_chat);
	s = getenv("LUXCUBE_TERMINAL");		/* stand-in: only when asked (laptop pty tests) */
	if ((s ? strcmp(s, "0") != 0 : !lc_standin) && isatty(0) && !tcgetattr(0, &term_orig)) {
		struct termios t = term_orig;

		cfmakeraw(&t);
		t.c_oflag |= OPOST | ONLCR;		/* keep the log readable */
		t.c_lflag |= ISIG;			/* Ctrl-C still quits */
		tcsetattr(0, TCSANOW, &t);
		fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
		term_raw = 1;
	}
	s = getenv("LUXCUBE_SCRIPT");
	if (s && *s) {
		script = fopen(s, "r");
		if (!script)
			fprintf(stderr, LC_NAME ": cannot open script %s\n", s);
	}
	fprintf(stderr, LC_NAME ": %d input device(s)%s%s\n", ndev, term_raw ? ", terminal keys" : "",
		script ? ", test script" : "");
}

void lc_input_poll(float delta)
{
	uint32_t now = lc_now_ms();

	script_frames++;
	poll_sources(now);
	remote_tick(now, delta);
	pad_tick(now, delta);
	if (panel_request && (int32_t)(script_frames - panel_request_frame) >= 0) {
		panel_request = 0;
		panel_run();
	}
}

void lc_input_close(void)
{
	int i;

	for (i = 0; i < ndev; i++) {
		ioctl(devs[i].fd, EVIOCGRAB, 0);
		close(devs[i].fd);
	}
	ndev = 0;
	if (term_raw)
		tcsetattr(0, TCSANOW, &term_orig);
	term_raw = 0;
}
