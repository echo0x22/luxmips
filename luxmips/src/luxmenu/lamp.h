/* SPDX-License-Identifier: GPL-2.0-only */
/* Lamp brightness (lamp.c): LAMP_MIN..100 % in steps of LAMP_STEP. lamp_tick() returns as
 * geometry_tick() does (ms until the save is due, INT_MAX, or -1). */
#ifndef LUXMENU_LAMP_H
#define LUXMENU_LAMP_H
#include <stdint.h>

#define LAMP_MIN 5
#define LAMP_STEP 5
void lamp_init(void);
int lamp_available(void);
int lamp_level(void);
int lamp_set(int value);
int lamp_tick(uint32_t now, int force);
#endif
