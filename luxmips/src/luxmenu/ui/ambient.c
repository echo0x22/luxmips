/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Ambient, the test pattern, the source drawer and the quick panel. */

/* ---------------------------------------------------------------- Ambient,
 * test pattern, quick panel */
static const signed char amb_walk[12][2] = {
    {-40, 12}, {-37, 18}, {-30, 22}, {-20, 24}, {-10, 22}, {-3, 18},
    {0, 12},   {-3, 6},   {-10, 2},  {-20, 0},  {-30, 2},  {-37, 6}};

static void ambient_clock_anchor(int *cx, int *dy) {
  int k = smooth(clamp((int)(now_ms() - amb_t) * 256 / AMB_GLIDE, 0, 256));
  *cx = 1216 + amb_walk[amb_prev][0] +
        (amb_walk[amb_pos][0] - amb_walk[amb_prev][0]) * k / 256;
  *dy = amb_walk[amb_prev][1] +
        (amb_walk[amb_pos][1] - amb_walk[amb_prev][1]) * k / 256;
}

static void scene_ambient(void) {
  int cx, dy;
  ambient_clock_anchor(&cx, &dy);
  if (!tr.on)
    g_line2(0, F(548), F(138), F(548), F(2), C_BEAM, 204, 0);
  lens_main(168, 548, 30, 255, 1);
  {
    uint32_t t = now_ms();
    clk_diff_tick(t);
    draw_clock_diffused(FN_C196, cx, 246 + dy, 235, 1, t);
    if (SI.clock_ok && clk_diff.settling == 2)
      g_text(FN_R28, cx, 300 + dy, SI.date, C_DIM, 255, T_RIGHT | T_INK);
  }
}

/* Same one-second sequence as the factory panel test. Finish on the focus grid.
 */
static const uint32_t panel_colours[] = {0x00ff00, 0x0000ff, 0x000000, 0xffffff,
                                         0xffff00, 0x00ffff, 0xff00ff};
static int panel_step = -1;
static uint32_t panel_start;

static void scene_testpat(void) {
  static const uint32_t bars[7] = {0xC0C0C0, 0xC0C000, 0x00C0C0, 0x00C000,
                                   0xC000C0, 0xC00000, 0x0000C0};
  int i;

  if (panel_step >= 0) {
    g_rect(0, 0, SW, SH, panel_colours[panel_step], 255);
    return;
  }
  g_rect(0, 0, SW, SH, 0x101010, 255);
  for (i = 0; i < 7; i++)
    g_rect(160 + i * 137, 120, 160 + (i + 1) * 137, 330, bars[i], 255);
  for (i = 0; i < 11; i++) {
    int v = i * 255 / 10;

    g_rect(160 + i * 87, 360, 160 + (i + 1) * 87, 470,
           (uint32_t)(v << 16 | v << 8 | v), 255);
  }
  for (i = 0; i <= 10; i++)
    g_rect(i * 128 - (i == 10), 0, i * 128 + 1 - (i == 10), SH, 0xE0E0E0, 255);
  for (i = 0; i <= 6; i++)
    g_rect(0, i * 120 - (i == 6), SW, i * 120 + 1 - (i == 6), 0xE0E0E0, 255);
  g_ring(F(640), F(360), F(100), F(2), C_WHITE, 255);
  g_line2(F(600), F(360), F(680), F(360), F(2), C_WHITE, 255, 0);
  g_line2(F(640), F(320), F(640), F(400), F(2), C_WHITE, 255, 0);
  g_text(FN_S22, 640, 560, I("testpat.hint"), C_DIM, 255, T_MID);
}

static int current_source(void) {
  if (return_receiver)
    return !strcmp(return_receiver, "hdmi") ? SOURCE_HDMI : SOURCE_WIRELESS;
  return screen == S_HDMI   ? SOURCE_HDMI
         : screen == S_CAST ? SOURCE_WIRELESS
                            : SOURCE_MAIN;
}

static int source_hit(int x, int y) {
  if (x < 846 || y < 181 || y >= 181 + 84 * SOURCE_COUNT)
    return -1;
  return (y - 181) / 84;
}

static void source_panel(int current, int selected) {
  const char *names[SOURCE_COUNT] = {I("src.main"), I("src.hdmi"),
                                     I("src.wireless")};
  static const char *const icons[] = {"prism", "hdmi", "cast"};
  const char *hl[] = {"OK", I("hint.select"), "BACK", I("hint.cancel")};

  g_hgrad(742, 0, SW, SH, 0x0d0b09, 255, 742, 95);
  g_text(FN_H52, 850, 130, I("src.title"), C_INK, 255, 0);
  for (int i = 0; i < SOURCE_COUNT; i++) {
    int y = 181 + 84 * i, focus = selected == i;
    if (focus) {
      g_plate(826, y, SW, y + 78, C_LUX, 46, 28);
      g_rect(845, y + 19, 848, y + 59, C_AMBER, 255);
    }
    g_icon(icons[i], 100, 19, 883, y + 39, focus ? C_LUX : C_DIM, 255);
    {
      char sfit[64];
      t_fit(focus ? FN_R28B : FN_R28, names[i], 0, 218, sfit, sizeof(sfit));
      g_text(focus ? FN_R28B : FN_R28, 918, y + 49, sfit,
             focus ? C_INK : C_DIM, 255, 0);
    }
    if (i == current)
      g_text(FN_S22, 1232, y + 47, I("src.current"), C_AMBER, 255, T_RIGHT);
  }
  g_hints(hl, 2, 850, 678);
}

void ui_game_key_hint(int pane) {
  const char *format = I("game.key_hint");
  char label[128], fit[128];
  snprintf(label, sizeof(label), !strcmp(format, "game.key_hint") ? "%s in game" : format,
           pane == K_SOURCE ? "INPUT" : "MENU");
  t_fit(FN_S22, label, 0, 305, fit, sizeof(fit));
  const char *hint[] = {"PLAY", fit};
  g_hints(hint, 1, 850, 62);
}

void ui_app_source_draw(int current, int selected) {
  source_panel(current, selected);
}

enum {
  Q_LAMP,
  Q_BRIGHT,
  Q_CONTRAST,
  Q_SATURATION,
  Q_SHARPNESS,
  Q_BALANCE,
  Q_MODE,
  Q_BASS,
  Q_TREBLE,
  Q_ALL,
  Q_ROWS
};

static int quick_hit(int x, int y) {
  if (x < 840 || y < 145 || y >= 145 + 48 * Q_ROWS)
    return -1;
  return (y - 145) / 48;
}

void ui_quick_draw(int selected) {
  static const char *const rkeys[Q_ROWS] = {
      "disp.lamp",     "disp.brightness", "disp.contrast", "disp.saturation",
      "inp.sharpness", "disp.balance",    "snd.mode",      "snd.bass",
      "snd.treble",    "qp.all"};
  const char *hl[] = {"LR", I("hint.adjust"), "BACK", I("common.close")};
  int audio = tone_available();

  g_hgrad(742, 0, SW, SH, 0x0d0b09, 255, 742, 95);
  g_text(FN_H52, 850, 121, I("qp.title"), C_INK, 255, 0);
  for (int row = 0; row < Q_ROWS; row++) {
    int y = 145 + 48 * row, on = selected == row;
    char value[36] = "";
    int available = 1;
    switch (row) {
    case Q_LAMP:
      available = lamp_available();
      snprintf(value, sizeof(value), "%d%%", lamp_level());
      break;
    case Q_BRIGHT:
      available = picture_available();
      snprintf(value, sizeof(value), "%d", picture_brightness());
      break;
    case Q_CONTRAST:
      available = picture_contrast_available();
      snprintf(value, sizeof(value), "%d", picture_contrast());
      break;
    case Q_SATURATION:
      available = picture_saturation_available();
      snprintf(value, sizeof(value), "%d", picture_saturation());
      break;
    case Q_SHARPNESS:
      snprintf(value, sizeof(value), "%d", hdmi_sharpness);
      break;
    case Q_BALANCE:
      available = picture_available();
      snprintf(value, sizeof(value), "%s", wb_label(picture_balance()));
      break;
    case Q_MODE:
      available = audio;
      snprintf(value, sizeof(value), "%s", audio ? snd_mode_label(tone_get(TONE_MODE)) : "");
      break;
    case Q_BASS:
    case Q_TREBLE:
      available = audio;
      snprintf(value, sizeof(value), "%+d",
               audio ? tone_get(row == Q_BASS ? TONE_BASS : TONE_TREBLE) : 0);
      break;
    }
    if (on) {
      g_plate(826, y, SW, y + 45, C_LUX, 46, 28);
      g_rect(845, y + 8, 848, y + 37, C_AMBER, 255);
    }
    {
      char qfit[64];
      int qfn = on ? FN_R28B : FN_R28;
      int maxw = row == Q_ALL ? 330 : 244;
      if (t_width(qfn, I(rkeys[row]), 0) > maxw)
        qfn = on ? FN_L24B : FN_L24;
      t_fit(qfn, I(rkeys[row]), 0, maxw, qfit, sizeof(qfit));
      g_text(qfn, 867, y + 32, qfit,
             available ? (on ? C_INK : C_DIM) : C_MUTE, 255, 0);
    }
    if (row == Q_ALL)
      g_icon("chev", 90, 20, 1220, y + 23, C_LUX, 255);
    else if (available)
      g_text(FN_L24, 1232, y + 32, value, on ? C_LUX : C_DIM, 255, T_RIGHT);
    else
      g_icon("lock", 80, 18, 1220, y + 23, C_MUTE, 255);
  }
  if (selected == Q_SHARPNESS)
    g_text(FN_S22, 867, 641, I("qp.hdmi_only"), C_DIM, 255, 0);
  g_hints(hl, 2, 850, 678);
}
