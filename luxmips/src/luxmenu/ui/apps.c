/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Apps: the rails of app entries. */

/* ---------------------------------------------------------------- Apps */
static struct rail *cur_rail(void) {
  return n_rails ? &RAILS[apps_rail] : NULL;
}

/* a rail's name on screen: the Category= of its entries, the menu's own ones
 * in the current language (Games, Apps, System) */
static const char *rail_label(const struct rail *rl) {
  static const char *const known[][2] = {
      {"Games", "apps.rail.games"}, {"Apps", "apps.rail.apps"},
      {"System", "apps.rail.system"}, {"Phone & sound", "apps.rail.phone"}};

  for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
    if (!strcasecmp(rl->name, known[i][0]))
      return I(known[i][1]);
  return rl->name;
}

static void app_leave_line(const struct app *a, char *o, size_t cap) {
  if (!strcmp(a->exec, "@games"))
    snprintf(o, cap, "%s", I("apps.leave.games"));
  else if (!strcmp(a->exec, "@console"))
    snprintf(o, cap, "%s", I("apps.leave.console"));
  else if (!strcmp(a->exec, "@ambient"))
    snprintf(o, cap, "%s", I("apps.leave.ambient"));
  else if (!strcmp(a->exec, "@youtube"))
    snprintf(o, cap, "%s", I("apps.leave.youtube"));
  else if (a->remote && (a->leave_hold == 2 || !strcasecmp(a->category, "Games")))
    snprintf(o, cap, "INPUT → %s → OK", I("src.main"));
  else if (a->leave_hold == 1)
    snprintf(o, cap, "%s", I("apps.leave.back"));
  else if (a->remote)
    snprintf(o, cap, "%s", I("apps.leave.remote"));
  else
    snprintf(o, cap, "%s", I("apps.leave.back"));
}

/* the focused app: rail and position, name, description (or what it lacks),
 * how to leave it, and whether it is ready */
static void apps_card(const struct rail *fr) {
  const struct app *a = &APPS[fr->idx[fr->pos]];
  const char *desc = a->comment;
  char buf[160], cnt[32], fit[160]; /* t_fit() must not write into its own source */

  snprintf(cnt, sizeof(cnt), I("common.of_fmt"), fr->pos + 1, fr->n);
  snprintf(buf, sizeof(buf), "%s  \xc2\xb7  %s", rail_label(fr), cnt);
  caps(96, 166, buf, C_LUX, 0);
  g_text(FN_H52, 96, 226, a->name, C_INK, 255, T_INK);
  if (a->needs_missing == 1) {
    const char *b = strrchr(a->needs, '/');

    snprintf(buf, sizeof(buf), I("apps.needs_fmt"), b ? b + 1 : a->needs);
    desc = buf;
  } else if (a->needs_missing == 2) {
    snprintf(buf, sizeof(buf), I("apps.missing_exec"), a->exec);
    desc = buf;
  }
  t_fit(FN_L24, desc, 0, 1100, fit, sizeof(fit));
  g_text(FN_L24, 96, 264, fit, a->needs_missing ? C_MUTE : C_DIM, 255, T_INK);
  app_leave_line(a, buf, sizeof(buf));
  g_text(FN_S22, 96, 296, buf, C_MUTE, 255, T_INK);
  if (!a->needs_missing) {
    const char *inst = I("apps.installed");
    g_disc((1216 - t_width(FN_CAPS, inst, T_CAPS) - 16) * 16, F(160), F(4.5),
           C_OK, 255);
    caps(1216, 166, inst, mix(C_OK, C_INK, 90), T_RIGHT);
  } else {
    const char *nr = I("apps.not_ready");
    g_mask(mask_get("dashring7"), 1216 - t_width(FN_CAPS, nr, T_CAPS) - 18,
           160, C_DIM, 255);
    caps(1216, 166, nr, C_DIM, T_RIGHT);
  }
}

/* one rail at y: its name, the line through its elements (the light path up to
 * the focused element on the focused rail), the overflow marks, the elements */
static void rail_draw(const struct rail *rl, int y, int on) {
  int nvis = rl->n - rl->off < SLOTS ? rl->n - rl->off : SLOTS, i;
  int xs[SLOTS], fs = rl->pos - rl->off, prev_x, prev_r,
      more = rl->n - rl->off - SLOTS, lit_end = 0;
  char buf[160];

  caps(96, y - 14, rail_label(rl), on ? C_LUX : C_MUTE, 0);
  for (i = 0; i < nvis; i++)
    xs[i] = SLOT_X0 + i * SLOT_P;
  /* the rail: segments between elements; up to the focused one it is the
   * light path, which runs along to a newly focused element (or back) instead
   * of jumping */
  prev_x = on ? 0 : 96;
  prev_r = -4;
  if (on) {
    static struct tween tl;
    static const struct rail *tl_rail;

    if (tl_rail != rl) {
      tl.init = 0;
      tl_rail = rl;
    }
    lit_end = tween(&tl, xs[fs] - 31 - 4);
  }
  for (i = 0; i < nvis; i++) {
    int rad = on && i == fs ? 31 : 25, a = prev_x + prev_r + 4,
        b = xs[i] - rad - 4;

    if (b > a) {
      int pts[4] = {a * 16, y * 16, b * 16, y * 16};

      if (on && a < lit_end) {
        int e = b < lit_end ? b : lit_end;

        pts[2] = e * 16;
        g_lightpath(pts, 2, 255);
        if (e < b) {
          pts[0] = e * 16;
          pts[2] = b * 16;
          g_line(pts, 2, F(1.5), C_LINE, 255, 0);
        }
      } else {
        g_line(pts, 2, F(1.5), C_LINE, 255, 0);
      }
    }
    prev_x = xs[i];
    prev_r = rad;
  }
  if (nvis) {
    int end = prev_x + prev_r + 4, stop = more > 0 ? 1140 : 1216;

    if (stop > end)
      g_line2(end * 16, y * 16, stop * 16, y * 16, F(1.5), C_LINE, 255, 0);
  }
  if (more > 0) {
    snprintf(buf, sizeof(buf), "+%d", more);
    g_text(FN_S22B, 1192, y + 8, buf, C_DIM, 255, T_RIGHT | T_TNUM);
    g_icon("chev", 70, 20, 1208, y, C_DIM, 255);
  }
  if (rl->off > 0)
    g_icon("chev-l", 70, 20, 300, y, C_DIM, 255);
  for (i = 0; i < nvis; i++) {
    const struct app *a = &APPS[rl->idx[rl->off + i]];
    int x = xs[i], f = on && i == fs, ok = !a->needs_missing;

    t_fit(f ? FN_L24B : FN_S22, a->name, 0, SLOT_P - 8, buf, sizeof(buf));
    if (f) {
      g_ring(x * 16, y * 16, F(31), F(2.4), C_INK, 255);
      g_ring(x * 16, y * 16, F(22.32), F(1.1), C_LUX, 115);
      g_icon(a->icon, 115, 23, x, y, C_INK, 255);
      g_text(FN_L24B, x, y + 58, buf, C_INK, 255, T_MID);
    } else {
      if (ok)
        g_ring(x * 16, y * 16, F(25), F(1.6), C_DIM, 255);
      else
        g_mask(mask_get("dashring25"), x, y, C_MUTE, 255);
      g_icon(a->icon, 100, 19, x, y, ok ? C_DIM : C_MUTE, 255);
      g_text(FN_S22, x, y + 58, buf, ok ? C_DIM : C_MUTE, 255, T_MID);
    }
  }
}

static void scene_apps(void) {
  const char *hl[] = {"UD", I("hint.group"), "LR",   I("hint.app"),
                      "OK", I("hint.open"),  "BACK", I("hint.home")};
  struct rail *fr = cur_rail();
  char buf[160];
  int r, first = apps_page * 3;

  int vis_apps = 0;
  for (int ri = 0; ri < n_rails; ri++)
    vis_apps += RAILS[ri].n;
  if (n_games > 0)
    snprintf(buf, sizeof(buf), I("apps.sub_games"), n_games, vis_apps);
  else
    snprintf(buf, sizeof(buf), I("apps.sub_only"), vis_apps);
  header(I("apps.title"), C_APPS, buf);
  if (!fr) {
    g_text(FN_T36B, 96, 226, I("apps.none"), C_INK, 255, T_INK);
    g_text(FN_L24, 96, 264, I("apps.none_sub"), C_DIM, 255, T_INK);
    hints(hl + 6, 1);
    return;
  }
  apps_card(fr);
  for (r = 0; r < 3 && first + r < n_rails; r++)
    rail_draw(&RAILS[first + r], RAIL_Y[r], &RAILS[first + r] == fr);
  if (bloom_app) { /* the element opens up into the app */
    int k = clamp((int)(now_ms() - bloom_t0) * 256 / BLOOM_MS, 0, 256);

    g_ring(bloom_x * 16, bloom_y * 16, F(31) + 120 * 16 * k / 256, F(2.4),
           C_BEAM, 230 * (256 - k) / 256);
    g_ring(bloom_x * 16, bloom_y * 16, F(31) + 70 * 16 * k / 256, F(1.4), C_LUX,
           140 * (256 - k) / 256);
  }
  hints(hl, 4);
  if (n_rails > first + 3) {
    int more = n_rails - first - 3;

    snprintf(buf, sizeof(buf), I("apps.more_groups"),
             rail_label(&RAILS[first + 3]), more);
    g_text(FN_S22, 1192, 678, buf, C_DIM, 255, T_RIGHT);
    g_icon("chev-d", 70, 20, 1206, 670, C_DIM, 255);
  }
}
