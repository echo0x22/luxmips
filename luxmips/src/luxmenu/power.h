/* SPDX-License-Identifier: GPL-2.0-only */
/* POWER key (power.c): one timing rule for the menu, the console and apps. */
#ifndef LUXMENU_POWER_H
#define LUXMENU_POWER_H
#include "lm.h"

/* One rule for POWER from every source (IR remote, phone, panel keys), in ms. */
#define POWER_TAP_MS 500     /* a press longer than this is a hold: the countdown shows */
#define POWER_DOUBLE_MS 500  /* the second press must come this soon after the first release */
#define POWER_HOLD_MS 2500   /* held this long: power off (the countdown shows the last 2 s) */
#define POWER_SLEEP_CARD_MS 1200 /* "Sleep / Press power to wake" before the light goes out */
#define POWER_OFF_CARD_MS 3000   /* "Switching off / To switch on, unplug and plug in" */
#define POWER_LOST_MS 750 /* no autorepeat for this long: the key is not held (release lost) */

enum power_action {
  PA_NONE,
  PA_SINGLE, /* one short press: what POWER did before (Settings > System > Power) */
  PA_SLEEP,  /* two presses: pause the app (or end a receiver), show the sleep card */
  PA_DARK,   /* the card has been read: luxpower sleep (light, picture, sound off) */
  PA_WAKE,   /* a press while asleep or before the light went out: everything back */
  PA_OFF,    /* held: end the app, show the off card */
  PA_HALT,   /* the off card has been read: luxpower poweroff */
};
enum { PC_NONE, PC_COUNT, PC_SLEEP, PC_OFF };

int power_input(const struct key_ev *e); /* every key event first: 1 = taken (K_POWER;
                                            any key while asleep or switching off) */
int power_next(void);    /* the action due now (PA_*), PA_NONE when nothing is */
int power_wait(void);    /* ms to its next timer; INT_MAX when none */
int power_card(void);    /* PC_*: the card the screen's owner shows now */
void power_card_draw(void); /* in the volume mark's place (bottom left) */
int power_dark(void);    /* luxpower sleep has run: nothing is drawn */
int power_wake_for(const char *ctl); /* a FIFO line while resting (not the laser): 1 = do
                                        PA_WAKE now */
void power_off_now(void); /* Settings > Power off: the off card, then the halt */

/* the hardware (luxpower), for the screen's owners */
void power_hw_dark(int grab);    /* PA_DARK; grab: take every input device meanwhile */
void power_hw_light(int ungrab); /* PA_WAKE (luxpower wake runs in the background) */
void power_hw_halt(void);        /* PA_HALT */

/* the menu or the console has the screen (main.c); an app: apps.c */
void power_menu(int action, int console);
int app_console_power(void); /* the card over the console; ms to its next frame */
void ui_power_prepare(int off); /* ui.c: drawers closed, the background receiver stopped */
void ui_power_wake(void);       /* ui.c: full redraw, the idle timer from now */
#endif
