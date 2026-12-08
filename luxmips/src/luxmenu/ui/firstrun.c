/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * first run: language and the legal notice. */

/* ---------------------------------------------------------------- First-run & Legal */
static const char disclaimer_pref[] = "/var/lib/luxmips/disclaimer";
enum { FR_LANG, FR_DISCLAIMER };
#define FR_LANG_VIS 7
static int fr_pending, fr_step, fr_from_settings, fr_row, fr_off;

static int first_run_needed(void) {
  if (opt_firstrun)
    return 1;
  return access(sys_path(disclaimer_pref), F_OK) != 0 &&
         access(sys_path("/var/lib/luxmips/lang"), F_OK) != 0;
}

static void fr_clamp_scroll(void) {
  int total = i18n_count();
  if (total <= 0) {
    fr_row = fr_off = 0;
    return;
  }
  fr_row = clamp(fr_row, 0, total - 1);
  if (fr_row < fr_off)
    fr_off = fr_row;
  if (fr_row >= fr_off + FR_LANG_VIS)
    fr_off = fr_row - FR_LANG_VIS + 1;
  if (fr_off > total - FR_LANG_VIS)
    fr_off = total - FR_LANG_VIS;
  if (fr_off < 0)
    fr_off = 0;
}

static int draw_wrapped(int fn, int x, int y, int max_w, int line_h,
                        const char *text, uint32_t col) {
  const char *p = text;
  char line[256];

  while (*p) {
    while (*p == ' ')
      p++;
    if (!*p)
      break;
    const char *start = p, *fit_end = p;
    while (*p && *p != '\n') {
      const char *w_end = p;
      while (*w_end && *w_end != ' ' && *w_end != '\n')
        w_end++;
      size_t len = (size_t)(w_end - start);
      if (len >= sizeof(line))
        len = sizeof(line) - 1;
      memcpy(line, start, len);
      line[len] = 0;
      if (fit_end > start && t_width(fn, line, 0) > max_w)
        break;
      fit_end = w_end;
      p = w_end;
      while (*p == ' ')
        p++;
    }
    size_t len = (size_t)(fit_end - start);
    if (len >= sizeof(line))
      len = sizeof(line) - 1;
    memcpy(line, start, len);
    line[len] = 0;
    g_text(fn, x, y, line, col, 255, 0);
    y += line_h;
    if (*p == '\n')
      p++;
  }
  return y;
}

static void scene_firstrun(void) {
  if (fr_step == FR_LANG) {
    const char *hl[] = {"UD", I("hint.language"), "OK", I("firstrun.continue")};
    int total = i18n_count(), cur = i18n_current_index();
    const int x0 = 160, x1 = 1120, y0 = 216, pitch = 54;

    fr_clamp_scroll();
    header(I("firstrun.title"), C_SET, I("firstrun.lang_sub"));
    g_line2(x0 * 16, 174 * 16, x1 * 16, 174 * 16, F(1.5), C_LINE, 215, 0);
    for (int k = 0; k < FR_LANG_VIS; k++) {
      int i = fr_off + k;
      if (i >= total)
        break;
      const struct i18n_lang *info = i18n_info(i);
      int y = y0 + k * pitch, on = i == fr_row, active = i == cur;
      if (on) {
        g_rrect(x0, y - 34, x1, y + 14, 14, 0, 0x1A1E28, 225);
        g_rrect(x0, y - 34, x1, y + 14, 14, F(1.4), C_AMBER, 210);
      } else {
        g_line2(x0 * 16, (y + 18) * 16, x1 * 16, (y + 18) * 16, F(1.2), C_LINE,
                160, 0);
      }
      if (active)
        g_disc((x0 + 20) * 16, (y - 9) * 16, F(4.5), C_AMBER, 255);
      g_text(on ? FN_R28B : FN_R28, x0 + 42, y, info->name,
             on ? C_INK : active ? C_INK : C_DIM, 255, 0);
      caps(x1 - 18, y - 2, info->code, on ? C_LUX : C_MUTE, T_RIGHT);
    }
    if (fr_off > 0 || fr_off + FR_LANG_VIS < total) {
      char more[48];
      int below = total - (fr_off + FR_LANG_VIS);
      if (below > 0)
        snprintf(more, sizeof(more), I("common.below_fmt"), below);
      else
        snprintf(more, sizeof(more), I("common.above_fmt"), fr_off);
      g_text(FN_S22, x1 - 12, y0 + FR_LANG_VIS * pitch + 6, more, C_MUTE, 255,
             T_RIGHT);
    }
    hints(hl, 2);
    return;
  }

  /* FR_DISCLAIMER */
  const char *ok_lbl = I(fr_from_settings ? "common.close" : "legal.accept");
  const char *hl[] = {"OK", ok_lbl, "BACK", I("common.back")};
  static const char *const pkeys[5] = {"legal.p1", "legal.p2", "legal.p3",
                                       "legal.p4", "legal.p5"};
  int y = 186;

  header(I("legal.title"), C_SET, I("legal.sub"));
  for (int i = 0; i < 5; i++) {
    y = draw_wrapped(FN_L24, 96, y, 1088, 30, I(pkeys[i]),
                     i == 0 ? C_INK : C_DIM);
    y += 12;
  }
  {
    int bx0 = 96, by0 = 556, by1 = 610;
    int lw = t_width(FN_R28B, ok_lbl, 0);
    int bw = lw + 64;
    if (bw < 220)
      bw = 220;
    g_rrect(bx0, by0, bx0 + bw, by1, 27, 0, 0x1D222E, 240);
    g_rrect(bx0, by0, bx0 + bw, by1, 27, F(1.8), C_AMBER, 240);
    g_text(FN_R28B, bx0 + (bw - lw) / 2, by0 + 37, ok_lbl, C_INK, 255, 0);
  }
  hints(hl, 2);
}

static void firstrun_key(int k) {
  if (fr_step == FR_LANG) {
    int total = i18n_count();
    if (k == K_UP && fr_row > 0) {
      fr_row--;
      fr_clamp_scroll();
    } else if (k == K_DOWN && fr_row < total - 1) {
      fr_row++;
      fr_clamp_scroll();
    } else if ((k == K_OK || k == K_RIGHT) && total > 0) {
      const struct i18n_lang *info = i18n_info(fr_row);
      if (info)
        i18n_set(info->code, 0); /* live in-memory until disclaimer accepted */
      fr_step = FR_DISCLAIMER;
      ui_full_redraw();
    }
    return;
  }
  if (k == K_OK) {
    if (fr_from_settings) {
      fr_from_settings = 0;
      go(S_SETTINGS);
      return;
    }
    i18n_set(i18n_code(), 1);
    settings_save_text(disclaimer_pref, "1\n");
    fr_pending = 0;
    sys_poll_fast(1);
    apps_scan(opt_lang);
    games_scan(opt_lang);
    apps_rail = clamp(apps_rail, 0, n_rails ? n_rails - 1 : 0);
    apps_page = apps_rail / 3;
    inputs_refresh();
    go_home();
  } else if (k == K_LEFT) {
    if (fr_from_settings) {
      fr_from_settings = 0;
      go(S_SETTINGS);
    } else {
      fr_step = FR_LANG;
      ui_full_redraw();
    }
  }
}
