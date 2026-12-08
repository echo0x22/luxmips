/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: the remote-control layer of the framebuffer frontend (lux_nav.c) and the few gui.c
 * hooks it needs (added by patches/netsurf-0001-luxsurf.patch). */
#ifndef NETSURF_FB_LUX_NAV_H
#define NETSURF_FB_LUX_NAV_H

#include <stdbool.h>
#include <libnsfb.h>
#include <libnsfb_event.h>

struct gui_window;

/* the toolbar buttons the remote can focus, left to right */
enum { LUX_TB_BACK, LUX_TB_FORWARD, LUX_TB_RELOAD, LUX_TB_HOME, LUX_TB_URL, LUX_TB_ADS, LUX_TB_JS,
       LUX_TB_ZOOM, LUX_TB_COUNT };
enum { LUX_EV_START, LUX_EV_STOP, LUX_EV_NEW_CONTENT };

/* lux_nav.c */
void lux_nav_init(struct gui_window *gw);
void lux_nav_start_clock(void);
bool lux_nav_input(struct gui_window *gw, nsfb_event_t *ev);
void lux_nav_draw(struct gui_window *gw, nsfb_t *nsfb, int ox, int oy);
void lux_nav_event(struct gui_window *gw, int what);
void lux_nav_painted(struct gui_window *gw);
void lux_nav_poll(void);
void lux_nav_url_escape(struct gui_window *gw);
/* the text for key in the menu's language (lang/<code>.lang via luxi18n.h), never NULL */
const char *lux_text(const char *key);

/* gui.c */
void lux_gui_get_scroll(struct gui_window *gw, int *sx, int *sy);
void lux_gui_get_size(struct gui_window *gw, int *w, int *h);
void lux_gui_scroll(struct gui_window *gw, int dx, int dy);
void lux_gui_queue_redraw(struct gui_window *gw, int x0, int y0, int x1, int y1);
void lux_gui_toolbar_focus(struct gui_window *gw, int sel);
void lux_gui_toolbar_press(struct gui_window *gw, int sel);
void lux_gui_input(struct gui_window *gw, nsfb_event_t *ev);
nsfb_t *lux_gui_nsfb(void);
void lux_gui_quit(void);

#endif
