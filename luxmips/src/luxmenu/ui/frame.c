/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * one frame: Ambient morph, the scene, soft compositor choice, ui_frame(). */

/* Home -> Ambient: the clock stays readable while it crosses the screen. Menu
 * labels and nodes fade out quickly while the active ray follows the folding,
 * tilting prism fan and becomes Ambient's full-room beam. */
static void ambient_morph(void) {
  int phase = ambient_phase(), p = fold_progress(phase), k = 4096 - p;
  int cx = between4096(F(A_CX), F(168), p),
      cy = between4096(F(A_CY), F(548), p);
  int radius = between4096(F(A_R), F(30), p), pos = home_pos();
  int tip_t = p >= 2048 ? 4096 : p * 2;
  int tip_x = between4096(F(NODE_X), F(1560), smooth4096(tip_t));
  int m_cur = (int)((-553LL * p + 2048) >> 12);
  int s_cur = (int)(((int64_t)k * k * 1921 + (int64_t)2 * k * p * 520 +
                     (int64_t)p * p * 874 + (1LL << 23)) >>
                    24);
  int right, dy;
  uint32_t rc = mix(spec_at(pos), C_WHITE, 77);
  if (phase < 104 * 16) {
    /* Clear Home chrome swiftly so the prism beam and clock move over dark
     * open space. */
    gfx_cascade(1, 1, A_CX, A_CY, phase, 0, 72 * 16, 32 * 16);
    scene_home(1);
    gfx_cascade(0, 0, 0, 0, 0, 0, 0, 0);
  }
  g_line2(0, cy, cx - radius, cy, F(2), C_BEAM, between4096(255, 204, p), 0);
  lens16(cx, cy, radius, 255, 255);

  /* Crisp active ray follows the projecting, compressing prism angle and
   * defocuses smoothly: its sharp core dissolves first while its soft halo
   * widens and melts into the glowing Ambient spectrum. */
  int halo_t = clamp((int)((int64_t)phase * 4096 / 2200), 0, 4096);
  int halo_alpha = ((4096 - smooth4096(halo_t)) * 255 + 2048) >> 12;
  int core_t = clamp((int)((int64_t)phase * 4096 / 1536), 0, 4096);
  int core_alpha = ((4096 - smooth4096(core_t)) * 255 + 2048) >> 12;
  if (halo_alpha > 1) {
    int dx_r = tip_x - cx;
    int slope_r = m_cur + (int)(((int64_t)s_cur * (pos - 512) + 256) >> 9);
    int dy_r = (int)(((int64_t)dx_r * slope_r + 2048) >> 12);
    uint64_t l2 = (uint64_t)((int64_t)dx_r * dx_r + (int64_t)dy_r * dy_r);
    uint64_t r = 0, bit = 1ULL << 62;
    while (bit > l2)
      bit >>= 2;
    while (bit) {
      if (l2 >= r + bit) {
        l2 -= r + bit;
        r = (r >> 1) + bit;
      } else
        r >>= 1;
      bit >>= 2;
    }
    int len = r > 0 ? (int)r : 1;
    int sx = cx + (int)((int64_t)(radius + F(3)) * dx_r / len);
    int sy = cy + (int)((int64_t)(radius + F(3)) * dy_r / len);
    int ex = cx + dx_r - (int)((int64_t)F(12) * dx_r / len);
    int ey = cy + dy_r - (int)((int64_t)F(12) * dy_r / len);
    int halo_w = between4096(F(6), F(16), halo_t);
    lens_glint(cx, cy, radius, dx_r, dy_r, spec_at(pos), halo_alpha, 0);
    g_line2(sx, sy, ex, ey, halo_w, rc, 44 * halo_alpha >> 8, 1);
    if (core_alpha > 1)
      g_gline(sx, sy, ex, ey, F(2.2), C_BEAM, rc, 255 * core_alpha >> 8);
  }

  /* Nodes dissolve cleanly alongside the menu labels before the rays extend
   * across the full room (zero lingering dots). */
  int node_t = clamp((int)((int64_t)phase * 4096 / 960), 0, 4096);
  int node_alpha = ((4096 - smooth4096(node_t)) * 255 + 2048) >> 12;
  if (node_alpha > 1) {
    int dx_n = tip_x - cx;
    for (int i = 0; i < 5; i++) {
      int on = clamp(256 - abs(pos - i * 256), 0, 256);
      int slope_i = m_cur + (s_cur * (i - 2)) / 2;
      int nx = tip_x;
      int ny = cy + (int)(((int64_t)dx_n * slope_i + 2048) >> 12);
      if (on < 256)
        g_disc(nx, ny, F(3), mix(scale_rgb(SPEC[i], 205), C_LINE, 38),
               (256 - on) * 255 * node_alpha >> 16);
      if (on) {
        g_ring(nx, ny, between4096(F(9), F(5), node_t), F(2.4),
               mix(SPEC[i], C_WHITE, 77), 255 * on * node_alpha >> 16);
        g_disc(nx, ny, F(2.4), C_BEAM, 255 * on * node_alpha >> 16);
      }
    }
  }
  {
    uint32_t t = now_ms();
    clk_diff_tick(t);
    ambient_clock_anchor(&right, &dy);
    /* Sweep the clock rightward first and slightly low so it glides cleanly
     * past the descending lens with generous clearance, then rises gracefully
     * into the open dark sky above the Ambient beam. */
    int c_raw = clamp(
        (int)((int64_t)(phase - 48 * 16) * 4096 / ((256 - 48) * 16)), 0, 4096);
    int clock_p = fold_progress(c_raw);
    int curve = (int)((int64_t)clock_p * (4096 - clock_p) >> 12); /* 0..1024 */
    int x_lead = (150 * curve + 512) >> 10;
    int arc = (180 * curve + 512) >> 10;
    const char *cs = clk_diff.settling == 2 ? SI.clock : clk_diff.cur;
    uint32_t cc = clk_diff.settling == 2 ? C_INK : C_DIM;
    int ca = clk_diff.settling == 2 ? between4096(242, 235, clock_p) : 170;
    g_text_morph(FN_C92, 64 + x_lead, 519 + arc, FN_C196, right + x_lead,
                 246 + dy + arc, cs, cc, ca, T_TNUM, clock_p);
    if (SI.clock_ok && clk_diff.settling == 2)
      g_text_morph(FN_L24, 64 + x_lead, 561 + arc, FN_R28, right + x_lead,
                   300 + dy + arc, SI.date, C_DIM, 255, 0, clock_p);
  }
}

static void scene(void) {
  uint32_t t_us;

  if (!tr.on) {
    scene_of(screen);
    if (source_drawer)
      source_panel(current_source(), source_focus);
    else if (qp_open)
      ui_quick_draw(qp_row);
    pointer_draw();
    laser_draw();
    return;
  }
  if (tr.ambient) {
    ambient_morph();
  } else {
    struct lensdef P;
    int out, t16;

    t_us = (uint32_t)page_phase_us();
    t16 = (int)(t_us / 64u);
    out = (int)t_us < TR_OUT * 1000;
    lens_of(out ? tr.from : tr.to, &P);
    gfx_cascade(1, out, P.cx, P.cy, t16, out ? 0 : (TR_OUT * 1000) / 64,
                out ? ((TR_OUT - TR_FADE_OUT) * 1000) / 64
                    : ((TR_IN - TR_FADE_IN - 60) * 1000) / 64,
                out ? (TR_FADE_OUT * 1000) / 64 : (TR_FADE_IN * 1000) / 64);
    gfx_grow(out ? 256 -
                       (int)((uint64_t)t_us * 256u / ((uint32_t)TR_OUT * 1000u))
                 : tr_in(0, TR_IN - 60));
    scene_of(out ? tr.from : tr.to);
    gfx_cascade(0, 0, 0, 0, 0, 0, 0, 0);
    gfx_grow(256);
    morph_lens(t_us);
  }
  if (source_drawer)
    source_panel(current_source(), source_focus);
  else if (qp_open)
    ui_quick_draw(qp_row);
  pointer_draw();
  laser_draw();
}

static const char *home_still(void) {
  static const char *const home[] = {"home0", "home1", "home2", "home3",
                                     "home4"};
  return home[swing_to];
}

static void soft_choose(void) {

  switch (screen) {
  case S_HOME:
    soft_set(home_still());
    break;
  case S_AMBIENT:
    soft_set("ambient");
    break;
  case S_CAST:
  case S_YOUTUBE:
    soft_set("cast");
    break;
  case S_HDMI:
    soft_set("hdmi");
    break;
  case S_MEDIA:
    soft_set("media");
    break;
  case S_GAMES:
  case S_TIMER:
  case S_SYSMON:
    soft_set("apps");
    break;
  case S_SETTINGS:
    soft_set(set_cat == C_ABOUT &&
                     (!about_egg_on() || now_ms() - egg_t0 >= 2950)
                 ? "about"
                 : "settings");
    break;
  case S_FIRSTRUN:
    soft_set("settings");
    break;
  case S_TESTPAT:
    soft_set("");
    break;
  case S_INTRO:
    if (intro_full) {
      uint32_t t = intro_t0 ? now_ms() - intro_t0 : 0;
      soft_set(t < 1650 ? "intro" : "introw");
      if (t < 1650)
        soft_wipe(-45, PW);
    } else {
      soft_set(home_still());
    }
    break;
  case S_APPS:
    soft_set("apps");
    if (n_rails && apps_rail >= apps_page * 3 &&
        apps_rail < apps_page * 3 + 3) {
      struct rail *r = &RAILS[apps_rail];

      soft_add_patch("apphalo", (SLOT_X0 + (r->pos - r->off) * SLOT_P) / 2,
                     RAIL_Y[apps_rail - apps_page * 3] / 2);
    }
    break;
  }
}

void ui_full_redraw(void) {
  crisp_due = 1;
  gfx_reset_record();
  dirty_all();
  soft_force();
}

long stat_bytes_key;

/* time per phase of a frame (us), for --bench and -v */
struct ui_prof prof;

static void prof_add(int i, uint32_t t0, uint32_t t1) {
  uint32_t d = t1 - t0;

  prof.sum[i] += d;
  if (d > prof.max[i])
    prof.max[i] = d;
}

/* Without a morph, prepare the canvas off screen, then present both layers
 * together. The graphics-only path bakes the soft picture into the canvas. */
static int trans;
static rect pend[48];
static int npend;

/* A screen change in flight (the lens morph, the fold into Ambient or out of
 * the intro, a page transition): 1 = this frame is one of its steps, drawn as a
 * crisp frame next. The change's last step settles the soft layer and returns 0
 * so that a normal frame follows. */
static int frame_transition(void) {
  if (tr.on &&
      (tr.ambient ? ambient_phase() == (tr.to == S_AMBIENT ? 4096 : 0)
                  : page_phase_us() == (tr.reverse ? 0 : (int)PAGE_TR_US))) {
    if (tr.ambient) {
      struct soft_anchor from = {A_CX, A_CY, A_R}, to = {168, 548, 30};
      soft_fold(home_still(), from, to, NODE_X, tr.to == S_AMBIENT ? 4096 : 0);
      tr.on = 0;
      crisp_due = 1;
      return 1;
    } else if (tr.from == S_INTRO && tr.to == S_HOME) {
      struct soft_anchor from = {A_CX, A_CY, A_R}, to = {I_CX, I_CY, I_R};
      soft_fold(home_still(), from, to, NODE_X, 0);
      tr.on = 0;
      crisp_due = 1;
      return 1;
    } else if (!tr.soft) {
      soft_choose();
      soft_commit(0, 0);
    }
    tr.on = 0; /* the morph is over: a last normal frame settles everything */
    crisp_due = 1;
  }
  if (tr.on && tr.ambient) {
    struct soft_anchor from = {A_CX, A_CY, A_R}, to = {168, 548, 30};
    if (soft_fold(home_still(), from, to, NODE_X,
                  fold_progress(ambient_phase())) < 0 &&
        !tr.soft) {
      soft_choose();
      soft_commit(0, 0);
      tr.soft = 1;
    }
    crisp_due = 1;
    return 1;
  }
  if (tr.on && tr.from == S_INTRO && tr.to == S_HOME) {
    struct soft_anchor from = {A_CX, A_CY, A_R}, to = {I_CX, I_CY, I_R};
    int p = 4096 - (int)((uint64_t)page_phase_us() * 4096u / PAGE_TR_US);
    if (p < 0)
      p = 0;
    if (soft_fold(home_still(), from, to, NODE_X, fold_progress(p)) < 0 &&
        !tr.soft) {
      soft_choose();
      soft_commit(0, 0);
      tr.soft = 1;
    }
    crisp_due = 1;
    return 1;
  }
  if (tr.on) {
    if (!tr.soft) {
      int p = page_phase();
      soft_choose();
      soft_drift(screen == S_TESTPAT || screen == S_INTRO ? DRIFT_OFF
                 : screen == S_SETTINGS                   ? DRIFT_SETTINGS
                                                          : DRIFT_MENU);
      soft_commit(tr.reverse ? p : TR_OUT + TR_IN - p, 0);
      tr.soft = 1;
      tr.soft_t = frame_us();
    } else if (tr.soft_t != frame_us()) {
      soft_step();
      tr.soft_t = frame_us();
    }
    crisp_due = 1;
    return 1;
  }
  return 0;
}

/* the frame's phases for -v and the profile (prof) */
static void frame_profile(long before, uint32_t t0, uint32_t t1, uint32_t t2,
                          uint32_t t3, uint32_t t4, uint32_t t5) {
  stat_bytes_key += disp_bytes() - before;
  prof_add(0, t0, t1);
  prof_add(1, t1, t2);
  prof_add(2, t2, t3);
  prof_add(3, t3, t4);
  prof_add(4, t4, t5);
  prof_add(5, t0, t5);
  prof.n++;
  static int slow_us = -1;

  if (slow_us < 0)
    slow_us =
        getenv("LUXMENU_SLOW_US") ? atoi(getenv("LUXMENU_SLOW_US")) : 16000;
  if (opt_verbose &&
      (int)(t5 - t0) >
          slow_us) /* -v: every frame longer than a refresh, with its phases */
    fprintf(stderr,
            "luxmenu: slow frame %u us (soft %u rec %u erase %u draw %u "
            "present %u) screen %d trans %d\n",
            t5 - t0, t1 - t0, t2 - t1, t3 - t2, t4 - t3, t5 - t4, screen,
            trans);
}

/* Through black after an app (picture.c): dark when it ends; the menu changes screens at once
 * (instant_go: no lens morph), draws the crisp layer in full and puts the soft picture up whole
 * while it is dark, and only a finished, still screen fades in (or after FADE_IN_WAIT_MS at the
 * latest, if something keeps moving). Fading in over the first frame showed the rest of the
 * page being built: the morph from the app's old page, the crisp layer's later steps. */
#define FADE_IN_WAIT_MS 900
static int fade_in_due, instant_go;
static uint32_t fade_in_t0;

void ui_fade_black(void) {
#ifndef LUXMENU_SIM
  picture_dim(0);
  fade_in_due = picture_dimmed();
  fade_in_t0 = now_ms();
  instant_go = fade_in_due;
#endif
}

/* nothing left to draw: no screen change in flight, the crisp layer whole, the soft one shown */
static int frame_settled(void) {
  return !tr.on && trans == 0 && !crisp_due && !soft_fading();
}

int ui_cast_playing(void) { return cast_bg_playing; }

void ui_frame(void) {
  long before = disp_bytes();
  uint32_t t0, t1, t2, t3, t4, t5;

  /* cast_bg_playing: the receiver has the screen and the canvas is freed
   * (gfx_release() in cast_bg_poll()); a frame would write through cv == NULL
   * and put the soft picture on the receiver's video plane */
  if (suspended || cast_bg_playing || !disp_foreground())
    return;
  t0 = t1 = t2 = t3 = t4 = t5 = now_us();
  time_freeze(1);
  if (screen == S_INTRO && !intro_t0)
    intro_t0 = now_ms();
  if (frame_transition()) {
    t1 = now_us();
    goto crisp;
  }
  /* The music player's picture (viz.c) writes whole plane pages itself, one per frame; when it
   * ends, the soft layer's pages no longer hold what soft.c thinks: all of them are rewritten. */
  static int viz_shown;
  int viz = trans == 0 && fe_viz_on();
  if (viz_shown && !viz) {
    viz_shown = 0;
    viz_reset();
    soft_rewrite();
  }
  if (!viz) {
    soft_choose();
    soft_drift(screen == S_TESTPAT || screen == S_INTRO ? DRIFT_OFF
               : screen == S_SETTINGS                   ? DRIFT_SETTINGS
                                                        : DRIFT_MENU);
  }
  if (trans == 1 || trans == 2) {
    t1 = t2 = t3 = t4 = t5 = now_us();
    if (trans == 1) {
      if (!gfx_plane)
        soft_commit(0, 0);
      crisp_due = 0;
      crisp_t = now_ms();
      gfx_record();
      scene();
      gfx_diff();
      t2 = t3 = now_us();
      if (dirty_count()) {
        dirty_erase();
        t3 = now_us();
        gfx_draw();
        scene();
      }
      t4 = t5 = now_us();
      npend = dirty_save(pend);
      gfx_swap();
      dirty_clear();
      trans = 2;
    } else {
      dirty_load(pend, npend);
      if (gfx_plane)
        soft_commit(0, 0);
      disp_present();
      dirty_clear();
      t5 = now_us();
      stat_frames++;
      trans = 0;
    }
    goto done;
  }
  /* soft changes on a screen dissolve: Home's glow after the ray has swung, the
   * Apps halo once the rail's light has arrived; the steps never share a frame
   * with the heavy part of a crisp animation */
  if (viz) {
    fe_viz_frame();
    viz_shown = 1;
  } else if (fade_in_due ? !soft_commit(0, 0) : !soft_commit(screen == S_APPS ? SOFT_HALO_MS
                   : screen == S_INTRO
                       ? (intro_full
                              ? (now_ms() - intro_t0 < 1650 ? 1700 : 600)
                              : INTRO_MS)
                       : SOFT_HOME_MS,
                   screen == S_HOME    ? SOFT_HOME_DELAY
                   : screen == S_INTRO ? 0
                                       : TWEEN_MS))
    soft_step();
  if (!viz)
    soft_drift_tick();
  t1 = t2 = t3 = t4 = t5 = now_us();
  if (screen == S_INTRO && intro_cached) {
    int force = dirty_count() != 0;
    if (force) {
      disp_present();
      dirty_clear();
    }
    disp_boot_overlay(intro_alpha(), force);
    t5 = now_us();
    stat_frames++;
    goto done;
  }
  if (!crisp_due && dirty_count() == 0 && now_ms() - crisp_t < 2000)
    goto done; /* only the soft layer moved: nothing to record */
crisp:
  stat_scenes++;
  crisp_due = 0;
  crisp_t = now_ms();
  tweening = 0;
  gfx_record();
  scene();
  gfx_diff();
  t2 = t3 = t4 = t5 = now_us();
  if (dirty_count()) {
    dirty_erase();
    t3 = now_us();
    gfx_draw();
    scene();
    t4 = now_us();
    disp_present();
    t5 = now_us();
    stat_frames++;
  }
  gfx_swap();
  dirty_clear();
done:
  time_freeze(0);
  frame_profile(before, t0, t1, t2, t3, t4, t5);
  if (fade_in_due && (frame_settled() || now_ms() - fade_in_t0 >= FADE_IN_WAIT_MS)) {
    fade_in_due = 0; /* the page is finished: bring the picture up over it */
    instant_go = 0;
    fprintf(stderr, "luxmenu: fade in after %u ms in the dark (%s)\n", now_ms() - fade_in_t0,
            frame_settled() ? "page ready" : "still moving: waited long enough");
    picture_fade(0, 256, 240);
  }
}
