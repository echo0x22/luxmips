/* SPDX-License-Identifier: GPL-2.0-only */
/* Picture settings (picture.c); each *_available() is 0 where the hardware is not there. */
#ifndef LUXMENU_PICTURE_H
#define LUXMENU_PICTURE_H
#include <stdint.h>

enum { PIC_NEUTRAL, PIC_WARM, PIC_COOL, PIC_BALANCES };
void picture_init(void);
void picture_set_vblank_defer(int on);
void picture_flush_vblank(void);
int picture_available(void);
int picture_brightness(void);
int picture_balance(void);
int picture_set(int brightness, int balance);
int picture_saturation_available(void);
int picture_saturation(void);
int picture_set_saturation(int value);
int picture_contrast_available(void);
int picture_contrast(void);
int picture_set_contrast(int value);
/* Through black (app changes): 256 = the setting, 0 = black; fade() steps there in ms (blocks). */
void picture_dim(int level);
void picture_fade(int from, int to, int ms);
int picture_dimmed(void);
/* Commit a settled preview. Returns milliseconds to next commit, -1 on save failure. */
int picture_tick(uint32_t now, int force);
#ifdef LUXMENU_SIM
uint32_t picture_sim_gain(void);
#endif
#endif
