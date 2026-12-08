/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade: what the three games share on screen. The background (a warm near-black gradient with
 * a soft light behind the middle, as LuxMenu's) is painted once together with what never changes in
 * a game's screen (look_static: the title, frames, empty panels, key chips) and copied into any
 * rectangle; the title sits top left beside LuxMenu's lens; panels are cards with a number under a
 * small label. */
#include "arcade.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t *bg; /* the background and the game's static parts over it */
static int bg_key = -1;

void look_init(void)
{
	bg = calloc((size_t)SW * SH, 4);
	for (int y = 0; y < SH; y++)
		bg_row[y] = lerp_c(RGB(24, 20, 18), RGB(9, 8, 8), (unsigned)(y * 256 / (SH - 1)));
}

/* The layer back() copies from: the background, then paint() (the game's parts that never change
 * for this key: the layout of a field size, the walls) drawn over it, as the game's draw() would.
 * Painted again only when the key changes, so a whole screen is one copy plus what moves. */
void look_static(int key, void (*paint)(void))
{
	uint32_t *screen = buf;
	if (key == bg_key)
		return;
	buf = bg;
	set_clip(0, 0, SW / 2, SH); /* the background is symmetric about the middle: the left half, mirrored */
	background();
	glow(SW / 2, SH / 2 + 40, 560, RGB(255, 170, 90), 16);
	glow(SW / 2, -120, 520, RGB(255, 200, 140), 10);
	for (int y = 0; y < SH; y++)
		for (uint32_t *l = bg + y * SW, *r = l + SW - 1; l < r; l++, r--)
			*r = *l;
	no_clip();
	if (paint)
		paint();
	no_clip();
	buf = screen;
	bg_key = key;
}

void back(int x, int y, int w, int h)
{
	if (x < 0)
		w += x, x = 0;
	if (y < 0)
		h += y, y = 0;
	if (x + w > SW)
		w = SW - x;
	if (y + h > SH)
		h = SH - y;
	for (int yy = y; yy < y + h; yy++)
		copy_px(buf + yy * SW + x, bg + yy * SW + x, w);
}

void title_bar(int title, const char *right)
{
	ring(82, 72, 16, 12, C_AMBER, 255);
	ring(82, 72, 8, 6, C_AMBER, 140);
	glow(82, 72, 26, C_AMBER, 40);
	text(&f28, 116, 83, T(title), C_INK, 255);
	if (right)
		text_r(&f20, SW - 80, 81, right, C_MUTE);
}

void panel_card(int x, int y, int w, int h)
{
	round_rect(x, y, w, h, 22, C_PANEL, 236);
	round_frame(x, y, w, h, 22, 1, C_LINE, 200);
}

void stat_box(int x, int y, int label, const char *value, uint32_t c)
{
	text(&f20, x, y, T(label), C_MUTE, 255);
	text(&f44, x - 2, y + 50, value, c, 255);
}

const char *key_name(int a)
{
	switch (a) {
	case A_UP: return "↑";
	case A_DOWN: return "↓";
	case A_LEFT: return "← →";
	case A_OK: return "OK";
	case A_BACK: return "BACK";	/* the remote's own word, as everywhere in LuxMIPS */
	case A_ALT: return "PLAY";
	}
	return "";
}

void hints(int x, int y, const int *kl, int n)
{
	for (int i = 0; i < n; i++)
		chip(x, y + i * 42, key_name(kl[2 * i]), T(kl[2 * i + 1]));
}

void fmt_num(char *out, int cap, long v)
{
	char tmp[32];
	int n = snprintf(tmp, sizeof(tmp), "%ld", v < 0 ? -v : v), o = 0;
	if (v < 0 && o < cap - 1)
		out[o++] = '-';
	for (int i = 0; i < n && o < cap - 4; i++) {
		if (i && (n - i) % 3 == 0) {  /* a thin space between thousands */
			out[o++] = (char)0xe2;
			out[o++] = (char)0x80;
			out[o++] = (char)0x89;
		}
		out[o++] = tmp[i];
	}
	out[o] = 0;
}

void fmt_time(char *out, int cap, long ms)
{
	long s = ms / 1000;
	if (s >= 3600)
		snprintf(out, (size_t)cap, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(out, (size_t)cap, "%ld:%02ld", s / 60, s % 60);
}
