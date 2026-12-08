/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Timer & Stopwatch (@timer). */

/* ---------------------------------------------------------------- Timer & Stopwatch (@timer)
 * Times in ms of now_ms(); the Timer counts down from HH:MM:SS (5 min to start), the
 * Stopwatch counts up to 9:59:59.9 and keeps the last four laps. */
static struct {
  int mode; /* 0 = Timer, 1 = Stopwatch */
  int focus; /* 0 = Mode tab, 1 = HH, 2 = MM, 3 = SS */
  int hrs, mins, secs;
  int target_ms;
  int rem_ms;
  int sw_ms;
  int running;
  int paused;
  int ringing;
  int ring_count;
  uint32_t last_ms;
  uint32_t ring_t;
  int laps[4];
  int n_laps;
} tmr = {0, 2, 0, 5, 0, 300000, 300000, 0, 0, 0, 0, 0, 0, 0, {0}, 0};

static void timer_sync_target(void) {
  tmr.target_ms = (tmr.hrs * 3600 + tmr.mins * 60 + tmr.secs) * 1000;
  tmr.rem_ms = tmr.target_ms;
}

static void timer_play_alarm(void) {
  if (sys_volume_dry || SI.muted || SI.vol <= 0 || suspended)
    return;
  const char *path = "/usr/share/luxmips/sounds/timer.wav";
  if (access(path, R_OK) != 0)
    path = "/usr/share/luxmips/sounds/ok.wav";
  sys_play(SOUND_EGG, path);
}

static void timer_tick(uint32_t t) {
  if (!tmr.last_ms)
    tmr.last_ms = t;
  uint32_t dt = t - tmr.last_ms;
  if (dt > 5000u)
    dt = 5000u;
  tmr.last_ms = t;

  if (tmr.running) {
    if (tmr.mode == 0) {
      if ((int)dt >= tmr.rem_ms) {
        tmr.rem_ms = 0;
        tmr.running = 0;
        tmr.paused = 0;
        tmr.ringing = 1;
        tmr.ring_count = 0;
        tmr.ring_t = 0;
      } else {
        tmr.rem_ms -= (int)dt;
      }
    } else {
      tmr.sw_ms += (int)dt;
      if (tmr.sw_ms > 35999900)
        tmr.sw_ms = 35999900;
    }
  }
  if (tmr.ringing && tmr.ring_count < 15 &&
      (!tmr.ring_t || t - tmr.ring_t >= 1200u)) {
    tmr.ring_t = t;
    tmr.ring_count++;
    timer_play_alarm();
  }
}

static void timer_key(int k, int press) {
  uint32_t t = now_ms();
  timer_tick(t);
  if (tmr.ringing && press) {
    tmr.ringing = 0;
    timer_sync_target();
    ui_sfx(SFX_BACK);
    return;
  }
  if (!press && k != K_UP && k != K_DOWN)
    return;

  if (tmr.mode == 1) {
    /* Stopwatch mode */
    if ((k == K_LEFT || k == K_RIGHT) && !tmr.running) {
      tmr.mode = 0;
      tmr.focus = 2;
      ui_sfx(SFX_NAV);
    } else if (k == K_OK && press) {
      tmr.running = !tmr.running;
      tmr.last_ms = t;
      ui_sfx(SFX_OK);
    } else if (k == K_PLAY && press) {
      if (tmr.running) {
        if (tmr.n_laps < 4) {
          tmr.laps[tmr.n_laps++] = tmr.sw_ms;
        } else {
          memmove(tmr.laps, tmr.laps + 1, 3 * sizeof(int));
          tmr.laps[3] = tmr.sw_ms;
        }
        ui_sfx(SFX_OK);
      } else {
        tmr.sw_ms = 0;
        tmr.n_laps = 0;
        ui_sfx(SFX_BACK);
      }
    }
    return;
  }

  /* Timer mode */
  if (!tmr.running && !tmr.paused) {
    if (k == K_LEFT || k == K_RIGHT) {
      tmr.focus = (tmr.focus + 4 + (k == K_RIGHT ? 1 : -1)) % 4;
      ui_sfx(SFX_NAV);
    } else if (k == K_UP || k == K_DOWN) {
      int d = (k == K_UP) ? 1 : -1;
      if (tmr.focus == 0) {
        tmr.mode = 1;
        ui_sfx(SFX_NAV);
      } else if (tmr.focus == 1) {
        tmr.hrs = (tmr.hrs + 24 + d) % 24;
        timer_sync_target();
        ui_sfx(SFX_NAV);
      } else if (tmr.focus == 2) {
        tmr.mins = (tmr.mins + 60 + d) % 60;
        timer_sync_target();
        ui_sfx(SFX_NAV);
      } else if (tmr.focus == 3) {
        tmr.secs = (tmr.secs + 60 + d) % 60;
        timer_sync_target();
        ui_sfx(SFX_NAV);
      }
    } else if (k == K_OK && press) {
      if (tmr.focus == 0) {
        tmr.mode = 1;
        ui_sfx(SFX_OK);
      } else {
        timer_sync_target();
        if (tmr.target_ms > 0) {
          tmr.running = 1;
          tmr.paused = 0;
          tmr.last_ms = t;
          ui_sfx(SFX_OK);
        } else {
          ui_sfx(SFX_BUMP);
        }
      }
    } else if (k == K_PLAY && press) {
      tmr.hrs = 0;
      tmr.mins = 5;
      tmr.secs = 0;
      timer_sync_target();
      ui_sfx(SFX_BACK);
    }
  } else {
    /* Timer running or paused */
    if (k == K_OK && press) {
      tmr.running = !tmr.running;
      tmr.paused = !tmr.running;
      tmr.last_ms = t;
      ui_sfx(SFX_OK);
    } else if (k == K_PLAY && press) {
      tmr.running = 0;
      tmr.paused = 0;
      timer_sync_target();
      ui_sfx(SFX_BACK);
    }
  }
}

/* the screen's header and the Timer / Stopwatch tabs; the two tabs share one width (164 px
 * unless a translation needs more) and stay centred on the screen */
static void timer_tabs(void) {
  lens_main(82, 74, 15, 255, 1);
  g_text(FN_R28B, 114, 84, I("timer.title"), C_INK, 255, 0);
  status_line(1);

  const char *m0 = I("timer.timer");
  const char *m1 = I("timer.stopwatch");
  int tw0 = t_width(FN_S22, m0, 0), tw1 = t_width(FN_S22, m1, 0);
  int w = (tw0 > tw1 ? tw0 : tw1) + 28;
  if (w < 164)
    w = 164;
  int x0 = 640 - (2 * w + 12) / 2, x1 = x0 + w + 12;
  int tab_foc = (tmr.mode == 0 && !tmr.running && !tmr.paused && tmr.focus == 0);
  if (tab_foc)
    g_rect(x0 - 4, 138, x1 + w + 4, 188, C_BEAM, 180);
  g_rect(x0, 142, x0 + w, 184, tmr.mode == 0 ? C_LUX : 0x1A1612,
         tmr.mode == 0 ? 235 : 220);
  g_text(FN_S22, x0 + w / 2, 171, m0, tmr.mode == 0 ? 0x140F0A : C_DIM, 255, T_MID);
  g_rect(x1, 142, x1 + w, 184, tmr.mode == 1 ? C_LUX : 0x1A1612,
         tmr.mode == 1 ? 235 : 220);
  g_text(FN_S22, x1 + w / 2, 171, m1, tmr.mode == 1 ? 0x140F0A : C_DIM, 255, T_MID);
}

/* the Timer is being set (not started, not ringing) */
static int timer_setting(void) {
  return tmr.mode == 0 && !tmr.running && !tmr.paused && !tmr.ringing;
}

/* a small chevron pointing up (dir < 0) or down (dir > 0) with its tip at (cx, tip_y); the
 * fonts have no arrow glyphs */
static void timer_chevron(int cx, int tip_y, int dir) {
  int pts[6] = {(cx - 9) * 16, (tip_y - dir * 8) * 16, cx * 16, tip_y * 16, (cx + 9) * 16,
                (tip_y - dir * 8) * 16}; /* 1/16 px, integer: F() would pull in float code */
  g_line(pts, 3, F(2.4), C_LUX, 240, 1);
}

/* Google Pixel style HH : MM : SS picker */
static void timer_picker(void) {
  static const int cols_x[3] = {330, 560, 790};
  const int vals[3] = {tmr.hrs, tmr.mins, tmr.secs};
  const char *lbls[3] = {I("timer.hrs"), I("timer.min"), I("timer.sec")};
  char buf[32];

  for (int i = 0; i < 3; i++) {
    int x0 = cols_x[i], y0 = 266, w = 160, h = 152;
    int active = (tmr.focus == i + 1);
    g_rect(x0, y0, x0 + w, y0 + h, active ? 0x241D14 : 0x14110E, 240);
    if (active) {
      g_rect(x0, y0, x0 + w, y0 + 3, C_LUX, 255);
      g_rect(x0, y0 + h - 3, x0 + w, y0 + h, C_LUX, 255);
      timer_chevron(x0 + w / 2, y0 - 26, -1);
      timer_chevron(x0 + w / 2, y0 + h + 22, 1);
    }
    snprintf(buf, sizeof(buf), "%02d", vals[i]);
    g_text(FN_C92, x0 + w / 2, y0 + 102, buf, active ? C_LUX : C_INK, 245,
           T_MID | T_TNUM | T_INK);
    g_text(FN_S22, x0 + w / 2, y0 + 138, lbls[i], active ? C_BEAM : C_MUTE,
           255, T_MID);
    if (i < 2)
      g_text(FN_C92, x0 + w + 35, y0 + 98, ":", C_MUTE, 200, T_MID | T_TNUM);
  }
  g_text(FN_L24, 640, 514, I("timer.tip"), C_DIM, 255, T_MID);
}

/* the countdown, running, paused or ringing (blinking, t: now_ms()); the bar
 * shrinks with the time left */
static void timer_countdown(uint32_t t) {
  int total_s = tmr.rem_ms > 0 ? (tmr.rem_ms + 999) / 1000 : 0;
  int hh = total_s / 3600, mm = (total_s % 3600) / 60, ss = total_s % 60;
  uint32_t tcol = tmr.ringing ? (((t / 280u) & 1u) ? C_LUX : C_WARN)
                              : (tmr.running ? C_INK : C_LUX);
  char buf[32];

  if (hh > 0) {
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh, mm, ss);
    g_text(FN_C92, 640, 366, buf, tcol, 245, T_MID | T_TNUM | T_INK);
  } else {
    snprintf(buf, sizeof(buf), "%02d:%02d", mm, ss);
    g_text(FN_C196, 640, 396, buf, tcol, 245, T_MID | T_TNUM | T_INK);
  }
  int bx0 = 320, bx1 = 960, by = 452;
  g_rect(bx0, by, bx1, by + 8, C_LINE, 200);
  if (tmr.target_ms > 0) {
    int fill = (int)((int64_t)(bx1 - bx0) * tmr.rem_ms / tmr.target_ms);
    if (fill > 0)
      g_rect(bx0, by, bx0 + fill, by + 8, tmr.ringing ? C_WARN : C_BEAM, 245);
  }
  if (tmr.ringing) {
    g_text(FN_R28B, 640, 516, I("timer.done"), C_LUX, 255, T_MID);
  } else {
    g_text(FN_L24, 640, 514,
           tmr.running ? I("timer.counting") : I("timer.paused"),
           C_DIM, 255, T_MID);
  }
}

/* the Stopwatch: mm:ss, tenths, and the last four laps */
static void stopwatch_face(void) {
  int ms = tmr.sw_ms;
  int total_s = ms / 1000;
  int mm = total_s / 60, ss = total_s % 60;
  char buf[32], sub[48];

  snprintf(buf, sizeof(buf), "%02d:%02d", mm, ss);
  g_text(FN_C196, 610, 396, buf, tmr.running ? C_INK : C_LUX, 245,
         T_MID | T_TNUM | T_INK);
  snprintf(sub, sizeof(sub), ".%d", (ms / 100) % 10);
  g_text(FN_C92, 895, 396, sub, C_BEAM, 220, T_TNUM | T_INK);
  for (int i = 0; i < tmr.n_laps; i++) {
    int lms = tmr.laps[i];
    snprintf(sub, sizeof(sub), "#%d  %02d:%02d.%d", i + 1, lms / 60000,
             (lms / 1000) % 60, (lms / 100) % 10);
    g_text(FN_S22, 640, 466 + i * 32, sub,
           i == tmr.n_laps - 1 ? C_INK : C_DIM, 255, T_MID | T_TNUM);
  }
}

static void timer_hints(void) {
  const char *hl[8];

  if (timer_setting()) {
    hl[0] = "LR";
    hl[1] = I("hint.field");
    hl[2] = "UD";
    hl[3] = I("hint.set_time");
    hl[4] = "OK";
    hl[5] = I("hint.start");
    hl[6] = "BACK";
    hl[7] = I("common.back");
  } else if (tmr.mode == 0) {
    hl[0] = "OK";
    hl[1] = tmr.ringing ? I("hint.stop")
                        : (tmr.running ? I("hint.pause") : I("hint.continue"));
    hl[2] = "PLAY";
    hl[3] = I("hint.reset");
    hl[4] = "BACK";
    hl[5] = I("common.back");
    hints(hl, 3);
    return;
  } else {
    hl[0] = "OK";
    hl[1] = tmr.running ? I("hint.pause") : I("hint.start");
    hl[2] = "PLAY";
    hl[3] = tmr.running ? I("hint.lap") : I("hint.reset");
    hl[4] = "LR";
    hl[5] = I("hint.mode");
    hl[6] = "BACK";
    hl[7] = I("common.back");
  }
  hints(hl, 4);
}

static void scene_timer(void) {
  uint32_t t = now_ms();
  timer_tick(t);

  timer_tabs();
  if (timer_setting())
    timer_picker();
  else if (tmr.mode == 0)
    timer_countdown(t);
  else
    stopwatch_face();
  timer_hints();
}
