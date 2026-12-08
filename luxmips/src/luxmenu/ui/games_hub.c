/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the Games hub (categories, entries, options). */

/* ---------------------------------------------------------------- Games Hub */
static int game_cat, game_in, game_opts, game_opt_row;
static int game_row[GC_COUNT];
static int game_fresh, game_audio = 1, game_aspect;
static uint32_t game_scan_t;

static void rescan_games(void) {
  games_scan(opt_lang);
  game_scan_t = now_ms();
  for (int i = 0; i < GC_COUNT; i++) {
    int cnt = games_cat_count(i);
    if (game_row[i] >= cnt)
      game_row[i] = cnt ? cnt - 1 : 0;
  }
}

static int g_cat_y(int i) { return 182 + i * 48; }

static void launch_game_entry(const struct game_entry *g) {
  char msg[160];
  if (!g)
    return;
  if (!g->ready) {
    const struct game_cat_info *m = game_cat_meta(g->cat);
    if (g->needs_missing == 1 && g->needs[0]) {
      const char *b = strrchr(g->needs, '/');
      snprintf(msg, sizeof(msg), I("games.say.needs_fmt"), g->name, b ? b + 1 : g->needs);
    } else {
      snprintf(msg, sizeof(msg), I("games.say.no_core_fmt"), I(m->name),
               I(m->core_name));
    }
    say(msg, C_WARN, 3500);
    return;
  }
  struct app a;
  games_build_app(g, game_fresh, game_audio, game_aspect, &a);
  games_mark_played(g);
  game_fresh = 0;
  game_opts = 0;
  run_app(&a);
  rescan_games();
}

/* the left rail: categories with their live counts */
static void games_rail(void) {
  char buf[160];

  for (int i = 0; i < games_cat_shown(); i++) {
    const struct game_cat_info *m = game_cat_meta(i);
    int y = g_cat_y(i), on = i == game_cat, cnt = games_cat_count(i);
    g_icon(m->icon, 110, on ? 22 : 20, 96, y - 9,
           on ? m->accent : (cnt ? C_DIM : C_MUTE), 255);
    t_fit(on ? FN_L24B : FN_L24, I(m->name), 0, 286 - 122 - 28, buf, sizeof(buf));
    g_text(on ? FN_L24B : FN_L24, 122, y, buf,
           on ? (game_in ? C_LUX : C_INK) : (cnt ? C_DIM : C_MUTE), 255, 0);
    snprintf(buf, sizeof(buf), "%d", cnt);
    g_text(FN_S22, 286, y, buf, on ? C_LUX : C_MUTE, 255, T_RIGHT | T_TNUM);
  }
}

/* the light from the chosen category (and into the chosen game) */
static void games_light(int n) {
  static struct tween tgc, tgr;

  int yl = tween(&tgc, g_cat_y(game_cat) + 16);
  if (!game_in || !n) {
    int p[4] = {0, yl * 16, 294 * 16, yl * 16};
    tgr.init = 0;
    g_plate(0, yl - 46, 294, yl, C_LUX, 33, 44);
    g_lightpath(p, 2, 255);
    g_ring(F(302), yl * 16, F(8), F(2.0), C_BEAM, 255);
  } else {
    if (game_row[game_cat] >= n)
      game_row[game_cat] = n - 1;
    int rpos = game_row[game_cat] % 7;
    int rl = tween(&tgr, 200 + rpos * 58 + 20);
    int p[8] = {0,        yl * 16, 294 * 16, yl * 16,
                332 * 16, rl * 16, 810 * 16, rl * 16};
    g_plate(324, rl - 54, 810, rl, C_LUX, 33, 44);
    g_lightpath(p, 4, 255);
    g_disc(F(294), yl * 16, F(3.8), C_BEAM, 255);
    g_disc(F(332), rl * 16, F(3.8), C_BEAM, 255);
  }
}

/* an empty category: where its ROMs go, whether its emulator is there */
static void games_empty(const struct game_cat_info *cm) {
  char buf[160], fit[160];

  int x = 356, y = 228;
  caps(x, y, I(cm->name), cm->accent, 0);
  if (game_cat == GC_RECENT)
    snprintf(buf, sizeof(buf), "%s", I("games.empty.recent"));
  else
    snprintf(buf, sizeof(buf), I("games.empty.cat_fmt"), I(cm->name));
  t_fit(FN_T36B, buf, 0, 1216 - x, fit, sizeof(fit));
  g_text(FN_T36B, x, y + 48, fit, C_INK, 255, 0);
  if (cm->rom_dir[0]) {
    snprintf(buf, sizeof(buf), I("games.empty.copy_fmt"), cm->exts);
    g_text(FN_L24, x, y + 96, buf, C_DIM, 255, 0);
    snprintf(buf, sizeof(buf), I("games.empty.dirs_fmt"),
             cm->rom_dir, cm->rom_dir);
    g_text(FN_M22, x, y + 132, buf, C_LUX, 255, 0);
    int ok = games_core_ready(game_cat);
    g_disc((x + 6) * 16, (y + 184) * 16, F(4.5), ok ? C_OK : C_MUTE, 255);
    snprintf(buf, sizeof(buf),
             ok ? I("games.empty.core_ready_fmt")
                : I("games.empty.core_missing_fmt"),
             I(cm->core_name));
    t_fit(FN_S22, buf, 0, 1216 - x - 24, fit, sizeof(fit));
    g_text(FN_S22, x + 24, y + 192, fit, ok ? mix(C_OK, C_INK, 90) : C_MUTE,
           255, 0);
    t_fit(FN_S22, I("games.empty.rescan"), 0, 1216 - x, fit, sizeof(fit));
    g_text(FN_S22, x, y + 230, fit, C_MUTE, 255, 0);
  } else {
    t_fit(FN_L24,
          game_cat == GC_RECENT ? I("games.empty.recent_sub")
                                : I("games.empty.native_sub"),
          0, 1216 - x, fit, sizeof(fit));
    g_text(FN_L24, x, y + 96, fit, C_DIM, 255, 0);
  }
}

/* the middle column: a 7-row page of the category's games; returns the row */
static int games_list(const int *idx, int n) {
  char buf[160];

  int row = clamp(game_row[game_cat], 0, n - 1);
  int page = row / 7;
  game_row[game_cat] = row;
  for (int i = 0; i < 7 && page * 7 + i < n; i++) {
    int k = page * 7 + i, y = 200 + i * 58, on = game_in && k == row;
    const struct game_entry *g = &GAMES[idx[k]];
    const struct game_cat_info *gm = game_cat_meta(g->cat);
    if (!on)
      g_line2(F(336), (y + 20) * 16, F(810), (y + 20) * 16, F(1.5), C_LINE, 210,
              0);
    g_disc(F(346), (y - 9) * 16, F(4.0),
           !g->ready     ? C_MUTE
           : g->has_save ? C_OK
                         : gm->accent,
           255);
    int tag_w = t_width(FN_CAPS, I(gm->short_tag), T_CAPS) + 20;
    t_fit(on ? FN_R28B : FN_R28, g->name, 0, 810 - 364 - tag_w, buf,
          sizeof(buf));
    g_text(on ? FN_R28B : FN_R28, 364, y, buf,
           !g->ready ? C_MUTE
           : on      ? C_INK
                     : C_DIM,
           255, 0);
    if (strncmp(g->id, "luanti:@", 8)) /* Luanti action rows carry no system tag. */
      caps(804, y - 1, I(gm->short_tag), on ? gm->accent : C_MUTE, T_RIGHT);
  }
  snprintf(buf, sizeof(buf), I("common.of_fmt"), row + 1, n);
  g_text(FN_S22, 340, 622, buf, C_MUTE, 255, T_TNUM);
  {
    int t0 = 172, t1 = 200 + 6 * 58 + 20, pages = (n + 6) / 7,
        len = (t1 - t0) / (pages ? pages : 1);
    g_line2(F(824), t0 * 16, F(824), t1 * 16, F(2), C_LINE, 255, 1);
    if (pages > 1)
      g_line2(F(824), (t0 + page * len) * 16, F(824),
              (t0 + page * len + len) * 16, F(3), C_DIM, 255, 1);
  }
  return row;
}

/* the right column: the chosen game's card, and the launch options of an
 * emulated one (MENU opens them) */
static void games_preview(const struct game_entry *g) {
  const char *const asp_lbl[3] = {I("games.asp.auto"), "4:3",
                                  I("games.asp.fill")};
  char buf[160], sz[24], sz_fit[160];
  const struct game_cat_info *gm = game_cat_meta(g->cat);
  int px = 856, py = 166, pw = 360, ph = 166;
  g_rrect(px, py, px + pw, py + ph, 10, 0, 0x101218, 235);
  g_plate(px + 1, py + 1, px + pw - 1, py + ph - 1, gm->accent, 38, 52);
  g_rrect(px, py, px + pw, py + ph, 10, F(1.5), mix(C_LINE, gm->accent, 110),
          255);
  t_fit(FN_H52, I(gm->short_tag), 0, pw - 24, buf, sizeof(buf));
  g_text(FN_H52, px + pw / 2, py + 94, buf, mix(gm->accent, C_INK, 140), 255,
         T_MID);
  caps(px + pw / 2, py + 132, I(gm->core_name), C_DIM, T_MID);

  t_fit(FN_R28B, g->name, 0, pw, buf, sizeof(buf));
  g_text(FN_R28B, px, py + ph + 38, buf, C_INK, 255, 0);
  t_fit(FN_S22, g->comment, 0, pw, buf, sizeof(buf));
  g_text(FN_S22, px, py + ph + 70, buf, C_DIM, 255, 0);

  if (g->size > 0) {
    fmt_size(g->size, sz, sizeof(sz));
    snprintf(buf, sizeof(buf), "%s  \xc2\xb7  %s", I(gm->name), sz);
  } else {
    snprintf(buf, sizeof(buf), "%s  \xc2\xb7  %s", I(gm->name),
             I("games.installed_app"));
  }
  t_fit(FN_S22, buf, 0, 1272 - px, sz_fit, sizeof(sz_fit));
  g_text(FN_S22, px, py + ph + 100, sz_fit, C_MUTE, 255, 0);

  if (g->ready) {
    g_disc((px + 6) * 16, (py + ph + 136) * 16, F(4.5), C_OK, 255);
    t_fit(FN_S22, g->has_save ? I("games.save_ready") : I("games.ready"), 0,
          1272 - px - 22, buf, sizeof(buf));
    g_text(FN_S22, px + 22, py + ph + 144, buf, mix(C_OK, C_INK, 90), 255, 0);
  } else {
    g_disc((px + 6) * 16, (py + ph + 136) * 16, F(4.5), C_WARN, 255);
    t_fit(FN_S22, I("games.missing"), 0, 1272 - px - 22, buf, sizeof(buf));
    g_text(FN_S22, px + 22, py + ph + 144, buf, C_WARN, 255, 0);
  }

  /* Inline launch options box for emulated games (toggled with MENU) */
  if (g->cat >= GC_PSX) {
    int oy = py + ph + 168;
    g_rrect(px, oy, px + pw, oy + 114, 8, 0, 0x0D0F14, game_opts ? 245 : 165);
    g_rrect(px, oy, px + pw, oy + 114, 8, F(1.5), game_opts ? C_LUX : C_LINE,
            255);
    const char *ol[3] = {I("games.opt.start"), I("games.opt.audio"),
                         I("games.opt.aspect")};
    const char *ov[3] = {game_fresh ? I("games.opt.fresh")
                         : g->has_save ? I("games.opt.resume")
                                       : I("games.opt.new"),
                         game_audio ? I("common.on") : I("games.opt.muted"),
                         g->cat == GC_PSX ? "4:3" : asp_lbl[game_aspect]};
    for (int oi = 0; oi < 3; oi++) {
      int ry = oy + 30 + oi * 32, sel = game_opts && oi == game_opt_row;
      if (sel)
        g_plate(px + 2, ry - 22, px + pw - 2, ry + 8, C_LUX, 44, 24);
      g_text(sel ? FN_S22B : FN_S22, px + 14, ry, ol[oi], sel ? C_INK : C_DIM,
             255, 0);
      g_text(sel ? FN_S22B : FN_S22, px + pw - 14, ry, ov[oi],
             sel ? C_LUX : C_INK, 255, T_RIGHT);
    }
  } else {
    t_fit(FN_S22, I("games.panel_hint"), 0, 1272 - px, buf, sizeof(buf));
    g_text(FN_S22, px, py + ph + 186, buf, C_MUTE, 255, 0);
  }
}

static void scene_games(void) {
  const char *const hl_cat[] = {"UD",   I("hint.category"), "OK",
                                I("hint.games"), "PLAY", I("hint.rescan"),
                                "BACK", I("home.apps")};
  const char *const hl_list[] = {"OK",   I("hint.play"), "MENU",
                                 I("hint.options"), "PLAY", I("hint.find"),
                                 "BACK", I("hint.categories")};
  const char *const hl_opt[] = {"LR", I("hint.change"), "OK", I("hint.play"),
                                "BACK", I("common.close")};
  int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
  const struct game_cat_info *cm = game_cat_meta(game_cat);
  char buf[160];
  int cores_ok = 0, row;
  if (luanti_store_open()) { /* luanti: the store and Details have the screen */
    luanti_store_draw();
    return;
  }
  for (int c = GC_PSX; c < GC_COUNT; c++)
    cores_ok += games_core_ready(c);
  snprintf(buf, sizeof(buf),
           n_games == 1 ? I("games.sub_one_fmt") : I("games.sub_fmt"), n_games,
           cores_ok);
  header(I("games.title"), C_APPS, buf);
  games_rail();
  games_light(n);
  if (!n) {
    games_empty(cm);
    hints(hl_cat, 4);
    return;
  }
  row = games_list(idx, n);
  if (game_cat == GC_LUANTI) { /* luanti: worlds, actions, New world box */
    luanti_card_draw(&GAMES[idx[row]], game_in);
    return;
  }
  games_preview(&GAMES[idx[row]]);
  if (game_opts)
    hints(hl_opt, 3);
  else if (game_in)
    hints(hl_list, 4);
  else
    hints(hl_cat, 4);
}

static void games_key(int k) {
  int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
  const struct game_entry *cur =
      (n && game_row[game_cat] < n) ? &GAMES[idx[game_row[game_cat]]] : NULL;
  if (luanti_store_open()) { /* luanti: the store's keys */
    luanti_store_key(k);
    return;
  }
  if (game_cat == GC_LUANTI && game_in && luanti_list_key(k, cur))
    return;
  if (game_opts) {
    if (k == K_UP)
      game_opt_row = (game_opt_row + 2) % 3;
    else if (k == K_DOWN)
      game_opt_row = (game_opt_row + 1) % 3;
    else if (k == K_LEFT || k == K_RIGHT) {
      int step = k == K_RIGHT ? 1 : -1;
      if (game_opt_row == 0)
        game_fresh = !game_fresh;
      else if (game_opt_row == 1)
        game_audio = !game_audio;
      else
        game_aspect = (game_aspect + (step > 0 ? 1 : 2)) % 3;
    } else if (k == K_OK && cur) {
      launch_game_entry(cur);
    }
    return;
  }
  if (!game_in) {
    if (k == K_UP && game_cat > 0)
      game_cat--;
    else if (k == K_DOWN && game_cat < games_cat_shown() - 1)
      game_cat++;
    else if ((k == K_RIGHT || k == K_OK) && n)
      game_in = 1;
    else if (k == K_LEFT)
      go(S_APPS);
    else if (k == K_PLAY) {
      rescan_games();
      say(I("games.rescanned"), C_OK, 1800);
    }
    return;
  }
  if (k == K_UP && game_row[game_cat] > 0)
    game_row[game_cat]--;
  else if (k == K_DOWN && game_row[game_cat] < n - 1)
    game_row[game_cat]++;
  else if (k == K_LEFT)
    game_in = 0;
  else if (k == K_OK && cur)
    launch_game_entry(cur);
  else if (k == K_PLAY && n) {
    editing = EDIT_GAME_FIND;
    kb_open(&editor, 64, 0, !strcmp(opt_lang, "ru"));
  }
}

/* luanti: what luanti_ui.c borrows from this file (Games > Luanti and its store) */
void ui_header(const char *t, uint32_t a, const char *sub) { header(t, a, sub); }
void ui_hints(const char *const *it, int n) { hints(it, n); }
void ui_caps(int x, int y, const char *s, uint32_t c, int f) { caps(x, y, s, c, f); }
void ui_say(const char *m, uint32_t c, int ms) { say(m, c, ms); }
void ui_games_rescan(void) { rescan_games(); }
void ui_launch_game(const struct game_entry *g) { launch_game_entry(g); }
int ui_luanti_row(void) { return game_row[GC_LUANTI]; }
void ui_edit_open(unsigned limit, const char *initial) {
  editing = EDIT_LUANTI;
  kb_open(&editor, limit, 0, !strcmp(opt_lang, "ru"));
  snprintf(editor.value, sizeof(editor.value), "%s", initial ? initial : "");
  editor.cursor = (unsigned)strlen(editor.value);
}
void ui_games_focus(const char *id) {
  int idx[MAX_GAMES], n = games_list_cat(GC_LUANTI, idx, MAX_GAMES);
  for (int i = 0; i < n; i++)
    if (!strcmp(GAMES[idx[i]].id, id)) {
      game_cat = GC_LUANTI;
      game_row[GC_LUANTI] = i;
      game_in = 1;
    }
}
