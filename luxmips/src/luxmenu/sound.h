/* SPDX-License-Identifier: GPL-2.0-only */
/* Sound profile (sound.c): the rows TONE_MODE, TONE_BASS, TONE_TREBLE of Settings > Sound.
 * tone_tick() returns as geometry_tick() does (ms until the save is due, INT_MAX, or -1).
 * tone_enhance_get/set: Enhanced sound (/etc/luxaud.conf "dsp": 0 off, 1 on, 2 night), which
 * moves the tone from the driver to the players; tone_curve: its response for the page. */
#ifndef LUXMENU_SOUND_H
#define LUXMENU_SOUND_H
#include <stdint.h>
enum { TONE_MODE, TONE_BASS, TONE_TREBLE, TONE_ROWS };
void tone_init(void);
void tone_set_defer(int on);
int tone_tick(uint32_t now, int force);
int tone_available(void);
int tone_get(int row);
int tone_mode_count(void);
const char *tone_mode_name(void);
const char *tone_mode_key(int mode);
int tone_change(int row, int key);
int tone_enhance_get(void);
void tone_enhance_set(int on);
enum { TONE_CURVE_N = 33 };
int tone_curve(int16_t *db16);
#endif
