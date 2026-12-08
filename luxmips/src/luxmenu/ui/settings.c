/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Settings pages: Picture, Menu (languages), Inputs, Sound, System. */

/* ---------------------------------------------------------------- Settings */
static const char *const cat_key[NCAT] = {
    "set.cat.network",   "set.cat.display", "set.cat.sound", "set.cat.inputs",
    "set.cat.interface", "set.cat.system",  "set.cat.about"};
static const char *const cat_icon[NCAT] = {"wifi",     "picture", "sound",
                                           "cast",     "settings","system",
                                           "about"};
static int cat_rows[NCAT] = {1, 7, 6, 7, 4, 5, 0};
static int c_y(int i) { return 192 + i * 60; }
static int set_row_y(int i) { return SET_Y0 + i * SET_PITCH; }
static int snd_row_y(int i) { return 282 + i * 44; }
static int lang_row_y(int slot) { return LANG_Y0 + slot * LANG_PITCH; }
static const int sys_row_y[5] = {220, 276, 332, 442, 498};

static void set_sep(int y, int on) {
  if (!on)
    g_line2(R_X * 16, (y + SET_LINE_DY) * 16, R_END * 16,
            (y + SET_LINE_DY) * 16, F(1.5), C_LINE, 215, 0);
}

static void settings_frame(int row_line) {
  static struct tween tc, trow;
  int i, yl = tween(&tc, c_y(set_cat) + SET_LINE_DY);

  header(I("set.title"), C_SET, NULL);
  for (i = 0; i < NCAT; i++) {
    int on = i == set_cat;
    char cfit[64];

    int app_icon = i == C_INPUTS || i == C_MENU;
    g_icon(cat_icon[i], app_icon ? (on ? 115 : 100) : 110,
           app_icon ? (on ? 23 : 19) : (on ? 22 : 20), 108, c_y(i) - 10,
           on ? C_LUX : C_MUTE, 255);
    t_fit(on ? FN_R28B : FN_R28, I(cat_key[i]), 0, 242, cfit, sizeof(cfit));
    g_text(on ? FN_R28B : FN_R28, 140, c_y(i), cfit,
           on ? (row_line < 0 ? C_INK : C_LUX) : C_DIM, 255, 0);
  }
  if (row_line < 0) {
    int p[4] = {0, yl * 16, 388 * 16, yl * 16};

    trow.init = 0; /* rows: the light starts on the row it lands on */
    g_plate(0, yl - 52, 388, yl, C_LUX, 33, 48);
    g_lightpath(p, 2, 255);
    g_ring(F(397), yl * 16, F(9), F(2.2), C_BEAM, 255);
  } else {
    int p[8];

    row_line = tween(&trow, row_line);
    p[0] = 0;
    p[1] = yl * 16;
    p[2] = 388 * 16;
    p[3] = yl * 16;
    p[4] = 468 * 16;
    p[5] = row_line * 16;
    p[6] = 1216 * 16;
    p[7] = row_line * 16;
    g_plate(R_X - 28, row_line - 52, R_END, row_line, C_LUX, 34, 48);
    g_lightpath(p, 4, 255);
    g_disc(F(388), yl * 16, F(4), C_BEAM, 255);
    g_disc(F(468), row_line * 16, F(4), C_BEAM, 255);
  }
}

static void help(const char *title, const char *text) {
  char tfit[96], bfit[192];
  int maxw = R_END - (R_X + 8);
  t_fit(FN_CAPS, title, T_CAPS, maxw, tfit, sizeof(tfit));
  t_fit(FN_S22, text, 0, maxw, bfit, sizeof(bfit));
  caps(R_X + 8, 594, tfit, C_LUX, 0);
  g_text(FN_S22, R_X + 8, 624, bfit, C_DIM, 255, 0);
}

static void row_label_w(int y, const char *n, int on, int enabled, int maxw) {
  char fit[96];
  int fn = on ? FN_R28B : FN_R28;
  t_fit(fn, n, 0, maxw, fit, sizeof(fit));
  g_text(fn, R_X + 8, y, fit,
         enabled ? (on ? C_INK : C_DIM) : (on ? C_DIM : C_MUTE), 255, 0);
}

static void row_label(int y, const char *n, int on, int enabled) {
  row_label_w(y, n, on, enabled, 440);
}

static void na_value(int y) {
  g_icon("lock", 80, 18, 1200, y - 9, C_MUTE, 255);
  g_text(FN_S22, 1180, y, I("common.na"), C_MUTE, 255, T_RIGHT);
}

enum {
  P_BRIGHT,
  P_CONTRAST,
  P_SATURATION,
  P_BALANCE,
  P_KEYSTONE,
  P_LAMP,
  P_PATTERN,
  P_COUNT
};

static const char *wb_label(int i) {
  static const char *const keys[PIC_BALANCES] = {
      "disp.bal.neutral", "disp.bal.warm", "disp.bal.cool"};
  return I(keys[clamp(i, 0, PIC_BALANCES - 1)]);
}

static void page_picture(int focus) {
  static const char *const rkeys[P_COUNT] = {
      "disp.brightness", "disp.contrast", "disp.saturation", "disp.balance",
      "disp.keystone",   "disp.lamp",     "disp.pattern"};
  static const char *const wkeys[P_COUNT] = {
      "disp.why.brightness", "disp.why.contrast", "disp.why.saturation",
      "disp.why.balance",    "disp.why.keystone", "disp.why.lamp",
      "disp.why.pattern"};
  const char *wb[PIC_BALANCES] = {wb_label(0), wb_label(1), wb_label(2)};
  int available = picture_available();

  for (int i = 0; i < P_COUNT; i++) {
    int y = set_row_y(i), on = i == focus;
    int adjustable = ((i == P_BRIGHT || i == P_BALANCE) && available) ||
                     (i == P_CONTRAST && picture_contrast_available()) ||
                     (i == P_SATURATION && picture_saturation_available()) ||
                     (i == P_KEYSTONE && geometry_available()) ||
                     (i == P_LAMP && lamp_available());

    set_sep(y, on);
    row_label_w(y, I(rkeys[i]), on, adjustable || i == P_PATTERN,
                i == P_PATTERN ? 660 : i == P_BALANCE ? 290 : 278);
    if ((i == P_BRIGHT && available) ||
        (i == P_SATURATION && picture_saturation_available())) {
      char v[12];
      int level = i == P_BRIGHT ? picture_brightness() : picture_saturation();
      snprintf(v, sizeof(v), "%d", level);
      slider(y - 9, level * 256 / 100, v, on, 1);
    } else if (i == P_CONTRAST && picture_contrast_available()) {
      char v[8];
      int level = picture_contrast();
      snprintf(v, sizeof(v), "%d", level);
      slider(y - 9, level * 256 / 100, v, on, 1);
    } else if (i == P_LAMP && lamp_available()) {
      char v[12];
      snprintf(v, sizeof(v), "%d%%", lamp_level());
      slider(y - 9, lamp_level() * 256 / 100, v, on, 0);
    } else if (i == P_KEYSTONE && geometry_available()) {
      char v[12];
      int step = geometry_keystone();
      snprintf(v, sizeof(v), step > 0 ? "+%d" : "%d", step);
      slider(y - 9, (step + KEYSTONE_LIMIT) * 256 / (2 * KEYSTONE_LIMIT), v, on,
             1);
    } else if (i == P_BALANCE && available) {
      choice(y, wb, PIC_BALANCES, picture_balance(), on);
    } else if (i == P_PATTERN) {
      g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
    } else {
      na_value(y);
    }
  }
  if (focus >= 0)
    help(I(rkeys[focus]), (!available && (focus == P_BRIGHT || focus == P_BALANCE))
                              ? I("disp.unavail.color")
                          : focus == P_KEYSTONE && !geometry_available()
                              ? I("disp.unavail.geom")
                          : focus == P_LAMP && !lamp_available()
                              ? I("disp.unavail.lamp")
                              : I(wkeys[focus]));
}

static void picture_key(int row, int k) {
  int b = picture_brightness(), w = picture_balance(),
      delta = k == K_RIGHT ? 1 : -1;
  if (row == P_BRIGHT)
    b = k == K_OK ? 50 : clamp(b + delta * 5, 0, 100);
  else
    w = k == K_OK ? PIC_NEUTRAL : clamp(w + delta, 0, PIC_BALANCES - 1);
  if (picture_set(b, w) < 0)
    say(I("disp.notice.color"), C_MUTE, 2500);
}

static const char menu_pref[] = "/var/lib/luxmips/menu-options";
static const int idle_choices[] = {60000, 300000, 600000, 1800000, 0};
enum { PREF_IDLE, PREF_MORPH, PREF_DRIFT, PREF_CLICKS };

static void menu_prefs_load(void) {
  FILE *f = fopen(sys_path(menu_pref), "r");
  if (!f)
    return;
  int idle, morph, drift, clicks;
  char extra;
  if (fscanf(f, "%d %d %d %d %c", &idle, &morph, &drift, &clicks, &extra) ==
          4 &&
      idle >= 0 && idle <= 86400000 && (unsigned)morph <= 1 &&
      (unsigned)drift <= 1 && (unsigned)clicks <= 1) {
    opt_idle_ms = idle;
    opt_morph = morph;
    opt_drift = drift;
    menu_clicks = clicks;
  }
  fclose(f);
}

static void change_menu_pref(int which, int k) {
  int idle = opt_idle_ms, morph = opt_morph, drift = opt_drift,
      clicks = menu_clicks;
  int step = k == K_LEFT ? -1 : 1;
  if (which == PREF_IDLE) {
    int i = 0, n = sizeof(idle_choices) / sizeof(idle_choices[0]);
    while (i < n && idle_choices[i] != idle)
      i++;
    idle = idle_choices[i == n ? 1 : (i + n + step) % n];
  } else {
    int *value = which == PREF_MORPH ? &morph
               : which == PREF_DRIFT ? &drift
                                     : &clicks;
    *value = k == K_OK ? !*value : k == K_RIGHT;
  }
  char text[64];
  snprintf(text, sizeof(text), "%d %d %d %d\n", idle, morph, drift, clicks);
  if (settings_save_text(menu_pref, text)) {
    say(I("iface.notice.save"), C_WARN, 2500);
    return;
  }
  int old_drift = opt_drift;
  opt_idle_ms = idle;
  opt_morph = morph;
  opt_drift = drift;
  menu_clicks = clicks;
  if (old_drift != opt_drift)
    soft_force();
  crisp_due = 1;
}

static void lang_clamp_scroll(void) {
  int total = i18n_count();
  if (total <= 0) {
    lang_row = lang_off = 0;
    return;
  }
  lang_row = clamp(lang_row, 0, total - 1);
  if (lang_row < lang_off)
    lang_off = lang_row;
  if (lang_row >= lang_off + LANG_VISIBLE)
    lang_off = lang_row - LANG_VISIBLE + 1;
  if (lang_off < 0)
    lang_off = 0;
  if (total > LANG_VISIBLE && lang_off > total - LANG_VISIBLE)
    lang_off = total - LANG_VISIBLE;
  if (total <= LANG_VISIBLE)
    lang_off = 0;
}

static void lang_picker_draw(void) {
  int total = i18n_count(), cur = i18n_current_index();
  lang_clamp_scroll();
  caps(R_X + 8, 176, I("iface.lang.header"), C_LUX, 0);
  g_line2(R_X * 16, 194 * 16, R_END * 16, 194 * 16, F(1.5), C_LINE, 215, 0);
  for (int k = 0; k < LANG_VISIBLE; k++) {
    int i = lang_off + k;
    if (i >= total)
      break;
    const struct i18n_lang *info = i18n_info(i);
    int y = lang_row_y(k), on = i == lang_row, active = i == cur;
    set_sep(y, on);
    if (active)
      g_disc((R_X + 14) * 16, (y - 9) * 16, F(4.2), C_AMBER, 255);
    g_text(on ? FN_R28B : FN_R28, R_X + 32, y, info->name,
           on ? C_INK : active ? C_INK : C_DIM, 255, 0);
    caps(R_END - 8, y - 2, info->code, on ? C_LUX : C_MUTE, T_RIGHT);
  }
  if (lang_off > 0 || lang_off + LANG_VISIBLE < total) {
    char more[48];
    int below = total - (lang_off + LANG_VISIBLE);
    if (below > 0)
      snprintf(more, sizeof(more), I("common.below_fmt"), below);
    else
      snprintf(more, sizeof(more), I("common.above_fmt"), lang_off);
    g_text(FN_S22, R_END - 8, 562, more, C_MUTE, 255, T_RIGHT);
  }
  const struct i18n_lang *sel = i18n_info(lang_row);
  if (sel)
    help(sel->name, I("iface.lang.help"));
}

enum { IF_LANG, IF_IDLE, IF_MORPH, IF_DRIFT, IF_COUNT };

static void page_menu(int focus) {
  if (set_in && lang_pick) {
    lang_picker_draw();
    return;
  }
  static const char *const nkeys[IF_COUNT] = {
      "iface.language", "iface.ambient", "iface.transitions", "iface.motion"};
  static const char *const dkeys[IF_COUNT] = {
      "iface.why.language", "iface.why.ambient", "iface.why.transitions",
      "iface.why.motion"};
  const char *off_on[2] = {I("common.off"), I("common.on")};
  for (int i = 0; i < IF_COUNT; i++) {
    int y = set_row_y(i), on = i == focus;
    set_sep(y, on);
    row_label(y, I(nkeys[i]), on, 1);
    if (i == IF_LANG) {
      g_text(FN_L24, 1176, y, i18n_name(), on ? C_INK : C_DIM, 255, T_RIGHT);
      g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
    } else if (i == IF_IDLE) {
      char value[32];
      if (opt_idle_ms)
        snprintf(value, sizeof(value), I("common.min_fmt"),
                 opt_idle_ms / 60000);
      else
        snprintf(value, sizeof(value), "%s", I("common.never"));
      g_text(FN_L24, 1208, y, value, on ? C_INK : C_DIM, 255, T_RIGHT);
    } else
      choice(y, off_on, 2, i == IF_MORPH ? opt_morph : opt_drift, on);
  }
  if (focus >= 0)
    help(I(nkeys[focus]), I(dkeys[focus]));
}

enum {
  IN_HDMI,
  IN_HDMI_SHARPNESS,
  IN_HDMI_DIRECT,
  IN_CAST,
  IN_BUFFER,
  IN_MIRACAST,
  IN_DLNA
};
static int input_items[IN_DLNA + 1];
static const char *const input_ids[IN_DLNA + 1] = {[IN_MIRACAST] = "miracast",
                                                   [IN_DLNA] = "dlna"};

static void inputs_refresh(void) {
  int n = 0;
  for (int i = IN_HDMI; i <= IN_DLNA; i++) {
    const struct app *a = input_ids[i] ? app_by_id(input_ids[i]) : NULL;
    if (!input_ids[i] || (a && !a->needs_missing))
      input_items[n++] = i;
  }
  cat_rows[C_INPUTS] = n;
  if (set_cat == C_INPUTS && set_row >= n)
    set_row = n - 1;
}

static void page_inputs(int focus) {
  static const char *const nkeys[IN_DLNA + 1] = {
      "inp.hdmi",   "inp.sharpness", "inp.direct", "inp.cast",
      "inp.buffer", "inp.miracast",  "inp.dlna"};
  static const char *const dkeys[IN_DLNA + 1] = {
      "inp.why.hdmi",   "inp.why.sharpness", "inp.why.direct", "inp.why.cast",
      "inp.why.buffer", "inp.why.miracast",  "inp.why.dlna"};
  const char *off_on[2] = {I("common.off"), I("common.on")};
  for (int row = 0; row < cat_rows[C_INPUTS]; row++) {
    int id = input_items[row], on = row == focus, y = set_row_y(row);
    set_sep(y, on);
    row_label_w(y, I(nkeys[id]), on, 1, id == IN_HDMI_SHARPNESS ? 278 : 440);
    if (id == IN_BUFFER)
      g_text(FN_L24, 1208, y, cast_lat_label(SI.cast_latency),
             on ? C_INK : C_DIM, 255, T_RIGHT);
    else if (id == IN_HDMI_DIRECT)
      choice(y, off_on, 2, hdmi_direct, on);
    else if (id == IN_HDMI_SHARPNESS) {
      char value[12];
      snprintf(value, sizeof(value), "%d", hdmi_sharpness);
      slider(y - 9, hdmi_sharpness * 256 / 10, value, on, 1);
    } else
      g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
  }
  if (focus >= 0)
    help(I(nkeys[input_items[focus]]), I(dkeys[input_items[focus]]));
}

enum {
  SND_MODE,
  SND_VOL,
  SND_BASS,
  SND_TREBLE,
  SND_ENHANCE,
  SND_MUTE,
  SND_CLICKS,
  SND_COUNT
};

static const char *snd_mode_label(int mode) {
  return I(tone_mode_key(mode));
}

static void sound_wave_draw(int focus, int have_tone) {
  /* Smooth low/high shelf weights (0..256) and subtle standing wave across 33 pts; with
   * Enhanced sound the players' own response instead (tone_curve, dB * 16: 8/3 px a dB, the
   * shelves' scale) */
  static const int16_t wl[33] = {
      256, 255, 251, 245, 236, 224, 210, 194, 176, 157, 137,
      117,  98,  79,  62,  47,  34,  24,  16,  10,   5,   2,
        1,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0};
  static const int16_t wh[33] = {
        0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
        1,   2,   5,  10,  16,  24,  34,  47,  62,  79,  98,
      117, 137, 157, 176, 194, 210, 224, 236, 245, 251, 256};
  static const int8_t rip[33] = {
        0,  22,  42,  55,  58,  50,  34,  11, -13, -36, -52,
      -58, -54, -40, -18,   6,  30,  48,  57,  56,  44,  24,
        0, -24, -44, -56, -57, -48, -30,  -6,  18,  40,   0};
  static struct tween tw_v, tw_c[33];
  int16_t resp[TONE_CURVE_N];
  int enh = have_tone && !tone_curve(resp);
  int bass_l = have_tone ? tone_get(TONE_BASS) * 16 : 0;
  int treb_l = have_tone ? tone_get(TONE_TREBLE) * 16 : 0;
  int vol_t = tween(&tw_v, SI.muted ? 0 : SI.vol * 8);
  int muted = SI.muted || SI.vol == 0;
  int x0 = R_X + 16, x1 = R_END - 16, cy = 204;
  int pts[66];
  char badge[96];

  /* Top-left: active output / mute state; top-right: preset + dB readout */
  caps(R_X + 8, 162, muted ? I("snd.mute") : I("snd.speaker"),
       muted ? C_MUTE : C_LUX, 0);
  if (have_tone) {
    snprintf(badge, sizeof(badge), "%s  \xc2\xb7  %+d / %+d dB",
             snd_mode_label(tone_get(TONE_MODE)), tone_get(TONE_BASS),
             tone_get(TONE_TREBLE));
    g_text(FN_S22, R_END - 8, 162, badge, muted ? C_MUTE : C_DIM, 255, T_RIGHT);
  }
  /* Subtle 0 dB reference axis */
  g_line2(x0 * 16, cy * 16, x1 * 16, cy * 16, F(1.0), C_LINE, 120, 0);

  for (int k = 0; k < 33; k++) {
    int px = x0 + k * (x1 - x0) / 32;
    int eq = tween(&tw_c[k], enh ? resp[k] / 6 : (bass_l * wl[k] + treb_l * wh[k]) / 1280);
    if (muted)
      eq = eq * 35 / 100;
    int wv = (rip[k] * vol_t) / 2880;
    int py = clamp(cy - eq + wv, 170, 236);
    pts[k * 2] = px * 16;
    pts[k * 2 + 1] = py * 16;
  }
  /* Layered optical glow curve (3 overlapping chunks <= 12 pts each) */
  static const int seg_off[3] = {0, 22, 44};
  static const int seg_n[3] = {12, 12, 11};
  for (int s = 0; s < 3; s++)
    g_line(pts + seg_off[s], seg_n[s], F(7.0), muted ? C_LINE : C_AMBER, muted ? 35 : 58, 0);
  for (int s = 0; s < 3; s++)
    g_line(pts + seg_off[s], seg_n[s], F(3.2), muted ? C_MUTE : C_LUX, muted ? 95 : 155, 0);
  for (int s = 0; s < 3; s++)
    g_line(pts + seg_off[s], seg_n[s], F(1.6), muted ? C_DIM : C_INK, muted ? 160 : 255, 0);

  /* Bass & Treble anchor nodes on the curve */
  int bx = pts[5 * 2], by = pts[5 * 2 + 1];
  int tx = pts[27 * 2], ty = pts[27 * 2 + 1];
  int b_hi = focus == SND_BASS, t_hi = focus == SND_TREBLE;
  if (have_tone) {
    g_disc(bx, by, b_hi ? F(5.5) : F(3.8), muted ? C_MUTE : (b_hi ? C_INK : C_LUX), 255);
    if (b_hi)
      g_ring(bx, by, F(10.0), F(1.4), C_LUX, 180);
    g_disc(tx, ty, t_hi ? F(5.5) : F(3.8), muted ? C_MUTE : (t_hi ? C_INK : C_LUX), 255);
    if (t_hi)
      g_ring(tx, ty, F(10.0), F(1.4), C_LUX, 180);
  }

  /* Frequency scale labels */
  static const char *const freqs[5] = {"60 Hz", "250 Hz", "1 kHz", "4 kHz", "12 kHz"};
  for (int i = 0; i < 5; i++) {
    int fx = x0 + i * (x1 - x0) / 4;
    int fl = i == 0 ? 0 : i == 4 ? T_RIGHT : T_MID;
    g_text(FN_CAPS, fx, 250, freqs[i], C_MUTE, 210, fl);
  }
}

static void page_sound(int focus) {
  static const char *const rkeys[SND_COUNT] = {
      "snd.mode", "snd.volume", "snd.bass", "snd.treble", "snd.enhance", "snd.mute", "snd.clicks"};
  static const char *const wkeys[SND_COUNT] = {
      "snd.why.mode",   "snd.why.volume", "snd.why.bass",
      "snd.why.treble", "snd.why.enhance", "snd.why.mute", "snd.why.clicks"};
  const char *off_on[2] = {I("common.off"), I("common.on")};
  int have_tone = tone_available();

  sound_wave_draw(focus, have_tone);

  for (int i = 0; i < SND_COUNT; i++) {
    int y = snd_row_y(i), on = i == focus;
    int is_tone = (i == SND_MODE || i == SND_BASS || i == SND_TREBLE);
    char value[16];
    if (!on)
      g_line2(R_X * 16, (y + 18) * 16, R_END * 16, (y + 18) * 16, F(1.5),
              C_LINE, 215, 0);
    row_label_w(y, I(rkeys[i]), on, !is_tone || have_tone,
                (i == SND_VOL || i == SND_BASS || i == SND_TREBLE) ? 278 : 340);
    if (i == SND_VOL) {
      snprintf(value, sizeof(value), "%d", SI.vol);
      slider(y - 9, SI.vol * 256 / 30, value, on, 0);
    } else if (i == SND_ENHANCE) {	/* off / on / night (luxsound.h: dsp 0, 1, 2) */
      const char *modes[3] = {I("common.off"), I("common.on"), I("snd.night")};
      choice(y, modes, 3, sound_enhance_get(), on);
    } else if (i == SND_MUTE || i == SND_CLICKS) {
      choice(y, off_on, 2, i == SND_MUTE ? SI.muted : menu_clicks, on);
    } else if (!have_tone) {
      na_value(y);
    } else if (i == SND_MODE) {
      int m = tone_get(TONE_MODE), nm = tone_mode_count();
      const char *lbl = snd_mode_label(m);
      g_icon("chev-l", 70, 20, 944, y - 9, on ? C_LUX : C_DIM, 255);
      g_text(on ? FN_R28B : FN_L24, 1074, y, lbl, on ? C_INK : C_DIM, 255, T_MID);
      g_icon("chev", 70, 20, 1204, y - 9, on ? C_LUX : C_DIM, 255);
      for (int d = 0; d < nm; d++) {
        int dx = 1074 - (nm - 1) * 7 + d * 14;
        g_disc(dx * 16, (y + 11) * 16, d == m ? F(2.8) : F(1.8),
               d == m ? (on ? C_LUX : C_DIM) : C_LINE, 255);
      }
    } else {
      int level = tone_get(i == SND_BASS ? TONE_BASS : TONE_TREBLE);
      snprintf(value, sizeof(value), "%+d", level);
      slider(y - 9, (level + 10) * 256 / 20, value, on, 1);
    }
  }
  if (focus >= 0) {
    int is_tone = (focus == SND_MODE || focus == SND_BASS || focus == SND_TREBLE);
    help(I(rkeys[focus]),
         is_tone && !have_tone ? I("snd.unavail.tone") : I(wkeys[focus]));
  }
}

static void kver_short(const char *k, char *o, size_t cap) {
  const char *p = strstr(k, "-vf320-");

  if (p)
    snprintf(o, cap, "%.*s \xc2\xb7 %s", (int)(p - k), k, p + 7);
  else
    snprintf(o, cap, "%s", k);
}

static void page_system(int focus) {
  static const char *const bkeys[3] = {"sys.luxmips", "sys.prev_kernel",
                                       "sys.vendor"};
  static const char *const pkeys[2] = {"sys.restart", "sys.poweroff"};
  char v[3][64], buf[160];
  int i, chosen = -1;

  caps(R_X + 8, 176, I("sys.sec.boot"), C_MUTE, 0);
  caps(R_X + 8, 398, I("sys.sec.power"), C_MUTE, 0);
  if (!strcmp(SI.boot.next, "linux"))
    chosen = 0;
  else if (!strcmp(SI.boot.next, "linux-previous"))
    chosen = 1;
  else if (!strcmp(SI.boot.next, "hcrtos"))
    chosen = 2;
  kver_short(SI.boot.current_version[0] ? SI.boot.current_version : SI.kernel,
             v[0], sizeof(v[0]));
  if (SI.boot.previous_ok)
    kver_short(SI.boot.previous_version[0] ? SI.boot.previous_version
                                           : I("sys.installed"),
               v[1], sizeof(v[1]));
  else if (SI.boot.state == BOOT_READY)
    snprintf(v[1], sizeof(v[1]), "%s", I("sys.none_vfboot"));
  else
    snprintf(v[1], sizeof(v[1]), "%s", I("common.unknown"));
  snprintf(v[2], sizeof(v[2]), "HCRTOS");
  for (i = 0; i < 3; i++) {
    int y = sys_row_y[i], on = i == focus, cur = i == chosen;

    set_sep(y, on);
    g_ring((R_X + 20) * 16, (y - 10) * 16, F(9), F(2), cur ? C_AMBER : C_DIM,
           255);
    if (cur)
      g_disc((R_X + 20) * 16, (y - 10) * 16, F(4), C_AMBER, 255);
    g_text(on ? FN_R28B : FN_R28, R_X + 48, y, I(bkeys[i]), on ? C_INK : C_DIM,
           255, 0);
    if (i == 2)
      hold_ring(y, on), g_text(FN_M22, 1172, y, v[i],
                               on || cur ? C_DIM : C_MUTE, 255, T_RIGHT);
    else
      g_text(FN_M22, 1208, y, v[i], on || cur ? C_DIM : C_MUTE, 255, T_RIGHT);
  }
  for (i = 0; i < 2; i++) {
    int y = sys_row_y[3 + i], on = 3 + i == focus;

    set_sep(y, on);
    row_label(y, I(pkeys[i]), on, 1);
    hold_ring(y, on);
  }
  if (focus < 0)
    return;
  if (focus < 3 && SI.boot.state == BOOT_READING)
    help(I("sys.sec.boot"), I("sys.why.reading"));
  else if (focus < 3 && SI.boot.state == BOOT_FAILED)
    help(I("sys.sec.boot"), I("sys.why.failed"));
  else
    switch (focus) {
    case 0:
      help(I("sys.luxmips"), I("sys.why.luxmips"));
      break;
    case 1:
      snprintf(buf, sizeof(buf), I("sys.why.prev"),
               SI.boot.previous_ok && SI.boot.previous_version[0]
                   ? SI.boot.previous_version
                   : "vmlinux.uImage.prev");
      help(I("sys.prev_kernel"), buf);
      break;
    case 2:
      help(I("sys.vendor"), I("sys.why.vendor"));
      break;
    case 3:
      help(I("sys.restart"), I("sys.why.restart"));
      break;
    case 4:
      help(I("sys.poweroff"), I("sys.why.poweroff"));
      break;
    }
}

/* About's swarm moves rows while it rebuilds them: per row label shift and
 * alpha, value alpha and rise */
static int egg_ldx[8], egg_la[8] = {255, 255, 255, 255, 255, 255, 255, 255},
                       egg_va[8] = {255, 255, 255, 255, 255, 255, 255, 255},
                       egg_vdy[8];

static void kv_rows(const char *const (*rows)[4], int n, int y0, int pitch) {
  int kx = R_X + 8, vx = 0, v2 = 0, k2 = 900, i;
  char buf[96];

  for (i = 0; i < n; i++) {
    int w = t_width(FN_S22, rows[i][0], 0);

    if (w > vx)
      vx = w;
    if (rows[i][2] && (w = t_width(FN_S22, rows[i][2], 0)) > v2)
      v2 = w;
  }
  vx += kx + 26;
  v2 += k2 + 18;
  for (i = 0; i < n; i++) {
    int y = y0 + i * pitch, la = i < 8 ? egg_la[i] : 255,
        va = i < 8 ? egg_va[i] : 255;
    int ldx = i < 8 ? egg_ldx[i] : 0,
        vy = y + (i < 8 ? egg_vdy[i] : 0); /* Particle swarm rendered on the About page. */

    g_text(FN_S22, kx + ldx, y, rows[i][0], C_MUTE, la, 0);
    t_fit(FN_M22, rows[i][1], 0, (rows[i][2] ? k2 - 10 : R_END) - vx, buf,
          sizeof(buf));
    g_text(FN_M22, vx, vy, buf, C_INK, va, 0);
    if (rows[i][2]) {
      g_text(FN_S22, k2 + ldx, y, rows[i][2], C_MUTE, la, 0);
      t_fit(FN_M22, rows[i][3], 0, R_END - v2, buf, sizeof(buf));
      g_text(FN_M22, v2, vy, buf, C_INK, va, 0);
    }
    g_line2(R_X * 16, (vy + 15) * 16, R_END * 16, (vy + 15) * 16, F(1), C_LINE,
            204 * va / 255, 0);
  }
}
