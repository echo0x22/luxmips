/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * which scene draws which screen. */

static void after_intro(void) {
  if (fr_pending)
    go(S_FIRSTRUN);
  else
    go_home();
}

static void scene_of(int s) {
  int keep = screen;

  screen = s; /* Shared by every scene when positioning overlays. */
  if (editing) {
    int pw = editing == EDIT_PASSWORD, gf = editing == EDIT_GAME_FIND;
    const char *pw_title = wifi_replace ? I("kb.new_pass") : I("kb.pass");
    if (editing == EDIT_LUANTI) { /* luanti: find, world names */
      const char *ctx, *title, *submit;
      luanti_edit_texts(&ctx, &title, &submit);
      kb_draw(&editor, ctx, title, submit, find_error, 0);
    } else if (editing == EDIT_MKDIR) {
      kb_draw(&editor, src_label(fe_place), I("fe.kb.mkdir"), I("fe.kb.create"), find_error, 0);
    } else if (editing == EDIT_RENAME) {
      kb_draw(&editor, src_label(fe_place), I("fe.kb.rename"), I("fe.kb.save"), find_error, 0);
    } else
    kb_draw(&editor,
            pw   ? wifi_list.ap[wifi_row].name
            : gf ? I(game_cat_meta(game_cat)->name)
                 : src_label(fe_place),
            pw   ? pw_title
            : gf ? I("kb.find_game")
                 : I("kb.find_file"),
            pw ? I("kb.join") : I("kb.find"),
            pw ? wifi_message : find_error, 0);
  } else
    switch (s) {
    case S_HOME:
      scene_home(0);
      break;
    case S_AMBIENT:
      scene_ambient();
      break;
    case S_APPS:
      scene_apps();
      break;
    case S_GAMES:
      scene_games();
      break;
    case S_SETTINGS:
      scene_settings();
      break;
    case S_CAST:
      scene_cast();
      break;
    case S_HDMI:
      scene_hdmi();
      break;
    case S_MEDIA:
      scene_media();
      break;
    case S_TESTPAT:
      scene_testpat();
      break;
    case S_INTRO:
      scene_intro();
      break;
    case S_FIRSTRUN:
      scene_firstrun();
      break;
    case S_YOUTUBE:
      scene_youtube();
      break;
    case S_TIMER:
      scene_timer();
      break;
    case S_SYSMON:
      scene_sysmon();
      break;
    }

  if (screen != S_AMBIENT && screen != S_TESTPAT)
    overlays();
  else if (power_card()) /* The POWER card renders on top of every scene. */
    power_card_draw();
  screen = keep;
}
