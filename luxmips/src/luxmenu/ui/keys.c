/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * keys: Settings, Media, the editor, BACK, the quick panel, ui_key(). */

/* About: five OKs in a row on its category start the secret */
static void about_egg_count(void) {
  uint32_t t = now_ms();

  egg_n = t - egg_last < 700 ? egg_n + 1 : 1;
  egg_last = t;
  if (egg_n >= 5 && !about_egg_on()) {
    egg_t0 = t;
    sys_play(SOUND_EGG, "/usr/share/luxmips/egg.wav"); /* its quiet clicks */
    egg_n = 0;
  }
}

/* the list of categories (nothing open yet) */
static void categories_key(int k, int nr) {
  switch (k) {
  case K_UP:
    if (set_cat > 0) {
      set_cat--;
      set_row = 0;
    }
    break;
  case K_DOWN:
    if (set_cat < NCAT - 1) {
      set_cat++;
      set_row = 0;
    }
    break;
  case K_PLAY:
    if (set_cat == C_WIFI && !wifi_busy)
      wifi_scan_start();
    else if (set_cat == C_ABOUT) {
      fr_step = FR_DISCLAIMER;
      fr_from_settings = 1;
      go(S_FIRSTRUN);
    }
    break;
  case K_RIGHT:
  case K_OK:
    if (nr) {
      set_in = 1;
      set_row = 0;
      lang_pick = 0;
    }
    if (set_cat == C_WIFI) {
      wifi_view = W_LIST;
      wifi_row = 0;
      wifi_off = 0;
      close_editor();
      if (!wifi_busy &&
          (!wifi_last_scan_ms || now_ms() - wifi_last_scan_ms > 15000u))
        wifi_scan_start();
    }
    break;
  }
  if (set_cat == C_SYSTEM &&
      (SI.boot.state == BOOT_UNKNOWN || SI.boot.state == BOOT_FAILED))
    sys_read_boot();
  if (set_cat == C_WIFI)
    wifi_maybe_autoscan();
}

/* Settings > Menu > Language: the picker */
static void language_key(int k) {
  int total = i18n_count();
  if (k == K_UP && lang_row > 0) {
    lang_row--;
    lang_clamp_scroll();
  } else if (k == K_DOWN && lang_row < total - 1) {
    lang_row++;
    lang_clamp_scroll();
  } else if (k == K_LEFT) {
    lang_pick = 0;
  } else if (k == K_OK && total > 0) {
    const struct i18n_lang *info = i18n_info(lang_row);
    if (info && i18n_set(info->code, 1) == 0) {
      sys_poll_fast(1);
      apps_scan(opt_lang);
      /* the rails are rebuilt: fewer of them (an app was removed meanwhile)
       * must not leave the focus on a stale one */
      apps_rail = clamp(apps_rail, 0, n_rails ? n_rails - 1 : 0);
      apps_page = apps_rail / 3;
      inputs_refresh();
      ui_full_redraw();
    }
  }
}

/* Settings > Menu: the language row opens the picker, the others change */
static int menu_page_key(int k) {
  if (set_row == IF_LANG) {
    if (k == K_OK || k == K_RIGHT) {
      lang_pick = 1;
      lang_row = i18n_current_index();
      lang_clamp_scroll();
      return 1;
    }
    if (k == K_LEFT) {
      set_in = 0;
      return 1;
    }
    return 1;
  }
  if (k == K_LEFT || k == K_RIGHT || k == K_OK) {
    change_menu_pref(set_row == IF_IDLE    ? PREF_IDLE
                     : set_row == IF_MORPH ? PREF_MORPH
                                           : PREF_DRIFT,
                     k);
    return 1;
  }
  return 0;
}

/* Settings > Sound: clicks, mode, bass, treble, volume, mute */
static int sound_page_key(int k) {
  if (set_cat == C_SOUND && set_row == SND_CLICKS &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    change_menu_pref(PREF_CLICKS, k);
    return 1;
  }
  if (set_cat == C_SOUND &&
      (set_row == SND_MODE || set_row == SND_BASS || set_row == SND_TREBLE) &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int tr_id = set_row == SND_MODE   ? TONE_MODE
                : set_row == SND_BASS ? TONE_BASS
                                      : TONE_TREBLE;
    if (tone_change(tr_id, k) < 0)
      say(I("snd.notice.fail"), C_WARN, 2200);
    else if (!SI.muted && SI.vol > 0)
      ui_sfx(SFX_VOL);
    return 1;
  }
  if (set_cat == C_SOUND && set_row == SND_VOL &&
      (k == K_LEFT || k == K_RIGHT)) {
    if (!sys_volume_key(k == K_RIGHT ? K_VOLUP : K_VOLDOWN))
      ui_sfx(SFX_BUMP);
    else
      ui_sfx(SFX_VOL);
    return 1;
  }
  if (set_cat == C_SOUND && set_row == SND_ENHANCE &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int m = sound_enhance_get();	/* off, on, night */
    sound_enhance_set(k == K_LEFT ? (m > 0 ? m - 1 : 0) : k == K_RIGHT ? (m < 2 ? m + 1 : 2) : (m + 1) % 3);
    return 1;
  }
  if (set_cat == C_SOUND && set_row == SND_MUTE &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    sys_volume_key(K_MUTE);
    if (!SI.muted && SI.vol > 0)
      ui_sfx(SFX_VOL);
    return 1;
  }
  return 0;
}

/* Settings > Inputs: HDMI sharpness and direct mode, the cast buffer, and OK
 * opens a source (from an app's overlay: asks the menu to switch) */
static int inputs_page_key(int k) {
  int id = input_items[set_row];
  if (id == IN_HDMI_SHARPNESS && (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    change_hdmi_sharpness(k);
    return 1;
  }
  if (id == IN_HDMI_DIRECT && (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int value = k == K_OK ? !hdmi_direct : k == K_RIGHT;
    if (settings_save_text(hdmi_pref, value ? "1\n" : "0\n"))
      say(I("inp.notice.direct"), C_WARN, 2500);
    else {
      hdmi_direct = value;
      hdmi_mirror_vfboot(value);
    }
    return 1;
  }
  if (id == IN_BUFFER && (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    if (sys_cast_latency(k == K_LEFT ? -1 : 1))
      say(I("inp.notice.buffer"), C_WARN, 2500);
    return 1;
  }
  if (k == K_OK) {
    if (app_settings.active) {
      if (id == IN_HDMI || id == IN_CAST) {
        ctl_system_key = K_SOURCE;
        ctl_source_choice = id == IN_HDMI ? SOURCE_HDMI : SOURCE_WIRELESS;
      } else if (input_ids[id]) {
        snprintf(ctl_launch, sizeof(ctl_launch), "%s", input_ids[id]);
      } else
        return 1;
      app_settings.done = 2;
      return 1;
    }
    return_receiver = NULL;
    if (id == IN_HDMI || id == IN_CAST)
      go(id == IN_HDMI ? S_HDMI : S_CAST);
    else {
      const struct app *a = app_by_id(input_ids[id]);
      if (a && !a->needs_missing)
        run_app(a);
    }
    return 1;
  }
  return 0;
}

/* Settings > Picture: contrast, saturation, lamp, keystone, brightness and
 * colour balance */
static int picture_page_key(int k) {
  if (set_cat == C_PICTURE && set_row == P_CONTRAST &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    if (picture_set_contrast(
            k == K_OK ? 50
                      : clamp(picture_contrast() + (k == K_RIGHT ? 5 : -5), 0,
                              100)))
      say(I("disp.notice.contrast"), C_WARN, 2500);
    return 1;
  }
  if (set_cat == C_PICTURE && set_row == P_SATURATION &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int level =
        k == K_OK
            ? 50
            : clamp(picture_saturation() + (k == K_RIGHT ? 5 : -5), 0, 100);
    if (picture_set_saturation(level) < 0)
      say(I("disp.notice.color"), C_MUTE, 2500);
    return 1;
  }
  if (set_cat == C_PICTURE && set_row == P_LAMP &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int value =
        k == K_OK
            ? 100
            : clamp(lamp_level() + (k == K_RIGHT ? LAMP_STEP : -LAMP_STEP),
                    LAMP_MIN, 100);
    if (lamp_set(value) < 0)
      say(I("disp.notice.lamp"), C_MUTE, 2500);
    return 1;
  }
  if (set_cat == C_PICTURE && set_row == P_KEYSTONE &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    int value = k == K_OK ? 0
                          : clamp(geometry_keystone() + (k == K_RIGHT ? 1 : -1),
                                  -KEYSTONE_LIMIT, KEYSTONE_LIMIT);
    if (geometry_set(value) < 0)
      say(I("disp.notice.geom"), C_MUTE, 2500);
    return 1;
  }
  if (set_cat == C_PICTURE && (set_row == P_BRIGHT || set_row == P_BALANCE) &&
      (k == K_LEFT || k == K_RIGHT || k == K_OK)) {
    picture_key(set_row, k);
    return 1;
  }
  return 0;
}

static void settings_key(int k) {
  int nr = cat_rows[set_cat];

  if (!set_in && k == K_OK && set_cat == C_ABOUT)
    about_egg_count();
  if (!set_in) {
    categories_key(k, nr);
    return;
  }
  if (set_cat == C_WIFI) {
    wifi_setup_key(k);
    return;
  }
  if (set_cat == C_MENU && lang_pick) {
    language_key(k);
    return;
  }
  switch (k) { /* up and down move between the rows of any page */
  case K_UP:
    if (set_row > 0)
      set_row--;
    return;
  case K_DOWN:
    if (set_row < nr - 1)
      set_row++;
    return;
  }
  if ((set_cat == C_MENU && menu_page_key(k)) ||
      (set_cat == C_SOUND && sound_page_key(k)) ||
      (set_cat == C_INPUTS && inputs_page_key(k)) ||
      (set_cat == C_PICTURE && picture_page_key(k)))
    return;
  if (k == K_LEFT) {
    set_in = 0;
    return;
  }
  if (k != K_OK)
    return;
  switch (set_cat) {
  case C_PICTURE:
    if (set_row == P_PATTERN) {
      panel_step = -1;
      go(S_TESTPAT);
    } else
      say(I("common.na"), C_MUTE, 3000);
    break;
  case C_SYSTEM:
    if (set_row < 2)
      boot_choose(set_row);
    break;
  }
}

/* luxplay (hardware H.264 + AAC on the video plane) plays MP4/M4V/MOV */
static int playable(const struct mfile *m) {
  const char *e = strrchr(m->name, '.');

  return m->kind == MS_VIDEO && e &&
         (!strcasecmp(e, ".mp4") || !strcasecmp(e, ".m4v") ||
          !strcasecmp(e, ".mov")) &&
         !access(sys_path("/usr/local/bin/luxplay"), X_OK);
}

static void play_file(const struct mfile *m) {
  char path[PATH_MAX];
  struct app a = {.exec = "/usr/local/bin/luxplay", .media_arg = path};

  snprintf(a.name, sizeof(a.name), "%s", m->name);
  media_path(m, path, sizeof(path));
  a.remote = 1; /* it reads the remote itself (OK pause, BACK stop) */
  run_app(&a);
}

static void media_key(int k) {
  if (fe_photo_open) {
    fe_photo_key(k);
    return;
  }
  if (fe_aud_open) {
    fe_aud_key(k);
    return;
  }
  if (fe_text_open) {
    int per = fe_text_hud ? 16 : 20;
    int max_top = fe_text_nlines > per ? fe_text_nlines - per : 0;
    if (k == K_UP && fe_text_top > 0)
      fe_text_top--;
    else if (k == K_DOWN && fe_text_top < max_top)
      fe_text_top++;
    else if (k == K_LEFT)
      fe_text_top = fe_text_top > per ? fe_text_top - per : 0;
    else if (k == K_RIGHT)
      fe_text_top = fe_text_top + per < max_top ? fe_text_top + per : max_top;
    else if (k == K_OK || k == K_PLAY)
      fe_text_hud = !fe_text_hud;
    return;
  }
  if (fe_act_open) {
    switch (k) {
    case K_UP:
      if (fe_act_row > 0) { fe_act_row--; fe_del_confirm = 0; }
      break;
    case K_DOWN:
      if (fe_act_row < fe_act_n - 1) { fe_act_row++; fe_del_confirm = 0; }
      break;
    case K_LEFT:
      fe_act_open = 0;
      fe_del_confirm = 0;
      break;
    case K_OK:
      fe_run_action();
      break;
    }
    return;
  }
  if (!fe_in) {
    switch (k) {
    case K_UP:
      if (fe_place > 0)
        fe_select_place(fe_place - 1);
      break;
    case K_DOWN:
      if (fe_place < fe_nplaces - 1)
        fe_select_place(fe_place + 1);
      break;
    case K_RIGHT:
    case K_OK:
      if (fe_count > 0)
        fe_in = 1;
      else if (fe_nplaces > 0 && fe_places[fe_place].kind == FE_MTP && fe_places[fe_place].locked) {
        say(I("fe.scanning"), C_MEDIA, 1500);
        fe_scan_places(1);
        fe_select_place(fe_place);
      }
      break;
    case K_LEFT:
      go_home();
      break;
    case K_PLAY:
      say(I("fe.scanning"), C_MEDIA, 1500);
      fe_scan_places(1);
      fe_select_place(fe_place);
      break;
    }
    return;
  }
  switch (k) {
  case K_UP:
    if (fe_row > 0)
      fe_row--;
    break;
  case K_DOWN:
    if (fe_row < fe_count - 1)
      fe_row++;
    break;
  case K_LEFT:
    if (!fe_go_up())
      fe_in = 0;
    break;
  case K_RIGHT:
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count) {
      if (fe_entries[fe_row].type == FT_DIR)
        fe_enter_dir(fe_row);
      else
        fe_open_actions();
    }
    break;
  case K_PLAY:
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count) {
      const struct fe_entry *e = &fe_entries[fe_row];
      if (e->type == FT_PHOTO && fe_photo_viewable(e->name)) {
        fe_open_photo(fe_row);
        slide_running = 1;
        slide_tick = now_ms();
      } else if (e->type == FT_AUDIO && fe_audio_playable(e->name)) {
        fe_open_audio(fe_row, 0);
      } else {
        char keep[192] = "";
        snprintf(keep, sizeof(keep), "%s", e->name);
        fe_sort = (fe_sort + 1) % FSORT_COUNT;
        fe_apply_view(keep);
      }
    }
    break;
  case K_OK:
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count)
      fe_open_current(fe_row);
    break;
  }
}

/* The editor enters ASCII and Cyrillic; match both regardless of case in the C
 * locale. */
static unsigned search_letter(const unsigned char **p) {
  unsigned c = *(*p)++;
  if (c >= 'A' && c <= 'Z')
    return c + 32;
  if ((c == 0xd0 || c == 0xd1) && (**p & 0xc0) == 0x80) {
    c = ((c & 31) << 6) | (*(*p)++ & 63);
    if (c >= 0x410 && c <= 0x42f)
      c += 32;
    if (c == 0x401)
      c = 0x451;
  }
  return c;
}
static int name_contains(const char *name, const char *text) {
  for (; *name; name++) {
    const unsigned char *p = (const unsigned char *)name,
                        *q = (const unsigned char *)text;
    while (*p && *q && search_letter(&p) == search_letter(&q)) {
      if (!*q)
        return 1;
    }
  }
  return 0;
}
static void editor_key(int key) {
  int action = kb_key(&editor, key, now_ms());
  if (action == KB_EDIT) {
    if (editing == EDIT_PASSWORD)
      wifi_message[0] = 0;
    else
      find_error[0] = 0;
  } else if (action == KB_SUBMIT) {
    if (editing == EDIT_PASSWORD) {
      if (wifi_join_start(wifi_row, editor.value, wifi_replace))
        close_editor();
    } else if (editing == EDIT_LUANTI) { /* luanti */
      if (luanti_edit_submit(editor.value, find_error, sizeof(find_error)))
        close_editor();
    } else if (editing == EDIT_GAME_FIND) {
      int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
      for (int i = 0; i < n; i++)
        if (name_contains(GAMES[idx[i]].name, editor.value)) {
          game_row[game_cat] = i;
          game_in = 1;
          close_editor();
          return;
        }
      snprintf(find_error, sizeof(find_error), "%s", I("kb.no_match"));
    } else if (editing == EDIT_MKDIR) {
      if (fe_do_mkdir(editor.value))
        close_editor();
      else
        snprintf(find_error, sizeof(find_error), "%s", I("fe.err.mkdir"));
    } else if (editing == EDIT_RENAME) {
      if (fe_do_rename(editor.value))
        close_editor();
      else
        snprintf(find_error, sizeof(find_error), "%s", I("fe.err.rename"));
    } else {
      for (int i = 0; i < fe_count; i++)
        if (name_contains(fe_entries[i].name, editor.value)) {
          fe_row = i;
          fe_in = 1;
          close_editor();
          return;
        }
      snprintf(find_error, sizeof(find_error), "%s", I("kb.no_match"));
    }
  }
}

static void short_back(void) {
  switch (screen) {
  case S_CAST:
    if (cast_view != 0) {
      if (cast_bg_asking() && cast_bg_pid > 0) {
        kill(cast_bg_pid, SIGUSR2);
      } else {
        cast_bg_stop();
        cast_view = 0;
        cast_view_t0 = now_ms() ? now_ms() : 1;
      }
      break;
    }
    cast_bg_stop();
    /* fall through */
  case S_HDMI:
    if (input_from_settings)
      go(S_SETTINGS);
    else
      go_home();
    break;
  case S_HOME:
    ambient_now();
    break;
  case S_SETTINGS:
    if (set_cat == C_MENU && set_in && lang_pick) {
      lang_pick = 0;
    } else if (set_cat == C_WIFI && set_in && wifi_view != W_LIST) {
      wifi_view = W_LIST;
      close_editor();
    } else if (set_cat == C_WIFI && set_in && wifi_busy) {
      wifi_cancel();
      set_in = 0;
    } else if (set_in)
      set_in = 0;
    else if (app_settings.active)
      app_settings.done = 1;
    else if (return_receiver)
      resume_receiver();
    else
      go_home();
    break;
  case S_GAMES:
    if (luanti_back()) /* luanti: store, card, New world box */
      break;
    if (game_opts)
      game_opts = 0;
    else if (game_in)
      game_in = 0;
    else
      go(S_APPS);
    break;
  case S_MEDIA:
    if (fe_photo_open && fe_photo_key(K_BACK))
      ; /* BACK left the picture's options or moving */
    else if (fe_photo_open)
      close_photo();
    else if (fe_aud_open && fe_aud_key(K_BACK))
      ; /* BACK closed the player's options */
    else if (fe_aud_open)
      fe_close_audio();
    else if (fe_text_open)
      fe_close_text();
    else if (fe_act_open) {
      fe_act_open = 0;
      fe_del_confirm = 0;
    } else if (fe_in && fe_go_up())
      ;
    else if (fe_in)
      fe_in = 0;
    else
      go_home();
    break;
  case S_TESTPAT:
    go(S_SETTINGS);
    break;
  case S_FIRSTRUN:
    if (fr_from_settings) {
      fr_from_settings = 0;
      go(S_SETTINGS);
    } else if (fr_step == FR_DISCLAIMER) {
      fr_step = FR_LANG;
      ui_full_redraw();
    }
    break;
  case S_TIMER:
    if (tmr.ringing) {
      tmr.ringing = 0;
      timer_sync_target();
    }
    go(S_APPS);
    break;
  case S_YOUTUBE:
  case S_SYSMON:
    go(S_APPS);
    break;
  default:
    go_home();
    break;
  }
}

int ui_quick_key(int *selected, int key) {
  int row = *selected, step = key == K_RIGHT ? 1 : -1;
  if (key == K_BACK || key == K_SETTINGS || key == K_MENU)
    return 1;
  if (key == K_UP || key == K_DOWN) {
    *selected = (row + (key == K_UP ? Q_ROWS - 1 : 1)) % Q_ROWS;
    return 0;
  }
  if (key != K_LEFT && key != K_RIGHT && key != K_OK)
    return 0;
  switch (row) {
  case Q_LAMP:
    if (lamp_available())
      lamp_set(key == K_OK
                   ? 100
                   : clamp(lamp_level() + LAMP_STEP * step, LAMP_MIN, 100));
    break;
  case Q_BRIGHT:
  case Q_BALANCE:
    if (picture_available())
      picture_key(row == Q_BRIGHT ? P_BRIGHT : P_BALANCE, key);
    break;
  case Q_CONTRAST:
    if (picture_contrast_available())
      picture_set_contrast(
          key == K_OK ? 50 : clamp(picture_contrast() + 5 * step, 0, 100));
    break;
  case Q_SATURATION:
    if (picture_saturation_available())
      picture_set_saturation(
          key == K_OK ? 50 : clamp(picture_saturation() + 5 * step, 0, 100));
    break;
  case Q_SHARPNESS:
    change_hdmi_sharpness(key);
    break;
  case Q_MODE:
  case Q_BASS:
  case Q_TREBLE:
    if (tone_available())
      tone_change(row == Q_MODE   ? TONE_MODE
                  : row == Q_BASS ? TONE_BASS
                                  : TONE_TREBLE,
                  key);
    break;
  case Q_ALL:
    return key == K_OK ? 2 : 0;
  }
  /* The foreground HDMI loop does not run ui_tick while the drawer is open. */
  picture_tick(now_ms(), 1);
  lamp_tick(now_ms(), 1);
  tone_tick(now_ms(), 1);
  return 0;
}

static uint32_t ui_state_sig(void) {
  uint32_t h = 2166136261u;
  int v[] = {
      screen,           home_focus,       apps_rail,        apps_page,
      n_rails ? RAILS[apps_rail].pos : 0, set_cat,          set_row,
      set_in,           wifi_view,        wifi_row,         wifi_act_row,
      wifi_busy,        lang_pick,        lang_row,         i18n_current_index(),
      fe_place,         fe_in,            fe_row,           fe_depth,
      fe_act_open,      fe_act_row,       fe_text_open,     fe_text_top,
      fe_text_hud,      fe_photo_open,    fe_photo_hud,     fe_aud_open,
      fe_aud_hud,       fe_aud_paused,    fe_aud_theme,     fe_sort,
      fe_filter,        fe_show_hidden,   fe_clip.active,
      photo.pixels != NULL,
      slide_running,    game_cat,         game_in,          game_opts,
      game_opt_row,     game_row[game_cat], game_fresh,     game_audio,
      game_aspect,      open_to,          bloom_app != NULL, editing,
      opt_idle_ms,      opt_morph,        opt_drift,        menu_clicks,
      hdmi_direct,      hdmi_sharpness,   (int)SI.cast_latency, cast_row, cast_view,
      picture_brightness(), picture_balance(), picture_contrast(),
      picture_saturation(), geometry_keystone(), lamp_level(),
      tone_get(TONE_BASS),  tone_get(TONE_TREBLE), (int)(uintptr_t)tone_mode_name(),
      SI.vol,               SI.muted,             hdmi_reply >= 0,  panel_step,
      (int)luanti_sig()};
  for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
    h ^= (uint32_t)v[i];
    h *= 16777619u;
  }
  return h;
}

/* Home: up/down move the lens, OK or right opens it, left is Ambient, PLAY
 * resumes the last game */
static void home_key(int k, int press) {
  if (k == K_UP || k == K_DOWN)
    home_move(k == K_UP ? -1 : 1);
  else if ((k == K_OK || k == K_RIGHT) && press && open_to < 0) {
    static const int dest[5] = {S_CAST, S_HDMI, S_MEDIA, S_APPS,
                                S_SETTINGS};

    if (opt_morph &&
        gfx_plane) { /* the lens itself flies there: no extra answer */
      if (home_focus == 4)
        set_in = 0;
      go(dest[home_focus]);
    } else {
      open_to = home_focus;
      open_t = now_ms();
    }
  } else if (k == K_LEFT && press)
    ambient_now();
  else if (k == K_PLAY && press) {
    int idx[MAX_GAMES];
    if (games_list_cat(GC_RECENT, idx, MAX_GAMES) > 0)
      launch_game_entry(&GAMES[idx[0]]);
    else
      say(I("home.nothing_resume"), C_MUTE, 2500);
  }
}

static void apps_key(int k, int press) {
  if (k == K_UP || k == K_DOWN)
    apps_move(k == K_UP ? -1 : 1, 0);
  else if (k == K_LEFT || k == K_RIGHT)
    apps_move(0, k == K_LEFT ? -1 : 1);
  else if (k == K_OK && press)
    launch_selected();
}

/* Cast: the receivers' rows and the buffer (left/right); while a receiver is
 * shown, OK answers its question */
static void cast_key(int k, int press, int act) {
  if (cast_view != 0) {
    if (press && k == K_OK && cast_bg_pid > 0 && cast_bg_asking())
      kill(cast_bg_pid, SIGUSR1);
    return;
  }
  if (act && (k == K_UP || k == K_DOWN)) {
    int rows = 4;
    cast_row = (cast_row + (k == K_DOWN ? 1 : rows - 1)) % rows;
  } else if (press && (k == K_LEFT || k == K_RIGHT)) {
    if (sys_cast_latency(k == K_RIGHT ? 1 : -1))
      say(I("inp.notice.buffer"), C_WARN, 2500);
  } else if (press && k == K_OK) {
    if (cast_row < 3) {
      cast_bg_start(cast_row + 1);
    } else {
      if (sys_cast_latency(1))
        say(I("inp.notice.buffer"), C_WARN, 2500);
    }
  }
}

/* The source drawer is open: it takes every key but volume, Home and Power. */
static int drawer_key(const struct key_ev *e, int k, int press, int act) {
  if (!source_drawer || k == K_VOLUP || k == K_VOLDOWN || k == K_MUTE ||
      k == K_HOME || k == K_POWER)
    return 0;
  last_input = now_ms();
  crisp_due = 1;
  if (e->remote != 3 && press)
    pointer_hide();
  if (act && (k == K_UP || k == K_DOWN)) {
    source_focus =
        (source_focus + (k == K_UP ? SOURCE_COUNT - 1 : 1)) % SOURCE_COUNT;
    ui_sfx(SFX_NAV);
  } else if (press && k == K_BACK) {
    ui_sfx(SFX_BACK);
    source_drawer = 0;
    resume_receiver();
  } else if (press && k == K_OK &&
             (e->remote != 3 ||
              source_hit(ptr_x >> 4, ptr_y >> 4) == source_focus)) {
    ui_sfx(SFX_OK);
    source_choose();
  }
  return 1;
}

/* The quick panel is open: the same keys as the drawer. */
static int quick_panel_key(const struct key_ev *e, int k, int press, int act) {
  if (!qp_open || k == K_VOLUP || k == K_VOLDOWN || k == K_MUTE || k == K_HOME ||
      k == K_POWER)
    return 0;
  last_input = now_ms();
  crisp_due = 1;
  if (e->remote != 3 && press)
    pointer_hide();
  if (act && (k != K_OK ||
              (press && (e->remote != 3 ||
                         quick_hit(ptr_x >> 4, ptr_y >> 4) == qp_row)))) {
    uint32_t before = ui_state_sig();
    int old_row = qp_row;
    int action = ui_quick_key(&qp_row, k);
    if (action == 2) {
      ui_sfx(SFX_OK);
      full_settings();
    } else if (action == 1) {
      ui_sfx(SFX_BACK);
      qp_open = 0;
      resume_receiver();
    } else if (qp_row != old_row || ui_state_sig() != before) {
      ui_sfx(k == K_OK ? SFX_OK : SFX_NAV);
    } else if (press) {
      ui_sfx(SFX_BUMP);
    }
  }
  return 1;
}

/* Ambient and the test pattern: a key press leaves (the key is swallowed);
 * on the test pattern OK first starts the panel colours */
static void ambient_key(int k) {
  swallow = k;
  if (screen == S_AMBIENT) {
    ui_sfx(SFX_OK);
    go_home();
  } else if (k == K_OK && panel_step < 0) {
    ui_sfx(SFX_OK);
    panel_start = now_ms();
    panel_step = 0;
  } else {
    ui_sfx(SFX_BACK);
    go(S_SETTINGS);
  }
}

/* A cast receiver plays in the background: HOME stops it, BACK asks it to
 * step back; every other key is its own. */
static int cast_playing_key(int k, int press) {
  if (!cast_bg_playing)
    return 0;
  if (press && k == K_HOME) {
    cast_bg_stop();
    cast_view = 0;
    cast_view_t0 = 0;
    go_home();
  } else if (press && k == K_BACK && cast_bg_pid > 0) {
    kill(cast_bg_pid, SIGUSR2);
  }
  return 1;
}

/* MENU: Luanti's card buttons, a retro game's options, else the Settings
 * panel */
static void menu_key_press(void) {
  ui_sfx(SFX_OK);
  if (screen == S_GAMES && (luanti_store_open() || (game_cat == GC_LUANTI && game_in)) &&
      luanti_menu_key()) /* luanti: MENU (pad OPTIONS) -> the card's buttons */
    return;
  if (screen == S_GAMES && game_in) {
    int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
    if (n && game_row[game_cat] < n &&
        GAMES[idx[game_row[game_cat]]].cat >= GC_PSX) {
      game_opts = !game_opts;
      game_opt_row = 0;
      return;
    }
  }
  if (screen == S_MEDIA) {
    if (!fe_text_open && !fe_aud_open && !fe_photo_open) { /* (the viewers have no MENU key of their own) */ /* (the music player has no MENU key of its own) */
      if (fe_act_open) {
        fe_act_open = 0;
        fe_del_confirm = 0;
      } else {
        fe_open_actions();
      }
      return;
    }
  }
  system_panel(K_SETTINGS, 0);
}

/* POWER: Settings > System at the power row */
static void power_key_press(void) {
  ui_sfx(SFX_OK);
  source_drawer = 0;
  qp_open = 0;
  lang_pick = 0;
  set_cat = C_SYSTEM;
  set_in = 1;
  set_row = 4;
  if (SI.boot.state == BOOT_UNKNOWN || SI.boot.state == BOOT_FAILED)
    sys_read_boot();
  go(S_SETTINGS);
}

/* BACK: short = on release; held 1 s = Home (design 9.1.1, see tick()).
 * A shown cast receiver steps back at once. */
static void back_key(const struct key_ev *e, int press) {
  if (screen == S_CAST && cast_view == 3) {
    if (press) {
      short_back();
      swallow = K_BACK; /* one press, even if shutdown consumes the release */
    }
    return;
  }
  if (press) {
    back_on = 1;
    back_fired = 0;
    back_t = now_ms();
  } else if (!e->value && back_on) {
    back_on = 0;
    if (!back_fired) {
      ui_sfx(SFX_BACK);
      if (qp_open)
        qp_open = 0;
      else if (editing)
        close_editor();
      else
        short_back();
    }
  }
}

/* OK where a 2 s hold confirms (Luanti's holds, Settings rows): returns 1 if
 * the key was taken */
static int ok_hold_key(const struct key_ev *e, int k, int press) {
  if (k == K_OK && screen == S_GAMES && !editing && luanti_hold_wanted()) { /* luanti: 2 s holds */
    luanti_hold(e->value, now_ms());
    return 1;
  }
  if (k != K_OK || !hold_row())
    return 0;
  if (press) {
    if (!pair_hold())
      ui_sfx(SFX_NAV);
    ok_on = 1;
    ok_row = set_row;
    ok_t = now_ms();
  } else if (!e->value) {
    /* the network details: let go before the 2 s is the short press that
     * screen always had (it then acts on the release) */
    int tap = ok_on && pair_hold();

    ok_on = 0;
    if (tap) {
      ui_sfx(SFX_OK);
      wifi_setup_key(K_OK);
    }
  }
  return 1;
}

/* The key for the screen in front, with the answering sound when the screen's
 * own code played none: a warning notice bumps, a change answers, nothing bumps */
static void screen_key(int k, int press, int act) {
  uint32_t before = ui_state_sig();
  uint32_t old_notice = notice_until;
  sfx_played = SFX_NONE;
  switch (screen) {
  case S_HOME:
    home_key(k, press);
    break;
  case S_APPS:
    apps_key(k, press);
    break;
  case S_GAMES:
    games_key(k);
    break;
  case S_SETTINGS:
    settings_key(k);
    break;
  case S_FIRSTRUN:
    firstrun_key(k);
    break;
  case S_MEDIA:
    media_key(k);
    break;
  case S_CAST:
    cast_key(k, press, act);
    break;
  case S_HDMI:
    if (k == K_OK && press)
      hdmi_open();
    break;
  case S_TIMER:
    timer_key(k, press);
    sfx_played = 1;
    break;
  case S_SYSMON:
    break;
  }
  if (!sfx_played && (k == K_UP || k == K_DOWN || k == K_LEFT ||
                      k == K_RIGHT || k == K_OK || k == K_PLAY)) {
    int warn_notice =
        notice_until != old_notice &&
        (notice_col == C_WARN || notice_col == C_MUTE);
    if (warn_notice)
      ui_sfx(SFX_BUMP);
    else if (ui_state_sig() != before)
      ui_sfx((k == K_OK || k == K_PLAY) ? SFX_OK : SFX_NAV);
    else if (press)
      ui_sfx(SFX_BUMP);
  }
}

/* One key event, through the layers that may take it first (pointer, system
 * keys, drawer, quick panel, About's swarm, a swallowed wake key, the intro,
 * Ambient, volume, a playing receiver, HOME/MENU/POWER/BACK, the editor, OK
 * holds), then to the screen in front. */
void ui_key(const struct key_ev *e) {
  int k = e->key, press = e->value == 1, act = e->value >= 1;

  if (k == K_PTR) {
    ui_pointer(e->dx, e->dy);
    return;
  }
  /* A Cast-page receiver has the screen: every key goes to its panel first (the volume mark,
   * MENU's quick settings and the source drawer on the overlay layer); what it leaves
   * (HOME stops the receiver, BACK steps it back) goes on to cast_playing_key() below. */
  if (cast_bg_playing) {
    int used = app_cast_key(k == K_MENU ? K_SETTINGS : k, e->value);
    if (used > 0)
      return;
    if (used < 0) { /* a drawer picked somewhere else: the receiver stops, the menu goes there */
      cast_bg_stop();
      cast_view = 0;
      cast_view_t0 = 0;
      app_choice(NULL);
      return;
    }
    if (k != K_HOME && k != K_BACK) /* the rest is the receiver's */
      return;
  }
  if (k == K_SOURCE || k == K_SETTINGS) {
    if (press) {
      if (e->remote != 3)
        pointer_hide();
      ui_sfx(SFX_OK);
      system_panel(k, 0);
    }
    return;
  }
  if (drawer_key(e, k, press, act) || quick_panel_key(e, k, press, act))
    return;
  if (about_egg_on() && screen == S_SETTINGS &&
      press) { /* any key ends About's swarm */
    ui_sfx(SFX_BACK);
    egg_stop();
    swallow = k;
    return;
  }
  if (e->remote != 3 && press) /* keys in use: the pointer steps back */
    pointer_hide();
  last_input = now_ms();
  crisp_due = 1;
  if (bloom_app && press &&
      k != K_OK) /* another key during the bloom: not launching after all */
    bloom_app = NULL;
  if (swallow !=
      K_NONE) { /* the key that woke Ambient is consumed, with its repeats */
    if (k == swallow && !e->value)
      swallow = K_NONE;
    if (k == swallow || !e->value)
      return;
  }
  if (screen == S_INTRO) { /* a key finishes the handoff */
    if (press) {
      swallow = k;
      after_intro();
    }
    return;
  }
  if (screen == S_FIRSTRUN && !fr_from_settings &&
      (k == K_HOME || k == K_MENU || k == K_SOURCE || k == K_SETTINGS))
    return;
  if (screen == S_AMBIENT || screen == S_TESTPAT) {
    if (press)
      ambient_key(k);
    return;
  }
  if (k == K_VOLUP || k == K_VOLDOWN || k == K_MUTE) {
    if (k == K_MUTE ? press : act)
      ui_volume_change(k);
    return;
  }
  if (cast_playing_key(k, press))
    return;
  if (k == K_HOME) {
    if (press) {
      ui_sfx(screen == S_HOME ? SFX_BUMP : SFX_OK);
      qp_open = 0;
      go_home();
    }
    return;
  }
  if (k == K_MENU || k == K_POWER) {
    if (press && k == K_MENU)
      menu_key_press();
    else if (press)
      power_key_press();
    return;
  }
  if (k == K_BACK) {
    back_key(e, press);
    return;
  }
  if (editing) {
    if (act && (k != K_OK || press) &&
        (e->remote != 3 || k != K_OK ||
         kb_hover(&editor, ptr_x >> 4, ptr_y >> 4)))
      editor_key(k);
    return;
  }
  if (ok_hold_key(e, k, press))
    return;
  if (!act || (k == K_OK && !press))
    return;
  screen_key(k, press, act);
}
