/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the phone's pointer. */

/* ---------------------------------------------------------------- the pointer
 * The phone's touchpad or air mouse (the "LuxRemote touchpad" device) or a USB
 * mouse moves an arrow (mkassets.py build_cursor), so the wall shows where the pointer is. It appears
 * on motion and fades after PTR_IDLE (ms) or when keys are used;
 * hovering focuses what is under it; left click = OK, right = BACK, the wheel =
 * up/down (input_dev.c turns those into keys). */
#define PTR_IDLE 4000

static void home_move(int d);
static void go_home(void);
static int ptr_x = 640 * 16, ptr_y = 400 * 16, ptr_vis; /* 1/16 px */
static uint32_t ptr_t, ptr_in_t, ptr_out_t;

static int ptr_alpha(void) /* 0..256 */
{
  uint32_t t = now_ms();
  int a, b = 256;

  if (!ptr_vis)
    return 0;
  a = clamp((int)(t - ptr_in_t) * 256 / 120, 0, 256);
  if (ptr_out_t)
    b = 256 - clamp((int)(t - ptr_out_t) * 256 / 320, 0, 256);
  return a < b ? a : b;
}

static void pointer_hide(void) {
  if (ptr_vis && !ptr_out_t)
    ptr_out_t = now_ms();
}

/* Home: the destination whose node is under the pointer */
static void hover_home(int x, int y) {
  int i;

  for (i = 0; i < 5; i++)
    if (x >= NODE_X - 40 && abs(y - (156 + 98 * i)) < 49 && i != home_focus)
      home_move(i - home_focus);
}

/* Apps: the element under the pointer, on any visible rail */
static void hover_apps(int x, int y) {
  int first = apps_page * 3, r, i;

  for (r = 0; r < 3 && first + r < n_rails; r++) {
    struct rail *rl = &RAILS[first + r];
    int nvis = rl->n - rl->off < SLOTS ? rl->n - rl->off : SLOTS;

    if (abs(y - RAIL_Y[r]) >= 46)
      continue;
    for (i = 0; i < nvis; i++)
      if (abs(x - (SLOT_X0 + i * SLOT_P)) < SLOT_P / 2) {
        apps_rail = first + r;
        rl->pos = rl->off + i;
      }
  }
}

/* Settings: a Wi-Fi network, a language, a category (leaving the page that
 * was open) or a row of the open category */
static void hover_settings(int x, int y) {
  int i;

  if (set_cat == C_WIFI && set_in && x >= R_X - 40) {
    wifi_hover(x, y);
    return;
  }
  if (set_cat == C_MENU && set_in && lang_pick && x >= R_X - 40) {
    if (y >= LANG_Y0 - 34 && y < LANG_Y0 - 34 + LANG_PITCH * LANG_VISIBLE) {
      int li = lang_off + (y - (LANG_Y0 - 34)) / LANG_PITCH;
      if (li >= 0 && li < i18n_count())
        lang_row = li;
    }
    return;
  }
  if (x < R_X - 40) {
    for (i = 0; i < NCAT; i++)
      if (y >= c_y(i) - 34 && y < c_y(i) + 24 && (i != set_cat || set_in)) {
        if (set_cat == C_WIFI && set_in) {
          close_editor();
          wifi_view = W_LIST;
        }
        lang_pick = 0;
        set_cat = i;
        set_in = 0;
        set_row = 0;
        if (i == C_WIFI)
          wifi_maybe_autoscan();
      }
  } else if (cat_rows[set_cat] && set_cat != C_WIFI) {
    for (i = 0; i < cat_rows[set_cat]; i++) {
      int ry = set_cat == C_SYSTEM  ? sys_row_y[i]
               : set_cat == C_SOUND ? snd_row_y(i)
                                    : set_row_y(i);

      if (y >= ry - 34 && y < ry + 22) {
        if (set_cat == C_SYSTEM &&
            (SI.boot.state == BOOT_UNKNOWN || SI.boot.state == BOOT_FAILED))
          sys_read_boot();
        set_in = 1;
        set_row = i;
      }
    }
  }
}

/* Games: the Luanti store or card buttons, a category, or an entry */
static void hover_games(int x, int y) {
  int i;

  if (luanti_store_open()) { /* luanti */
    luanti_store_hover(x, y);
    return;
  }
  if (game_cat == GC_LUANTI && x >= 840 && game_in) {
    int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
    if (n && luanti_card_hover(x, y, &GAMES[idx[clamp(game_row[game_cat], 0, n - 1)]]))
      return;
  }
  if (x < 306) {
    for (i = 0; i < games_cat_shown(); i++)
      if (abs(y - (g_cat_y(i) - 8)) < 24 && (i != game_cat || game_in)) {
        game_cat = i;
        game_in = 0;
        game_opts = 0;
      }
  } else if (x < 824) {
    int idx[MAX_GAMES], n = games_list_cat(game_cat, idx, MAX_GAMES);
    int page = n ? clamp(game_row[game_cat], 0, n - 1) / 7 : 0;
    for (i = 0; i < 7 && page * 7 + i < n; i++)
      if (y >= 166 + i * 58 && y < 224 + i * 58) {
        game_in = 1;
        game_opts = 0;
        game_row[game_cat] = page * 7 + i;
      }
  }
}

/* File Explorer (not while a viewer/player is open): place, entry, or action */
static void hover_media(int x, int y) {
  int i;

  if (fe_photo_open || fe_aud_open || fe_text_open)
    return;
  if (fe_act_open && x >= 868) {
    int vis = 7;
    int off = fe_act_row >= vis ? fe_act_row - vis + 1 : 0;
    for (i = 0; i < vis && off + i < fe_act_n; i++)
      if (y >= 166 + 86 + i * 50 - 32 && y < 166 + 86 + i * 50 + 18)
        fe_act_row = off + i;
    return;
  }
  if (x < 300) {
    int page_off = fe_place >= 7 ? fe_place - 6 : 0;
    int shown = fe_nplaces - page_off;
    if (shown > 7) shown = 7;
    for (i = 0; i < shown; i++)
      if (abs(y - (204 + i * 64)) < 32 && (page_off + i != fe_place || fe_in)) {
        fe_select_place(page_off + i);
        fe_in = 0;
      }
  } else if (x < 820 && fe_count > 0) {
    int page = fe_row / FE_LIST_ROWS;
    for (i = 0; i < FE_LIST_ROWS && page * FE_LIST_ROWS + i < fe_count; i++)
      if (y >= 170 + i * 52 && y < 222 + i * 52) {
        fe_in = 1;
        fe_row = page * FE_LIST_ROWS + i;
      }
  }
}

/* the thing under the pointer gets the focus, as the keys would give it */
static void hover(int x, int y) {
  if (source_drawer) {
    int hit = source_hit(x, y);
    if (hit >= 0)
      source_focus = hit;
    return;
  }
  if (qp_open) {
    int hit = quick_hit(x, y);
    if (hit >= 0)
      qp_row = hit;
    return;
  }
  if (editing) {
    kb_hover(&editor, x, y);
    return;
  }

  switch (screen) {
  case S_HOME:
    hover_home(x, y);
    break;
  case S_APPS:
    hover_apps(x, y);
    break;
  case S_SETTINGS:
    hover_settings(x, y);
    break;
  case S_GAMES:
    hover_games(x, y);
    break;
  case S_MEDIA:
    hover_media(x, y);
    break;
  }
}

static void ui_pointer(int dx, int dy) {
  uint32_t t = now_ms();

  if (!source_drawer && !qp_open &&
      (screen == S_AMBIENT ||
       screen == S_INTRO)) { /* motion wakes Ambient like a key */
    if (abs(dx) + abs(dy) > 6)
      go_home();
    return;
  }
  if (!ptr_vis || ptr_out_t) { /* (re)appearing: fade in from where it is */
    int a = ptr_alpha();

    ptr_vis = 1;
    ptr_out_t = 0;
    ptr_in_t = t - (uint32_t)(a * 120 / 256);
  }
  ptr_t = t;
  last_input = t;
  ptr_x = clamp(ptr_x + dx * 24, 0,
                SW * 16 - 16); /* 1.5 px per unit: the phone pad feels right */
  ptr_y = clamp(ptr_y + dy * 24, 0, SH * 16 - 16);
  hover(ptr_x >> 4, ptr_y >> 4);
  crisp_due = 1;
}

static void pointer_draw(void) {
  if (screen == S_TESTPAT && panel_step >= 0)
    return;

  int a = ptr_alpha(), x = ptr_x >> 4, y = ptr_y >> 4;

  if (a <= 0)
    return;
  gfx_exempt(1); /* not part of a morph's cascade */
  /* a dark arrow in a light rim with a soft shadow, like the desktop cursor next to it */
  g_mask(mask_get("cursorglow"), x, y, 0x000000, a * 120 >> 8);
  g_mask(mask_get("cursoredge"), x, y, 0xE8E8E6, a * 255 >> 8);
  g_mask(mask_get("cursorfill"), x, y, 0x2E2F33, a * 255 >> 8);
  gfx_exempt(0);
}
