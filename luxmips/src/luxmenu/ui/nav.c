/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * navigation: going to screens, Home and Apps moves, console hand-over, power, OK holds. */

/* A screen change with the lens flying (plane mode, opt_morph, both screens have
 * a lens): starts it, or reverses the page change in flight when s is one of its
 * ends. 0: the change is a cut. */
static int go_morph(int prev, int s) {
  struct lensdef a, b;

  if (page_transition() && (s == tr.from || s == tr.to)) {
    tr.phase = page_phase_us();
    tr.t0_us = frame_us();
    tr.reverse = s == tr.from;
    tr.soft = 0;
    crisp_due = 1;
    return 1;
  }
  if (page_transition())
    prev = page_phase_us() < TR_OUT * 1000 ? tr.from : tr.to;
  if (opt_morph && gfx_plane && lens_of(prev, &a) && lens_of(s, &b)) {
    int folding = (prev == S_HOME && s == S_AMBIENT) ||
                  (prev == S_AMBIENT && s == S_HOME);
    int phase = folding ? (tr.on && tr.ambient ? ambient_phase()
                           : prev == S_AMBIENT ? 4096
                                               : 0)
                        : 0;
    trans = 0;
    tr.reverse = 0;
    tr.ambient = folding;
    tr.phase = phase;
    tr.on = 1;
    tr.from = prev;
    tr.to = s;
    tr.t0_us = frame_us();
    tr.soft = 0;
    crisp_due = 1;
    return 1;
  }
  return 0;
}

static void go(int s) {
  int prev = screen;
  if (app_settings.active) {
    /* Only the panel test opens another local page. Input selections
     * go through the owning app loop when leaving this modal. */
    screen = s;
    swallow = K_NONE;
    crisp_due = 1;
    return;
  }

  if (tr.on && tr.ambient && s != S_AMBIENT && s != S_HOME) {
    /* Complete the visible return from its present position before a new
     * page takes over. Subsequent navigation can replace the destination. */
    after_ambient = s;
    s = S_HOME;
  } else {
    after_ambient = -1;
  }
  if (editing)
    close_editor();
  if (s == screen)
    return;
  if (s == S_HDMI) {
    hdmi_result = NULL;
    hdmi_auto_watch = 1;
    hdmi_refresh();
  }
  input_from_settings = screen == S_SETTINGS && set_cat == C_INPUTS &&
                        (s == S_CAST || s == S_HDMI);
  if (screen == S_CAST && s != S_CAST) {
    cast_bg_stop();
    cast_view = 0;
    cast_view_t0 = 0;
  }
  if (screen == S_YOUTUBE && s != S_YOUTUBE)
    yt_ui_clear();
  if (s == S_YOUTUBE) {
    yt_ui_touch();
    yt_poll();
  }
  if (screen == S_MEDIA) {
    if (fe_photo_open)
      close_photo();
    if (fe_aud_open)
      fe_close_audio();
    if (fe_text_open)
      fe_close_text();
    fe_clear_thumb();
    fe_act_open = 0;
    fe_del_confirm = 0;
  }
  if (screen == S_SETTINGS && set_cat == C_WIFI) {
    wifi_view = W_LIST;
    close_editor();
  }
  lang_pick = 0;
  screen = s;
  qp_open = 0;
  back_on = 0;
  ok_on = 0;
  if (prev == S_INTRO) {
    if (!intro_full) {
      disp_boot_end();
      intro_cached = 0;
      dirty_all();
    }
  }
  if (prev == S_INTRO && s == S_HOME) {
    int dur = intro_full ? INTRO_FULL_MS : INTRO_MS;
    if (!intro_t0 || (int)(now_ms() - intro_t0) < dur) {
      sys_stop_sound(SOUND_INTRO);
      if (!intro_full)
        soft_force();
    }
    if (!intro_full) {
      crisp_due = 1;
      return;
    }
  }
  if (s == S_MEDIA)
    rescan_media();
  if (s == S_GAMES) {
    game_opts = 0;
    if (!games_scanned || now_ms() - game_scan_t > 10000)
      rescan_games();
  }
  if (s == S_SETTINGS && set_cat == C_SYSTEM &&
      (SI.boot.state == BOOT_UNKNOWN || SI.boot.state == BOOT_FAILED))
    sys_read_boot();
  if (s == S_AMBIENT) {
    amb_t = now_ms();
    amb_prev = amb_pos;
  }
  if (!instant_go && go_morph(prev, s))
    return;
  tr.on = 0;
  gfx_reset_record(); /* the whole crisp layer, in steps (see ui_frame) */
  dirty_all();
  crisp_due = 1;
  trans = 1;
}

static void go_home(void) {
  if (app_settings.active) {
    app_settings.done = 1;
    return;
  }
  source_drawer = 0;
  return_receiver = NULL;
  if (screen != S_HOME && !(page_transition() && (tr.from == S_HOME || tr.to == S_HOME))) {
    swing_from = home_focus * 256;
    swing_old = swing_to = home_focus;
    swing_t0 = 0;
  }
  go(S_HOME);
  pulse_t0 = now_ms() + 2000;
}

/* A source that released the video plane can be reopened after Back. */
static void resume_receiver(void) {
  const char *id = return_receiver;
  return_receiver = NULL;
  if (!id)
    return;
  if (!strcmp(id, "hdmi")) {
    go(S_HDMI);
    hdmi_auto_watch = 1;
  } else {
    const struct app *a = app_by_id(id);
    if (a && !a->needs_missing)
      run_app(a);
  }
}

static void full_settings(void) {
  qp_open = source_drawer = 0;
  /* Reversing the departure restores the category and row still on screen. */
  if (!(screen == S_HOME && page_transition() &&
        ((tr.from == S_HOME && tr.to == S_SETTINGS) ||
         (tr.from == S_SETTINGS && tr.to == S_HOME)))) {
    set_cat = C_PICTURE;
    set_row = set_in = 0;
  }
  go(S_SETTINGS);
}

static void system_panel(int key, int from_app) {
  last_input = now_ms();
  crisp_due = 1;
  back_on = ok_on = 0;
  open_to = -1;
  bloom_app = NULL;
  if (key == K_SETTINGS) {
    source_drawer = 0;
    if (screen == S_HOME && !from_app && !return_receiver)
      full_settings();
    else if (qp_open) {
      qp_open = 0;
      resume_receiver();
    } else {
      qp_open = 1;
      qp_row = 0;
    }
  } else if (source_drawer) {
    source_drawer = 0;
    resume_receiver();
  } else {
    if (screen == S_INTRO)
      go_home();
    qp_open = 0;
    source_focus = current_source();
    source_drawer = 1;
  }
}

static void source_choose(void) {
  source_drawer = 0;
  if (return_receiver && source_focus == current_source()) {
    resume_receiver();
    return;
  }
  return_receiver = NULL;
  if (source_focus == SOURCE_MAIN)
    go_home();
  else if (source_focus == SOURCE_WIRELESS)
    go(S_CAST);
  else {
    go(S_HDMI);
    hdmi_auto_watch = 1;
  }
}

void ui_console_destination(int key, int selection) {
  if (key == K_SOURCE && (unsigned)selection < SOURCE_COUNT) {
    source_focus = selection;
    source_choose();
  } else if (key == K_SETTINGS && selection == -2)
    full_settings();
  else
    system_panel(key, 1);
}

static void home_move(int d) {
  int to = home_focus + d;

  if (to < 0 || to > 4) {
    nudge_dir = d;
    nudge_t0 = now_ms();
    return;
  }
  swing_from = home_pos();
  swing_old = swing_to;
  swing_to = home_focus = to;
  swing_t0 = now_ms();
  swing_t0_us = frame_us();
  pulse_t0 = now_ms() + 6000;
}

static void apps_move(int dr, int ds) {
  struct rail *r = cur_rail();

  if (!r)
    return;
  if (ds) {
    r->pos = clamp(r->pos + ds, 0, r->n - 1);
    if (r->pos < r->off)
      r->off = r->pos;
    if (r->pos >= r->off + SLOTS)
      r->off = r->pos - SLOTS + 1;
  }
  if (dr) {
    int slot = r->pos - r->off, to = clamp(apps_rail + dr, 0, n_rails - 1);

    if (to == apps_rail)
      return;
    apps_rail = to;
    r = &RAILS[apps_rail];
    if (r->pos - r->off !=
        slot) /* land on the nearest slot unless the rail remembers one */
      r->pos = clamp(r->off + slot, 0, r->n - 1);
    if (apps_rail / 3 != apps_page) {
      apps_page = apps_rail / 3;
      ui_full_redraw();
    }
  }
}

static void ambient_now(void) { go(S_AMBIENT); }

static void launch_selected(void) {
  ctl_home = 0;
  struct rail *r = cur_rail();
  struct app *a;
  char msg[200];

  if (!r)
    return;
  a = &APPS[r->idx[r->pos]];
  if (a->needs_missing) {
    const char *b = strrchr(a->needs, '/');

    snprintf(msg, sizeof(msg),
             a->needs_missing == 1 ? "%s needs %s"
                                   : "%s: its program is not installed",
             a->name, b ? b + 1 : a->needs);
    say(msg, C_WARN, 4000);
    return;
  }
  if (!strcmp(a->exec, "@games")) {
    go(S_GAMES);
    return;
  }
  if (!strcmp(a->exec, "@ambient")) {
    ambient_now();
    return;
  }
  if (!strcmp(a->exec, "@youtube")) {
    go(S_YOUTUBE);
    return;
  }
  if (!strcmp(a->exec, "@timer")) {
    go(S_TIMER);
    return;
  }
  if (!strcmp(a->exec, "@sysmon")) {
    smon.poll_t = 0;
    go(S_SYSMON);
    return;
  }
  if (!strcmp(a->exec, "@console")) {
    ui_suspend(1);
    on_console = 1;
    front_write("console", NULL, 0);
    disp_console(1);
    return;
  }
  bloom_app = a;
  bloom_t0 = now_ms();
  bloom_x = SLOT_X0 + (r->pos - r->off) * SLOT_P;
  bloom_y = RAIL_Y[apps_rail - apps_page * 3];
}

int ui_on_console(void) { return on_console; }

/* After an app (or a background receiver) a drawer may have picked where to go: Settings, a
 * source, Home (ctl_system_key, ctl_source_choice, ctl_home from apps.c's panel). */
static void app_choice(const char *receiver) {
  if (ctl_system_key) {
    int key = ctl_system_key;
    int selection = ctl_source_choice;
    ctl_system_key = 0;
    ctl_source_choice = -1;
    return_receiver = receiver;
    if (key == K_SETTINGS && selection == -2)
      full_settings();
    else
      system_panel(key, 1);
    if (key == K_SOURCE && (unsigned)selection < SOURCE_COUNT) {
      source_focus = selection;
      source_choose();
    }
  }
  if (ctl_home) {
    ctl_home = 0;
    go_home();
  }
}

static int run_app(const struct app *a) {
  char msg[200];

  if (a == app_by_id("airplay")) {
    go(S_CAST);
    cast_row = 2;
    if (cast_view != 3 || cast_bg_pid <= 0)
      cast_bg_start(3);
    return 0;
  }
  if (cast_bg_pid > 0) { /* "launch" from the phone on Cast: the receiver in
                            the background would share the screen with it */
    cast_bg_stop();
    cast_view = 0;
    cast_view_t0 = 0;
  }
  snprintf(msg, sizeof(msg), I("apps.starting_fmt"), a->name);
  say(msg, C_APPS, 60000);
  int saved_colour = picture_tick(now_ms(), 1);
  int saved_lamp = lamp_tick(now_ms(), 1);
  if (geometry_tick(now_ms(), 1) < 0 || saved_colour < 0 || saved_lamp < 0)
    say(I("disp.notice.save"), C_MUTE, 3000);
  notice_t0 =
      now_ms() - OV_IN; /* at once: this is the last frame before the app */
  ui_frame();
  gfx_release();
  disp_memlock(0); /* the app may need the RAM: what is left may swap */
  int rc = app_launch(a);
  if (gfx_reacquire()) {
    fprintf(stderr, "luxmenu: out of memory after %s\n", a->name);
    exit(1); /* the supervisor (luxmenu --daemon) starts it again */
  }
  disp_memlock(1);
  front_write("menu", NULL, 0);
  last_input = now_ms(); /* idle counts on a menu screen: without this an app
                            that ran longer than the timer ended in Ambient */
  notice_until = 0;
  if (app_error[0]) {
    snprintf(msg, sizeof(msg), "%s: %s", a->name, app_error);
    say(msg, C_WARN, 6000);
  }
  input_flush();
  ui_full_redraw();
  if (!disp_foreground()) { /* switched to the console meanwhile: leave its
                               keyboard alone, and its picture bright */
    ui_suspend(1);
    fade_in_due = instant_go = 0;
    picture_dim(256);
  }
  sys_poll_fast(1);
  sys_poll_slow();
  /* where a drawer pointed, or the phone's "close"/"home" while it ran */
  app_choice(!strcmp(a->file, "hdmi.app")       ? "hdmi"
             : !strcmp(a->file, "dlna.app")     ? "dlna"
             : !strcmp(a->file, "miracast.app") ? "miracast"
                                                : NULL);
  if (ctl_launch[0]) { /* or "launch" another one */
    if (!strcmp(ctl_launch, "hdmi")) {
      ctl_launch[0] = 0;
      source_drawer = qp_open = 0;
      return_receiver = NULL;
      go(S_HDMI);
      hdmi_auto_watch = 1;
      return rc;
    }
    const struct app *b = app_by_id(ctl_launch);

    ctl_launch[0] = 0;
    if (b && !b->needs_missing && b->exec[0] != '@')
      run_app(b);
  }
  return rc;
}

static void boot_choose(int which) {
  static const char *const word[3] = {"linux-persist", "previous", "hcrtos"};
  static const char *const next[3] = {"sys.next.luxmips", "sys.next.prev",
                                      "sys.next.vendor"};
  const char *argv[] = {sys_path("/usr/local/bin/vf-boot"), word[which], NULL};
  char out[512], msg[160];

  if (SI.boot.state == BOOT_READING) {
    say(I("sys.why.reading"), C_SET, 1800);
    return;
  }
  if (which == 1 && !SI.boot.previous_ok) {
    say(I("sys.no_prev"), C_WARN, 4000);
    return;
  }
  say(I("common.saving"), C_SET, 10000);
  ui_frame();
  if (sys_run(argv, out, sizeof(out)) == 0) {
    say(I(next[which]), C_OK, 5000);
  } else {
    char *l = strrchr(out, '\n');

    while (l && l > out && !l[1]) {
      *l = 0;
      l = strrchr(out, '\n');
    }
    snprintf(msg, sizeof(msg), I("sys.boot_failed_fmt"), l ? l + 1 : out);
    say(msg, C_WARN, 6000);
  }
  sys_read_boot();
}

static void power_do(int which) {
  const char *argv[] = {which ? "/sbin/poweroff" : "/sbin/reboot", NULL};

  if (which) { /* as a held POWER key: the off card, light and sound off, then
                  luxpower poweroff (power.c) */
    power_off_now();
    return;
  }
  say(which ? I("sys.switching_off") : I("sys.restarting"), C_WARN, 60000);
  if (!app_settings.active)
    ui_frame();
  if (opt_sim) {
    fprintf(stderr, "luxmenu-sim: would run %s\n", argv[0]);
    return;
  }
  sync();
  sys_run(argv, NULL, 0);
}

static int hold_row(void) /* does OK on the focused row need a 2 s hold? */
{
  return (screen == S_SETTINGS && set_in && set_cat == C_SYSTEM &&
          (set_row == 2 || set_row == 3 || set_row == 4)) ||
         pair_hold();
}

static void ok_hold_done(void) {
  if (pair_hold()) {
    pair_rotate();
    return;
  }
  if (set_cat == C_SYSTEM) {
    if (set_row == 2)
      boot_choose(2);
    else if (set_row == 3)
      power_do(0);
    else if (set_row == 4)
      power_do(1);
  }
}

static void change_hdmi_sharpness(int k) {
  int value =
      k == K_OK ? 5 : clamp(hdmi_sharpness + (k == K_RIGHT ? 1 : -1), 0, 10);
  char text[8];
  snprintf(text, sizeof(text), "%d\n", value);
  if (settings_save_text(HDMI_SHARPNESS_PATH, text))
    say(I("inp.notice.sharpness"), C_WARN, 2500);
  else {
    hdmi_sharpness = value;
    /* An active viewer reads the saved grade. With HDMI closed the
     * preference takes effect the next time the receiver opens. */
    struct sockaddr_un target = {.sun_family = AF_UNIX};
    const char *path = sys_path(HDMI_CONTROL_PATH);
    if (strlen(path) >= sizeof(target.sun_path))
      return;
    strcpy(target.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0) {
      char cmd = HDMI_RELOAD_SHARPNESS;
      if (sendto(fd, &cmd, 1, 0, (struct sockaddr *)&target, sizeof(target)) <
              0 &&
          errno != ENOENT && errno != ECONNREFUSED)
        say(I("inp.notice.sharpness_next"), C_MUTE, 2500);
      close(fd);
    }
  }
}
