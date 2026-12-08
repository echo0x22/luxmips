/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * timers and polling between frames: ui_tick(), tick(). */

static int last_wait = 1000; /* deadline for input and foreground animation */

/* An HDMI cable plugged in while the menu is in front opens HDMI, as a TV does. "plugged" is the
 * cable's +5V sense, live; "stream" is the driver's capture permission (a module parameter, not a
 * signal), and a source that only switches its output off and on keeps +5V up, so it is not seen.
 * Only the change counts: a cable already in when the menu starts, or still in after leaving HDMI
 * with BACK, does not pull the menu back.
 * Apps own the screen while they run (the menu is suspended): a game or a cast is never cut. The
 * HDMI page watches the input itself (hdmi_auto_watch). Once a second: one small sysfs read. */
static void hdmi_plug_watch(void) {
  static int was = -1; /* -1: no reading yet to compare with */
  static uint32_t polled;
  uint32_t t = now_ms();
  struct hdmi_status s;

  if (screen == S_HDMI || suspended || app_settings.active) {
    was = -1;
    return;
  }
  if (polled && t - polled < 1000)
    return;
  polled = t;
  int now = hdmi_read_status(sys_path(HDMI_STATUS), &s) == 0 && s.plugged == 1 && s.stream;
  if (was == 0 && now && !tr.on && !qp_open && !source_drawer && !editing && !fr_pending &&
      !power_dark() && screen != S_INTRO && screen != S_FIRSTRUN && screen != S_TESTPAT &&
      !access(sys_path("/usr/local/bin/luxhdmi"), X_OK)) {
    return_receiver = NULL;
    was = now; /* the viewer may start and end within this tick: this source is not new any more */
    go(S_HDMI); /* sets hdmi_auto_watch: the viewer starts at once */
    return;
  }
  was = now;
}
int ui_can_prefetch(void) {
  return last_wait >= 200 && !suspended && !app_settings.active;
}
static int tick(void);

int ui_tick(void) {
  if (sys_collect_boot())
    crisp_due = 1;
  if (hdmi_reply >= 0)
    hdmi_poll_reply();
  if (hdmi_child > 0) {
    pid_t waited = waitpid(hdmi_child, NULL, WNOHANG);
    if (waited == hdmi_child || (waited < 0 && errno == ECHILD))
      hdmi_child = 0;
  }
  if (cast_bg_pid > 0 && (!cast_bg_poll_t || now_ms() - cast_bg_poll_t >= 150)) {
    cast_bg_poll_t = now_ms();
    cast_bg_poll();
  }
  pair_collect();
  hdmi_plug_watch();
  if (screen == S_HDMI && (!hdmi_checked || now_ms() - hdmi_checked >= 500)) {
    hdmi_refresh();
    crisp_due = 1;
  }
  if (screen == S_HDMI && hdmi_auto_watch && hdmi_ready && hdmi.plugged &&
      hdmi.stream && !qp_open && !source_drawer && !suspended && !tr.on)
    hdmi_open();
  int picture_wait = picture_tick(now_ms(), 0);
  int geometry_wait = geometry_tick(now_ms(), 0);
  int lamp_wait = lamp_tick(now_ms(), 0);
  int tone_wait = tone_tick(now_ms(), 0);
  if (picture_wait < 0 || geometry_wait < 0 || lamp_wait < 0 || tone_wait < 0)
    say(I("common.save_failed"), C_MUTE, 2500);
  int wait = tick();
  if (cast_bg_pid > 0 && wait > 150)
    wait = 150;
  if (screen == S_CAST && cast_view_t0) {
    if ((int)(now_ms() - cast_view_t0) < 180) {
      crisp_due = 1;
      if (wait > FRAME_MS)
        wait = FRAME_MS;
    } else {
      cast_view_t0 = 0;
      crisp_due = 1;
    }
  }
  if ((SI.boot.state == BOOT_READING || pair_child > 0) && wait > 100)
    wait = 100;
  if (lamp_wait > 0 && lamp_wait < wait)
    wait = lamp_wait;
  if (geometry_wait > 0 && geometry_wait < wait)
    wait = geometry_wait;
  if (tone_wait > 0 && tone_wait < wait)
    wait = tone_wait;
  { /* POWER: the countdown's frames and the key timers (power.c) */
    static int had_card;
    int card = power_card(), power_ms = power_wait();

    if (card || had_card)
      crisp_due = 1;
    had_card = card;
    if (power_ms < wait)
      wait = power_ms;
  }
  last_wait = picture_wait > 0 && picture_wait < wait ? picture_wait : wait;
  int drift = !suspended && !app_settings.active ? soft_drift_due() : -1;
  return drift >= 0 && drift < last_wait ? drift : last_wait;
}

/* background work between frames: the slideshow, Wi-Fi scan results, the
 * pairing link, the editor's revealed letter, Luanti's jobs */
static int tick_background(uint32_t t, int wait) {
  wait = fe_tick(t, wait);
  int wifi_changed = wifi_collect();
  if (wifi_changed) {
    if (wifi_changed == 2)
      sys_poll_fast(1);
    wifi_clamp_scroll();
    crisp_due = 1;
  }
  if (wifi_busy) {
    if (wait > 120)
      wait = 120;
    if (screen == S_SETTINGS && set_cat == C_WIFI)
      crisp_due = 1;
  }
  { /* the pairing link: when the details open, then about once a second */
    static int shown;
    int now = pair_view();

    if (now && (!shown || !pair_checked || t - pair_checked >= 1000))
      pair_refresh();
    shown = now;
    if (now && wait > 1000)
      wait = 1000;
  }
  if (editing) {
    int remaining = kb_reveal_wait(&editor, t);
    if (!remaining)
      crisp_due = 1;
    if (remaining > 0 && remaining < wait)
      wait = remaining;
  }
  { /* luanti: job progress, done files, the 2 s hold */
    int redraw = 0, lw = luanti_tick(t, &redraw);
    if (redraw)
      crisp_due = 1;
    if (lw >= 0 && lw < wait)
      wait = lw;
  }
  return wait;
}

static void tick_status(uint32_t t) {
  static uint32_t fast_t, slow_t;

  /* status: every 2 s (the clock, the network), the slow facts every 30 s, 10 s
   * where shown live (About, Wi-Fi), deferred while any transition or focus
   * animation is in flight. */
  if (t - fast_t >= 2000 && screen != S_INTRO &&
      !tr.on) { /* Boot intro suppresses the status bar. */
    sys_poll_fast(last_wait > FRAME_MS);
    fast_t = t;
    crisp_due = 1;
  }
  if (screen == S_HOME && t - med_scan_t >= 60000)
    rescan_media();
  if (!tr.on && !tweening && !soft_fading() &&
      t - slow_t >=
          (screen == S_SETTINGS && (set_cat == C_ABOUT || set_cat == C_WIFI)
               ? 10000u
               : 30000u)) {
    sys_poll_slow();
    slow_t = t;
    crisp_due = 1;
  }
}

/* holds and delays that end in an action: the lens opening, BACK held 1 s,
 * OK held 2 s */
static int tick_holds(uint32_t t, int wait) {
  if (open_to >= 0) { /* the lens answered: now open it */
    if (t - open_t >= 90) {
      static const int dest[5] = {S_CAST, S_HDMI, S_MEDIA, S_APPS, S_SETTINGS};
      int d = open_to;

      open_to = -1;
      if (d == 4) {
        set_in = 0;
      }
      go(dest[d]);
    } else {
      wait = FRAME_MS;
    }
  }
  if (back_on && !back_fired) {
    if (t - back_t >= 1000) {
      back_fired = 1;
      qp_open = 0;
      if (screen != S_HOME)
        go_home();
    } else {
      wait = FRAME_MS;
    }
  }
  if (ok_on) {
    if (!hold_row() || set_row != ok_row) {
      ok_on = 0; /* the focus left the row (another key, the pointer) while OK
                    was held: it confirms nothing */
    } else if (t - ok_t >= 2000) {
      ok_on = 0;
      ok_hold_done();
    } else {
      wait = FRAME_MS;
    }
  }
  return wait;
}

/* Home: the label swing, the pulse, the breathing */
static int tick_home(uint32_t t, int wait) {
  if (screen == S_HOME) {
    if (t - swing_t0 < LABEL_MS + 20 || (nudge_dir && t - nudge_t0 < 160))
      wait = FRAME_MS;
    if (pulse_t0 && t >= pulse_t0 + PULSE_MS)
      pulse_t0 = t + PULSE_EVERY - PULSE_MS;
    if (pulse_t0 && t >= pulse_t0 && t < pulse_t0 + PULSE_MS) {
      wait = FRAME_MS;
    } else { /* breathing: wake when its brightness may have moved */
      static int last_br = -1;
      int br = breath(t);

      if (pulse_t0 && (int32_t)(pulse_t0 - t) < wait)
        wait = (int)(pulse_t0 - t);
      if (BREATH_STEP && breath(t + BREATH_STEP) != br && wait > BREATH_STEP)
        wait = BREATH_STEP;
      if (br != last_br) {
        last_br = br;
        crisp_due = 1;
      }
    }
  }
  return wait;
}

/* the screen in front: its animations and live data */
static int tick_screen(uint32_t t, int wait) {
  if (screen == S_SETTINGS && about_egg_on())
    wait = FRAME_MS;
  if (screen == S_TESTPAT && panel_step >= 0) {
    uint32_t elapsed = t - panel_start;
    int step = elapsed / 1000;
    if ((unsigned)step >= sizeof(panel_colours) / sizeof(panel_colours[0]))
      step = -1;
    if (step != panel_step) {
      panel_step = step;
      crisp_due = 1;
    }
    if (step >= 0 && wait > (int)(1000 - elapsed % 1000))
      wait = (int)(1000 - elapsed % 1000);
  }
  if (screen == S_INTRO) {
    int dur = intro_full ? INTRO_FULL_MS : INTRO_MS;
    wait = FRAME_MS;
    crisp_due = 1;
    if (intro_t0 && (int)(t - intro_t0) >= dur)
      after_intro();
  }
  wait = tick_home(t, wait);
  if (!tr.on && (screen == S_HOME || screen == S_AMBIENT) &&
      (!SI.clock_ok || clk_diff.settling == 1)) {
    int step = clk_diff.settling == 1 ? 65 : 80;
    if (wait > step)
      wait = step;
    crisp_due = 1;
  }
  if (tmr.running || tmr.ringing) {
    timer_tick(t);
    if (screen == S_TIMER) {
      int step = tmr.mode == 1 ? 100 : (tmr.ringing ? 250 : 250);
      if (wait > step)
        wait = step;
      crisp_due = 1;
    } else if (wait > 500) {
      wait = 500;
    }
  }
  if (screen == S_SYSMON) {
    if (!smon.poll_t || t - smon.poll_t >= 1000u) {
      sysmon_poll(t);
      crisp_due = 1;
    }
    if (wait > 1000)
      wait = 1000;
  }
  /* waiting_left() draws its run of light on Cast with or without the QR, so
   * both need the frames (without them it froze half way); and only ever
   * sooner: the deadlines above (the BACK hold bar, the 2 s status poll) stay
   */
  if ((screen == S_CAST && !cast_bg_playing) || screen == S_HDMI ||
      screen == S_YOUTUBE) {
    uint32_t u = (t - t_start) % WAIT_EVERY;
    int w = u < WAIT_MS ? FRAME_MS : (int)(WAIT_EVERY - u);

    if (w < wait)
      wait = w;
  }
  if (screen == S_YOUTUBE) {
    if (!yt.ui_t || t - yt.ui_t >= 8000u)
      yt_ui_touch();
    if (!yt.poll_t || t - yt.poll_t >= 1000u) {
      yt_poll();
      crisp_due = 1;
    }
    if (wait > 1000)
      wait = 1000;
  }
  if (screen == S_HDMI && wait > 500)
    wait = 500;
  return wait;
}

/* Ambient: coming back from it, its walking clock, going to it when idle */
static int tick_ambient(uint32_t t, int wait) {
  if (!tr.on && after_ambient >= 0) {
    int dest = after_ambient;
    after_ambient = -1;
    go(dest);
  }
  if (screen == S_AMBIENT &&
      t - amb_t >= 60000) { /* static-image protection: the clock walks */
    amb_prev = amb_pos;
    amb_pos = (amb_pos + 1) % 12;
    amb_t = t;
  }
  if (screen == S_AMBIENT && amb_prev != amb_pos && t - amb_t < AMB_GLIDE + 20)
    wait = FRAME_MS;
  /* Leaving an explicitly opened receiver would withdraw it from the phone picker. */
  if (!app_settings.active && screen != S_AMBIENT && screen != S_TESTPAT &&
      screen != S_FIRSTRUN && screen != S_YOUTUBE && !qp_open &&
      !source_drawer && !photo.pixels && !(screen == S_CAST && cast_view) &&
      opt_idle_ms > 0 && (int32_t)(t - last_input) >= opt_idle_ms)
    ambient_now();
  return wait;
}

/* drawn over every screen: the volume mark and notices, the pointer, the laser
 * dot */
static int tick_overlays(uint32_t t, int wait) {
  {
    uint32_t d[2] = {vol_until, notice_until}, s0[2] = {vol_t0, notice_t0};
    int i;

    for (i = 0; i < 2; i++) {
      int32_t left = (int32_t)(d[i] - t);

      if (left > -OV_OUT && (t - s0[i] < OV_IN || left <= 0))
        wait = FRAME_MS; /* the volume mark or a notice fading in or out */
      else if (left > 0 && left < wait)
        wait = (int)left;
      if (left <= -OV_OUT && (int32_t)(d[i] + OV_OUT - crisp_t) > 0)
        crisp_due = 1; /* it just went */
    }
  }
  if (ptr_vis) { /* the pointer: fading, or waiting to fade */
    int a = ptr_alpha();

    if (!ptr_out_t && t - ptr_t >= PTR_IDLE)
      pointer_hide();
    if (ptr_out_t && a <= 0) {
      ptr_vis = 0;
      crisp_due = 1;
    } else if (ptr_out_t || t - ptr_in_t < 140) {
      wait = FRAME_MS;
    } else if ((int)(ptr_t + PTR_IDLE - t) < wait) {
      wait = (int)(ptr_t + PTR_IDLE - t) + 1;
    }
  }
  if (lz_vis) { /* the laser dot: fading, or waiting for its next line */
    if (!lz_out_t && t - lz_t >= LZ_LOST - LZ_OUT)
      lz_out_t = lz_t + LZ_LOST - LZ_OUT; /* the phone fell silent: gone at LZ_LOST */
    if (lz_out_t && laser_alpha() <= 0) {
      lz_vis = 0;
      crisp_due = 1;
    } else if (lz_out_t || t - lz_in_t < LZ_IN + 20) {
      wait = FRAME_MS;
    } else if ((int)(lz_t + LZ_LOST - LZ_OUT - t) < wait) {
      wait = (int)(lz_t + LZ_LOST - LZ_OUT - t) + 1;
    }
  }
  return wait;
}

/* while anything moves: a frame per refresh, crisp redraws, the drift held */
static int tick_motion(uint32_t t, int wait) {
  if (!app_settings.active &&
      (soft_fading() || trans || tr.on || after_ambient >= 0 || tweening))
    wait = FRAME_MS;
  {
    static int was_anim;
    int anim = wait <= FRAME_MS;

    if (anim || was_anim)
      crisp_due = 1;
    was_anim = anim;
    /* Settings drift runs at 320x180 (~2.1 ms) so it keeps moving during focus
     * tweens; full-res Home/Apps drift pauses briefly during OSD ray/rail
     * animations. */
    int hold_full =
        screen != S_SETTINGS && (tweening || (screen == S_HOME && swing_t0 &&
                                              t - swing_t0 < LABEL_MS + 20));
    soft_drift_hold(tr.on || trans || screen == S_INTRO || soft_fading() ||
                    hold_full);
  }
  return wait;
}

/* Between frames: what is due now, and how long until something is due again
 * (ms, at least 1). */
static int tick(void) {
  uint32_t t = now_ms();
  int wait = tick_background(t, 2000);

  tick_status(t);
  if (suspended)
    return 500;
  wait = tick_holds(t, wait);
  if (bloom_app) {
    if (t - bloom_t0 >= BLOOM_MS) {
      const struct app *a = bloom_app;

      bloom_app = NULL;
      run_app(a);
      return 1;
    }
    wait = FRAME_MS;
  }
  wait = tick_screen(t, wait);
  wait = tick_ambient(t, wait);
  wait = tick_overlays(t, wait);
  wait = tick_motion(t, wait);
  return wait < 1 ? 1 : wait;
}
