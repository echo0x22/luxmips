/* SPDX-License-Identifier: GPL-2.0-only */
/* POWER: one timing rule for every source (the IR remote, the phone's remote, the panel keys),
 * whoever has the screen (the menu, an app, the console). The menu's input layer reads all of
 * them (while an app runs the system remotes stay grabbed, input_dev.c), so every key passes
 * power_input() first and the screen's owner asks power_next() what is due:
 *
 *   one press, then nothing for 0.5 s   PA_SINGLE: what POWER did before (Settings > Power)
 *   a second press within 0.5 s         PA_SLEEP: the app pauses (a receiver ends), the sleep
 *                                       card for 1.2 s, then PA_DARK: luxpower sleep
 *   held 0.5 s                          the countdown "Power off in 2..."; let go: cancelled
 *   held 2.5 s                          PA_OFF: the app ends, the off card for 3 s, then
 *                                       PA_HALT: luxpower poweroff
 *   asleep, a press                     PA_WAKE at once; held on: the countdown and power off.
 *                                       Quick presses right after it do not sleep again
 *
 * A hold counts only while the key autorepeats (the remote, the phone and the panel keys all
 * do, every 110-125 ms after 500 ms): a press whose release got lost never powers off.
 * While resting every other key is swallowed. The hardware is luxpower's (../luxpower):
 * docs/linux/POWER_KEY_SLEEP_2026-11-28.md. */
#include <errno.h>
#include <limits.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "lamp.h"
#include "power.h"

#define LUXPOWER "/usr/local/bin/luxpower"

enum { S_IDLE, S_DOWN, S_GAP, S_SWALLOW };              /* the key */
enum { PH_AWAKE, PH_SLEEPCARD, PH_DARK, PH_OFFCARD, PH_HALT }; /* the projector */

static struct {
  int st, quiet, gap_quiet; /* quiet: the press woke it, only a hold counts */
  uint32_t down_t, up_t, seen_t; /* seen: the last down or autorepeat of the held key */
  int phase, card, dark, grabbed;
  uint32_t phase_t;
  int q[4], nq;
  pid_t waking; /* luxpower wake still running */
} pw;

static void push(int a) {
  if (pw.nq < 4)
    pw.q[pw.nq++] = a;
}

static int resting(void) { return pw.phase == PH_SLEEPCARD || pw.phase == PH_DARK; }
int power_dark(void) { return pw.dark; }
int power_card(void) { return pw.card; }

int power_input(const struct key_ev *e) {
  uint32_t t = e->t ? e->t : now_ms();

  if (pw.phase == PH_OFFCARD || pw.phase == PH_HALT)
    return 1;
  if (e->key != K_POWER)
    return resting();
  if (e->value == 2) {
    pw.seen_t = t;
    return 1;
  }
  if (e->value == 1) {
    if ((pw.st == S_DOWN || pw.st == S_SWALLOW) && (int)(t - pw.seen_t) < POWER_LOST_MS)
      return 1; /* (a second down without an up; an older one lost its release) */
    pw.seen_t = t;
    if (pw.st == S_DOWN || pw.st == S_SWALLOW)
      pw.st = S_IDLE;
    if (resting()) { /* asleep, or the card is still up: back at once */
      pw.phase = PH_AWAKE;
      pw.card = PC_NONE;
      push(PA_WAKE);
      pw.st = S_DOWN;
      pw.quiet = 1;
      pw.down_t = t;
      return 1;
    }
    if (pw.st == S_GAP && !pw.gap_quiet) { /* the second press */
      pw.st = S_SWALLOW;
      pw.phase = PH_SLEEPCARD;
      pw.phase_t = t;
      pw.card = PC_SLEEP;
      push(PA_SLEEP);
      return 1;
    }
    pw.quiet = pw.st == S_GAP; /* (pressed again right after a wake) */
    pw.st = S_DOWN;
    pw.down_t = t;
    return 1;
  }
  if (pw.st == S_DOWN) {
    if (pw.card == PC_COUNT) { /* let go before 2.5 s: nothing happens */
      pw.card = PC_NONE;
      pw.st = S_IDLE;
    } else {
      pw.st = S_GAP;
      pw.up_t = t;
      pw.gap_quiet = pw.quiet;
    }
  } else if (pw.st == S_SWALLOW) {
    pw.st = S_IDLE;
  }
  return 1;
}

int power_next(void) {
  uint32_t t = now_ms();

  if (pw.waking > 0 && waitpid(pw.waking, NULL, WNOHANG) != 0)
    pw.waking = 0;
  if (pw.nq) {
    int a = pw.q[0];
    memmove(pw.q, pw.q + 1, (size_t)--pw.nq * sizeof(pw.q[0]));
    return a;
  }
  if (pw.st == S_DOWN && (int)(t - pw.seen_t) >= POWER_LOST_MS) {
    pw.st = S_IDLE; /* no autorepeat: not held after all (its release was lost, e.g. in an
                       input_flush() or with the device): cancelled */
    if (pw.card == PC_COUNT)
      pw.card = PC_NONE;
  }
  if (pw.st == S_DOWN && pw.phase == PH_AWAKE) {
    int held = (int)(t - pw.down_t);

    if (held >= POWER_HOLD_MS) {
      pw.st = S_SWALLOW;
      pw.phase = PH_OFFCARD;
      pw.phase_t = t;
      pw.card = PC_OFF;
      return PA_OFF;
    }
    if (held >= POWER_TAP_MS)
      pw.card = PC_COUNT;
  }
  if (pw.st == S_GAP && (int)(t - pw.up_t) >= POWER_DOUBLE_MS) {
    pw.st = S_IDLE;
    if (!pw.gap_quiet)
      return PA_SINGLE;
  }
  if (pw.phase == PH_SLEEPCARD && (int)(t - pw.phase_t) >= POWER_SLEEP_CARD_MS) {
    pw.phase = PH_DARK;
    pw.card = PC_NONE;
    return PA_DARK;
  }
  if (pw.phase == PH_OFFCARD && (int)(t - pw.phase_t) >= POWER_OFF_CARD_MS) {
    pw.phase = PH_HALT;
    return PA_HALT;
  }
  return PA_NONE;
}

static int left(uint32_t since, int ms) {
  int l = ms - (int)(now_ms() - since);
  return l > 0 ? l : 0;
}

int power_wait(void) {
  int w = INT_MAX;

  if (pw.nq)
    return 0;
  if (pw.st == S_DOWN && pw.phase == PH_AWAKE)
    w = pw.card == PC_COUNT ? 16 : left(pw.down_t, POWER_TAP_MS);
  if (pw.st == S_DOWN && left(pw.seen_t, POWER_LOST_MS) < w)
    w = left(pw.seen_t, POWER_LOST_MS);
  if (pw.st == S_GAP && left(pw.up_t, POWER_DOUBLE_MS) < w)
    w = left(pw.up_t, POWER_DOUBLE_MS);
  if (pw.phase == PH_SLEEPCARD && left(pw.phase_t, POWER_SLEEP_CARD_MS) < w)
    w = left(pw.phase_t, POWER_SLEEP_CARD_MS);
  if (pw.phase == PH_OFFCARD && left(pw.phase_t, POWER_OFF_CARD_MS) < w)
    w = left(pw.phase_t, POWER_OFF_CARD_MS);
  if (pw.waking > 0 && w > 250)
    w = 250; /* (to reap it) */
  return w;
}

int power_wake_for(const char *ctl) {
  if (!resting() || !strncmp(ctl, "laser", 5) || !strncmp(ctl, "pointer", 7))
    return 0;
  pw.phase = PH_AWAKE;
  pw.card = PC_NONE;
  pw.st = S_IDLE;
  return 1;
}

void power_off_now(void) {
  if (pw.phase == PH_OFFCARD || pw.phase == PH_HALT)
    return;
  pw.st = S_IDLE;
  pw.phase = PH_OFFCARD;
  pw.phase_t = now_ms();
  pw.card = PC_OFF;
  push(PA_OFF);
}

/* ---------------------------------------------------------------- the card */
void power_card_draw(void) {
  const int x0 = 48, y0 = 578, y1 = 650, cy = (y0 + y1) / 2, icx = x0 + 36,
            tx = x0 + 74, xmax = 496;
  char title[96], hint[128], fit[128];
  uint32_t accent = C_AMBER;
  int frac = 0, tw, hw, x1;

  if (pw.card == PC_COUNT) {
    int held = (int)(now_ms() - pw.down_t), rest = POWER_HOLD_MS - held;

    snprintf(title, sizeof(title), I("power.count"), (rest > 0 ? rest + 999 : 0) / 1000);
    snprintf(hint, sizeof(hint), "%s", I("power.cancel"));
    frac = (held - POWER_TAP_MS) * 4096 / (POWER_HOLD_MS - POWER_TAP_MS);
    frac = frac < 0 ? 0 : frac > 4096 ? 4096 : frac;
  } else if (pw.card == PC_SLEEP) {
    snprintf(title, sizeof(title), "%s", I("power.sleep"));
    snprintf(hint, sizeof(hint), "%s", I("power.sleep_hint"));
    accent = C_SET;
  } else if (pw.card == PC_OFF) {
    snprintf(title, sizeof(title), "%s", I("power.off"));
    snprintf(hint, sizeof(hint), "%s", I("power.off_hint"));
    accent = C_CAST;
    frac = 4096;
  } else {
    return;
  }
  /* the app overlay keeps only x 40..502, y 574..658 (disp_dev.c app_patch): fit inside */
  tw = t_width(FN_S22B, title, T_TNUM);
  hw = t_width(FN_S22, hint, 0);
  if (hw > xmax - 24 - tx) {
    t_fit(FN_S22, hint, 0, xmax - 24 - tx, fit, sizeof(fit));
    snprintf(hint, sizeof(hint), "%s", fit);
    hw = t_width(FN_S22, hint, 0);
  }
  x1 = tx + (tw > hw ? tw : hw) + 26;
  x1 = x1 < 300 ? 300 : x1 > xmax ? xmax : x1;
  g_rrect(x0 - 3, y0 - 1, x1 + 3, y1 + 4, 39, 0, 0x050609, 130); /* shadow */
  g_rrect(x0, y0, x1, y1, 36, 0, 0x13161E, 242);                 /* the volume mark's glass */
  g_rrect(x0, y0, x1, y1, 36, F(1.2), mix(0x545C6A, accent, 120), 220);
  g_disc(icx * 16, cy * 16, F(22), mix(0x1E2129, accent, 60), 255);
  g_ring(icx * 16, cy * 16, F(22), F(1.2), mix(C_LINE, C_DIM, 90), 160);
  if (frac)
    g_arc(icx * 16, cy * 16, F(22), F(2.6), frac, accent, 255);
  g_icon("power", 110, 22, icx, cy, mix(C_INK, C_WHITE, 60), 255);
  g_text(FN_S22B, tx, y0 + 31, title, C_INK, 255, T_TNUM);
  g_text(FN_S22, tx, y0 + 57, hint, C_DIM, 255, 0);
}

/* ---------------------------------------------------------------- the hardware */
static const char *luxpower(void) { return sys_path(LUXPOWER); }

void power_hw_dark(int grab) {
  const char *argv[] = {luxpower(), "sleep", NULL};
  char out[1024];

  if (pw.waking > 0) { /* a wake still running: let it finish first */
    waitpid(pw.waking, NULL, 0);
    pw.waking = 0;
  }
  if (opt_sim) {
    fprintf(stderr, "luxmenu-sim: would run luxpower sleep\n");
  } else if (access(argv[0], X_OK) || sys_run(argv, out, sizeof(out))) {
    fprintf(stderr, "luxmenu: luxpower sleep failed: %s\n",
            access(argv[0], X_OK) ? "not installed" : out);
    pw.phase = PH_AWAKE; /* stays awake: the screen's owner resumes */
    push(PA_WAKE);
    return;
  } else {
    fprintf(stderr, "luxmenu: asleep\n%s", out);
  }
  pw.dark = 1;
  pw.grabbed = grab;
  if (grab)
    input_grab(1); /* nothing reaches a paused game or the console meanwhile */
}

void power_hw_light(int ungrab) {
  if (pw.grabbed && ungrab)
    input_grab(0);
  pw.grabbed = 0;
  if (!pw.dark)
    return;
  pw.dark = 0;
  if (opt_sim) {
    fprintf(stderr, "luxmenu-sim: would run luxpower wake\n");
    return;
  }
  /* in the background: the screen's owner redraws while the amplifier settles, and the light
   * (companion C6, luxpower's last step) comes on over the new picture */
  pid_t pid = vfork();
  if (pid == 0) {
    execl(luxpower(), "luxpower", "wake", (char *)NULL);
    _exit(127);
  }
  if (pid > 0)
    pw.waking = pid;
  fprintf(stderr, "luxmenu: awake\n");
}

void power_hw_halt(void) {
  const char *argv[] = {luxpower(), "poweroff", NULL}, *plain[] = {"/sbin/poweroff", NULL};

  if (opt_sim) {
    fprintf(stderr, "luxmenu-sim: would run luxpower poweroff\n");
    return;
  }
  fprintf(stderr, "luxmenu: switching off\n");
  sync();
  if (access(argv[0], X_OK) || sys_run(argv, NULL, 0))
    sys_run(plain, NULL, 0);
}

/* ---------------------------------------------------------------- the menu or the console */
void power_menu(int action, int console) {
  struct key_ev ev = {K_POWER, 1, 1, now_ms(), 0, 0, KEY_POWER};

  switch (action) {
  case PA_SINGLE: /* as before: the menu opens Settings > Power, the console got the key */
    if (console) {
#ifndef LUXMENU_SIM
      input_app_forward(&ev);
      ev.value = 0;
      input_app_forward(&ev);
#endif
    } else {
      ui_key(&ev);
      ev.value = 0;
      ui_key(&ev);
    }
    break;
  case PA_SLEEP:
  case PA_OFF:
    lamp_tick(now_ms(), 1); /* a lamp change still to be saved: before PWM0 goes to 0 */
    if (!console)
      ui_power_prepare(action == PA_OFF);
    break;
  case PA_DARK:
    power_hw_dark(console);
    break;
  case PA_WAKE:
    power_hw_light(console);
    if (!console)
      ui_power_wake();
    break;
  case PA_HALT:
    power_hw_halt();
    break;
  }
}
