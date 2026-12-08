/* SPDX-License-Identifier: GPL-2.0-only */
/* Keystone (geometry.c): steps -KEYSTONE_LIMIT..KEYSTONE_LIMIT, 0 = none. geometry_tick()
 * saves a settled value: ms until it is due, INT_MAX when nothing is, -1 when the save failed
 * (the saved value is back on screen). */
#ifndef LUXMENU_GEOMETRY_H
#define LUXMENU_GEOMETRY_H
#include <stdint.h>

#define KEYSTONE_LIMIT 45
void geometry_init(void);
void geometry_set_vblank_defer(int on);
void geometry_flush_vblank(void);
int geometry_available(void);
int geometry_keystone(void);
int geometry_set(int step);
int geometry_tick(uint32_t now, int force);
#endif
