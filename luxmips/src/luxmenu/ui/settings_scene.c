/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the Settings screen: categories and the page of the chosen one. */

static void scene_settings(void) {
  const char *hl_cat[] = {"UD",   I("hint.category"), "OK",    I("hint.open"),
                          "BACK", I("hint.home"),     "INPUT", I("hint.home")};
  const char *hl_app[] = {"UD",   I("hint.category"), "OK",
                          I("hint.open"), "BACK",     I("hint.resume")};
  const char *hl_wifi[] = {"UD",   I("hint.network"),  "OK",   I("hint.select"),
                           "PLAY", I("hint.rescan"),   "BACK", I("hint.categories")};
  const char *hl_wact[] = {"UD",   I("hint.action"), "OK",
                           I("hint.confirm"), "BACK", I("hint.networks")};
  const char *hl_winfo[] = {"OK", I("hint.rescan"), "BACK", I("hint.networks")};
  const char *hl_ro[] = {"UD", I("hint.category"), "BACK", I("hint.home")};
  const char *hl_about[] = {"UD", I("hint.category"), "PLAY", I("about.legal"),
                            "BACK", I("hint.home")};
  const char *hl_pic[] = {"LR",   I("hint.adjust"),     "UD",    I("hint.row"),
                          "BACK", I("hint.categories"), "INPUT", I("hint.home")};
  const char *hl_sys[] = {"OK",   I("hint.choose"),     "UD",    I("hint.row"),
                          "BACK", I("hint.categories"), "INPUT", I("hint.home")};
  const char *hl_sysh[] = {"OK",   I("hint.hold_choose"), "UD",    I("hint.row"),
                           "BACK", I("hint.categories"),  "INPUT", I("hint.home")};
  const char *hl_pow[] = {"OK",   I("hint.hold_confirm"), "UD",    I("hint.row"),
                          "BACK", I("hint.categories"),   "INPUT", I("hint.home")};
  const char *hl_lang[] = {"UD",   I("hint.language"), "OK",
                           I("hint.select"), "BACK",   I("common.back")};
  int focus = set_in ? set_row : -1, line = -1;

  if (set_in) {
    switch (set_cat) {
    case C_WIFI:
      if (wifi_view == W_LIST) {
        wifi_clamp_scroll();
        line = wifi_row_y(wifi_row - wifi_off) + SET_LINE_DY;
      } else if (wifi_view == W_ACTIONS) {
        line = wifi_act_y(wifi_act_row) + SET_LINE_DY;
      }
      break;
    case C_PICTURE:
    case C_INPUTS:
      line = set_row_y(set_row) + SET_LINE_DY;
      break;
    case C_SOUND:
      line = snd_row_y(set_row) + 18;
      break;
    case C_MENU:
      if (lang_pick) {
        lang_clamp_scroll();
        line = lang_row_y(lang_row - lang_off) + SET_LINE_DY;
      } else {
        line = set_row_y(set_row) + SET_LINE_DY;
      }
      break;
    case C_SYSTEM:
      line = sys_row_y[clamp(set_row, 0, 4)] + SET_LINE_DY;
      break;
    }
  }
  settings_frame(line);
  switch (set_cat) {
  case C_WIFI:
    page_wifi();
    break;
  case C_PICTURE:
    page_picture(focus);
    break;
  case C_SOUND:
    page_sound(focus);
    break;
  case C_INPUTS:
    page_inputs(focus);
    break;
  case C_MENU:
    page_menu(focus);
    break;
  case C_SYSTEM:
    page_system(focus);
    break;
  case C_ABOUT:
    page_about();
    break;
  }
  if (!set_in && app_settings.active)
    hints(hl_app, 3);
  else if (!set_in) {
    if (set_cat == C_ABOUT)
      hints(hl_about, 3);
    else
      hints(cat_rows[set_cat] ? hl_cat : hl_ro, cat_rows[set_cat] ? 4 : 2);
  } else if (set_cat == C_WIFI) {
    if (wifi_view == W_ACTIONS)
      hints(hl_wact, 3);
    else if (wifi_view == W_INFO)
      hints(hl_winfo, 2);
    else
      hints(hl_wifi, 4);
  } else if (set_cat == C_MENU && lang_pick)
    hints(hl_lang, 3);
  else if (set_cat == C_MENU && set_row == IF_LANG)
    hints(hl_sys, 4);
  else if (set_cat == C_SYSTEM)
    hints(set_row >= 3 ? hl_pow : set_row == 2 ? hl_sysh : hl_sys, 4);
  else if (set_cat == C_INPUTS &&
           (input_items[set_row] == IN_HDMI ||
            input_items[set_row] == IN_CAST || input_ids[input_items[set_row]]))
    hints(hl_sys, 4);
  else
    hints(hl_pic, 4);
}
