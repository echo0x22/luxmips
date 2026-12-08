/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * helpers every screen uses: captions, lenses, tweens, header and key hints, sounds, the
 * volume HUD, notices, overlays, sliders and choices. */

/* ---------------------------------------------------------------- shared
 * furniture */
static void caps(int x, int y, const char *s, uint32_t c, int flags) {
  g_text(FN_CAPS, x, y, s, c, 255, T_CAPS | flags);
}

/* the mark: crisp rings and core (the glow is in the soft picture); geometry in
 * 1/16 px */
static void lens16(int cx, int cy, int R, int ring_a, int core_a) {
  int w = 3 * R / 74, iw = 11 * R / 740, cr = 6 * R / 74;

  g_ring(cx, cy, R, w > 32 ? w : 32, C_LUX, ring_a);
  g_ring(cx, cy, R * 6 / 10, iw > 16 ? iw : 16, C_LUX, ring_a * 107 / 255);
  if (core_a > 0)
    g_disc(cx, cy, cr > F(2.6) ? cr : F(2.6), C_CORE, core_a);
}

static void lens(int cx, int cy, int R, int ring_a, int core) {
  lens16(cx * 16, cy * 16, R * 16, ring_a, core ? ring_a : 0);
}

/* a screen's own lens (and beam), unless a transition is flying it */
static void lens_main(int cx, int cy, int R, int ring_a, int core) {
  if (!tr.on)
    lens(cx, cy, R, ring_a, core);
}

/* A value that glides to its target (ease-out) instead of jumping: the focus
 * light slides between rows. Evaluated in microseconds against the vsync edge
 * for uniform 60+ Hz steps. */
#define TWEEN_MS 130
#define TWEEN_US (TWEEN_MS * 1000u)
struct tween {
  int from, to, init;
  uint32_t t0_us;
};
static int tweening;

static int tween_now(const struct tween *w) {
  int32_t el = (int32_t)(frame_us() - w->t0_us);
  uint32_t e = el > 0 ? (uint32_t)el : 0;
  int k;

  if (e >= TWEEN_US)
    return w->to;
  k = (int)((uint64_t)e * 4096u / TWEEN_US);
  return w->from +
         (int)(((int64_t)(w->to - w->from) * ease_out3_4096(k) + 2048) >> 12);
}

static int tween(struct tween *w, int target) {
  if (!w->init || tr.on) {
    w->init = 1;
    w->from = w->to = target;
    w->t0_us = 0;
    return target;
  }
  /* Once arrived it stays there and is not timed any more: frame_us() wraps
   * every 71 minutes, and from half of that after t0 the elapsed time reads as
   * negative (the value jumped back to `from`, and a screen at rest was
   * animated at 60 Hz for half an hour). */
  if (w->from != w->to) {
    int32_t el = (int32_t)(frame_us() - w->t0_us);

    if (el < 0 || el >= (int32_t)TWEEN_US)
      w->from = w->to;
  }
  if (target != w->to) {
    w->from = tween_now(w);
    w->to = target;
    w->t0_us = frame_us();
  }
  if (w->from == w->to)
    return w->to;
  tweening = 1;
  return tween_now(w);
}

/* 0..256 into the arriving half of a transition (256 when none runs) */
static int tr_in(int delay, int dur) {
  int t;

  if (!tr.on)
    return 256;
  t = page_phase_us() - (TR_OUT + delay) * 1000;
  t = t < 0 ? 0 : t > dur * 1000 ? dur * 1000 : t;
  t = (int)((int64_t)t * 256 / (dur * 1000));
  return t * t * (768 - 2 * t) >> 16;
}

static const char *mdns_name(void) { return "luxmips.local"; }

static void clk_diff_tick(uint32_t t);
static void draw_clock_diffused(int fn, int x, int y, int base_alpha,
                                int right_align, uint32_t t);
static int clk_diff_settled(void);

static void status_line(int clock) {
  int x = 1216;

  if (clock && SI.clock_ok)
    x -= g_text(FN_R28B, x, 84, SI.clock, C_INK, 255, T_RIGHT | T_TNUM) + 26;
  if (SI.have_ip)
    x -= g_text(FN_S22, x, 84, mdns_name(), C_DIM, 255, T_RIGHT) + 14;
  if (SI.have_wifi)
    x -= g_text(FN_S22, x, 84, SI.ssid, C_DIM, 255, T_RIGHT) + 20;
  else
    x -= g_text(FN_S22, x, 84, SI.have_ip ? I("common.wired") : I("common.not_connected"),
                C_MUTE, 255, T_RIGHT) +
         20;
  g_icon("wifi", 95, 20, x, 73, SI.have_wifi ? C_DIM : C_MUTE, 255);
}

static void header(const char *title, uint32_t accent, const char *sub) {
  int x;

  int g = tr.on && !tr.ambient && screen == tr.from
              ? 256 - clamp(page_phase() * 256 / TR_OUT, 0, 256)
              : tr_in(90, 150);

  lens_main(82, 74, 15, 255, 1);
  x = 116 + g_text(FN_T36B, 116, 86, title, C_INK, 255, 0);
  if (sub && *sub)
    g_text(FN_L24, x + 16, 86, sub, C_DIM, 255, 0);
  gfx_exempt(1); /* the accent line grows out of the lens */
  if (g > 0)
    g_line2(F(116), F(104), F(116) + F(32) * g / 256, F(104), F(3), accent, 242,
            0);
  gfx_exempt(0);
  status_line(1);
}

static void hints(const char *const *it, int n) { g_hints(it, n, 64, 678); }

/* a dark backed box at the bottom right (notices, volume, leave bar share it)
 */
static void corner_box(int x0) {
  g_rrect(x0, 642, 1216, 686, 12, 0, 0x08090A, 219);
  g_rrect(x0, 642, 1216, 686, 12, F(1.5), mix(C_LINE, C_DIM, 77), 255);
}

static void leave_bar(int frac256, const char *label) {
  int lw = t_width(FN_S22B, label, 0),
      kw =
          sprite_get("key-BACK") ? (sprite_get("key-BACK")->adv + 32) >> 6 : 60;
  int x = 1216 - 16 - lw - 16 - 12 - 140 - 12 - kw, t0, t1, pts[4];

  corner_box(x - 16);
  x += g_key("BACK", x, 672) + 12;
  t0 = x;
  t1 = x + 140;
  g_line2(t0 * 16, F(665), t1 * 16, F(665), F(2), mix(C_LINE, C_DIM, 90), 255,
          0);
  pts[0] = t0 * 16;
  pts[1] = F(665);
  pts[2] = (t0 + 140 * frac256 / 256) * 16;
  pts[3] = F(665);
  if (frac256 > 0)
    g_lightpath(pts, 2, 255);
  g_ring((t1 + 6) * 16, F(665), F(6), F(1.8), frac256 >= 256 ? C_BEAM : C_DIM,
         255);
  g_text(FN_S22B, t1 + 24, 672, label, C_INK, 255, 0);
}

enum { SFX_NONE, SFX_NAV, SFX_OK, SFX_BACK, SFX_BUMP, SFX_VOL };
static int menu_clicks = 1;
static int editing;
static int sfx_played;
static uint32_t vol_sfx_t;

static void ui_sfx(int sfx) {
  static const char *const files[] = {
      NULL,
      "/usr/share/luxmips/sounds/nav.wav",
      "/usr/share/luxmips/sounds/ok.wav",
      "/usr/share/luxmips/sounds/back.wav",
      "/usr/share/luxmips/sounds/bump.wav",
      "/usr/share/luxmips/sounds/vol.wav",
  };
  if (sfx <= SFX_NONE || sfx > SFX_VOL || sys_volume_dry || SI.muted ||
      SI.vol <= 0 || suspended || fe_aud_open)
    return;
  if (sfx != SFX_VOL && (!menu_clicks || editing))
    return;
  if (sfx == SFX_VOL) {
    uint32_t t = now_ms();
    if (vol_sfx_t && t - vol_sfx_t < 95)
      return;
    vol_sfx_t = t;
  }
  sfx_played = sfx;
  const char *path = files[sfx];
  if (access(path, R_OK) != 0)
    path = "/usr/share/luxmips/tick.wav";
  sys_play(SOUND_CLICK, path);
}

static struct tween vol_tw;
static int vol_slide_dy;

static void vol_hud_draw(int dy, int snap) {
  const int x0 = 48, y0 = 582 + dy, x1 = 492, y1 = 648 + dy;
  const int cy = (y0 + y1) / 2;
  const int icx = x0 + 35;
  const int tx0 = x0 + 74, tx1 = x1 - 80;
  const int target = SI.muted ? 0 : SI.vol * 256;
  int cur;
  if (snap) {
    vol_tw.init = 1;
    vol_tw.from = vol_tw.to = target;
    vol_tw.t0_us = 0;
    cur = target;
  } else {
    cur = tween(&vol_tw, target);
  }
  const int span = tx1 - tx0;
  const int fw = clamp((cur * span + 3840) / (30 * 256), 0, span);
  const int boosted = !SI.muted && SI.vol > 25;
  const int warm_t = clamp(cur / 30, 0, 256);
  char value[16];

  /* Soft elevation shadow */
  g_rrect(x0 - 3, y0 - 1, x1 + 3, y1 + 4, 35, 0, 0x050609, 130);

  /* macOS Frosted Dark Glass stadium capsule */
  g_rrect(x0, y0, x1, y1, 33, 0, 0x13161E, 242);
  g_rrect(x0, y0, x1, y1, 33, F(1.2),
          SI.muted
              ? 0x4C5361
              : mix(0x545C6A, boosted ? C_CAST : C_LUX,
                    64 + SI.vol * 44 / 30),
          220);

  /* Expressive speaker icon pill (uses baked ("sound", 110, 22) glyph) */
  {
    uint32_t pill = SI.muted || !SI.vol
                        ? 0x252933
                        : mix(0x322619, boosted ? C_CAST : C_AMBER,
                              52 + SI.vol * 92 / 30);
    g_disc(icx * 16, cy * 16, F(22), pill, 255);
    g_ring(icx * 16, cy * 16, F(22), F(1.2),
           SI.muted ? 0x4E5564 : mix(C_LUX, C_WHITE, 50),
           SI.muted ? 150 : 128);
    g_icon("sound", 110, 22, icx, cy,
           SI.muted ? C_MUTE : mix(C_INK, C_WHITE, 60), 255);
    if (SI.muted) {
      g_line2((icx - 11) * 16, (cy + 11) * 16, (icx + 11) * 16, (cy - 11) * 16,
              F(4.0), 0x252933, 255, 1);
      g_line2((icx - 10) * 16, (cy + 10) * 16, (icx + 10) * 16, (cy - 10) * 16,
              F(2.2), C_CAST, 255, 1);
    }
  }

  /* Android 17 chunky Expressive track + macOS micro-ticks */
  g_rrect(tx0, cy - 8, tx1, cy + 8, 8, 0, 0x252A34, 245);
  g_rrect(tx0, cy - 8, tx1, cy + 8, 8, F(1.0), 0x3D4454, 150);
  for (int t = 1; t < 10; t++) {
    int mx = tx0 + span * t / 10;
    if (mx > tx0 + fw + 6 && mx < tx1 - 6)
      g_line2(mx * 16, (cy - 3) * 16, mx * 16, (cy + 3) * 16, F(1.2), 0x5B6475,
              115, 0);
  }
  if (!SI.muted && fw > 0) {
    uint32_t fill_c =
        boosted ? mix(C_AMBER, C_CAST, (SI.vol - 25) * 140 / 5)
                : mix(C_AMBER, C_LUX, warm_t * 115 >> 8);
    int rfill = fw < 16 ? fw / 2 : 8;
    g_rrect(tx0, cy - 8, tx0 + fw, cy + 8, rfill, 0, fill_c, 255);
    /* Liquid-glass inner sheen along top of filled bar */
    if (fw > 18)
      g_line2((tx0 + 7) * 16, (cy - 4) * 16, (tx0 + fw - 7) * 16,
              (cy - 4) * 16, F(1.8), C_WHITE, 85, 1);
  }
  /* Android 17 Expressive vertical pill handle */
  if (!SI.muted) {
    int hx = clamp(tx0 + fw, tx0 + 5, tx1 - 5);
    g_rrect(hx - 4, cy - 12, hx + 4, cy + 12, 4, 0, 0x0B0D12, 185);
    g_rrect(hx - 2, cy - 11, hx + 2, cy + 11, 2, 0, C_BEAM, 255);
  }

  /* Crisp right-aligned level readout */
  if (SI.muted) {
    g_text(FN_S22B, x1 - 18, cy + 8, I("common.off"), C_MUTE, 255, T_RIGHT);
  } else {
    snprintf(value, sizeof(value), "%d", SI.vol);
    g_text(FN_R28B, x1 - 20, cy + 10, value, boosted ? C_LUX : C_INK, 255,
           T_RIGHT | T_TNUM);
  }
}

void ui_volume_draw(void) { vol_hud_draw(0, 1); }

void ui_volume_change(int key) {
  int changed = sys_volume_key(key);
  if ((int32_t)(vol_until + OV_OUT - now_ms()) <= 0)
    vol_t0 = now_ms();
  vol_until = now_ms() + 1800;
  if (!app_settings.active && !suspended) {
    if (!changed) {
      if (!SI.muted && SI.vol > 0)
        ui_sfx(SFX_BUMP);
    } else if (!SI.muted && SI.vol > 0) {
      ui_sfx(SFX_VOL);
    }
  }
}

static void notice_box(void) {
  int w = t_width(FN_S22, notice, 0), x0 = 1216 - w - 52;
  char fit[sizeof(notice)];

  if (w > 1216 - 636) /* a long one (a translation): the box grows to the left */
    x0 = x0 < 96 ? 96 : x0;
  else if (x0 < 600)
    x0 = 600;
  t_fit(FN_S22, notice, 0, 1216 + 52 - x0 - 36 - 8, fit, sizeof(fit));
  corner_box(x0);
  g_disc((x0 + 22) * 16, F(664), F(4.5), notice_col, 255);
  g_text(FN_S22, x0 + 36, 672, fit, C_INK, 255, 0);
}

static void overlays(void) {
  uint32_t t = now_ms();

  luanti_overlay(); /* luanti: a running install's progress line */
  if (power_card()) { /* POWER's countdown, sleep or off card (power.c) */
    power_card_draw();
    return;
  }
  if (back_on && !back_fired && t - back_t >= 200 && screen != S_HOME) {
    leave_bar(clamp((int)(t - back_t) * 256 / 1000, 0, 256), I("hint.home"));
  } else if ((int32_t)(vol_until + OV_OUT - t) > 0) {
    int a = ov_alpha(vol_t0, vol_until);
    vol_slide_dy = ((256 - a) * 14 + 128) >> 8;
    gfx_fade(a);
    vol_hud_draw(vol_slide_dy, 0);
    gfx_fade(256);
    vol_slide_dy = 0;
  } else if ((int32_t)(notice_until + OV_OUT - t) > 0) {
    gfx_fade(ov_alpha(notice_t0, notice_until));
    notice_box();
    gfx_fade(256);
  }
}

/* the hold-to-confirm ring at the end of a row */
static void hold_ring(int y, int active) {
  int f = active && ok_on ? clamp((int)(now_ms() - ok_t) * 4096 / 2000, 0, 4096)
                          : 0;

  g_ring(F(1196), (y - 9) * 16, F(12), F(1.6), active ? C_DIM : C_MUTE, 255);
  g_arc(F(1196), (y - 9) * 16, F(12), F(2.6), f, C_LUX, 255);
}

static void slider(int y, int frac256, const char *value, int on, int center) {
  int x0 = 820, x1 = 1104, xt = x0 + (x1 - x0) * frac256 / 256,
      xa = center ? (x0 + x1) / 2 : x0;
  int lo = xa < xt ? xa : xt, hi = xa < xt ? xt : xa;

  if (xt - 13 - x0 > 4)
    g_line2(x0 * 16, y * 16, (xt - 13) * 16, y * 16, F(2),
            mix(C_LINE, C_DIM, on ? 128 : 64), 255, 1);
  if (x1 - xt - 13 > 4)
    g_line2((xt + 13) * 16, y * 16, x1 * 16, y * 16, F(2),
            mix(C_LINE, C_DIM, on ? 128 : 64), 255, 1);
  if ((xt - 13 < hi ? xt - 13 : hi) - lo > 4)
    g_line2(lo * 16, y * 16, (xt - 13 < hi ? xt - 13 : hi) * 16, y * 16, F(3),
            on ? C_AMBER : C_DIM, 255, 1);
  if (hi - (xt + 13 > lo ? xt + 13 : lo) > 4)
    g_line2((xt + 13 > lo ? xt + 13 : lo) * 16, y * 16, hi * 16, y * 16, F(3),
            on ? C_AMBER : C_DIM, 255, 1);
  g_ring(xt * 16, y * 16, F(10), F(2.4), on ? C_LUX : C_DIM, 255);
  g_disc(xt * 16, y * 16, F(3.2), on ? C_LUX : C_DIM, 255);
  g_text(on ? FN_R28B : FN_R28, 1208, y + 10, value, on ? C_INK : C_DIM, 255,
         T_RIGHT | T_TNUM);
  if (on) {
    g_icon("chev-l", 80, 22, x0 - 22, y, C_LUX, 255);
    g_icon("chev", 80, 22, x1 + 22, y, C_LUX, 255);
  }
}

static void choice(int y, const char *const *opts, int n, int cur, int on) {
  int x = 1208, i, tot = 0, gsel = 60, gnrm = 44;

  for (i = 0; i < n; i++)
    tot += t_width(i == cur ? FN_L24B : FN_L24, opts[i], 0) +
           (i == cur ? gsel : gnrm);
  if (tot > 420) {
    gsel = 46;
    gnrm = 28;
  }
  for (i = n - 1; i >= 0; i--) {
    int sel = i == cur;

    x -= g_text(sel ? FN_L24B : FN_L24, x, y, opts[i],
                sel ? (on ? C_INK : C_DIM) : C_MUTE, 255, T_RIGHT);
    if (sel)
      g_disc((x - 14) * 16, (y - 9) * 16, F(4.5), on ? C_AMBER : C_DIM, 255);
    x -= sel ? gsel : gnrm;
  }
}
