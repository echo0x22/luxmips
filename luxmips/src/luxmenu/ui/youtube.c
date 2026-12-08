/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the YouTube TV receiver screen. */

/* ---------------------------------------------------------------- YouTube TV receiver */
#define YT_STATE_PATH "/run/luxyoutube.state"
#define YT_UI_PATH "/run/luxyoutube.ui"

static struct {
  int online;
  char state[24], code[32], peer[96], title[128], quality[24], err[160];
  uint32_t poll_t, ui_t;
} yt;

static void yt_ui_touch(void) {
  int fd = open(sys_path(YT_UI_PATH), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC,
                0644);
  if (fd >= 0) {
    (void)!write(fd, "1\n", 2);
    close(fd);
  }
  yt.ui_t = now_ms();
}

static void yt_ui_clear(void) {
  unlink(sys_path(YT_UI_PATH));
  yt.ui_t = 0;
}

static void yt_poll(void) {
  FILE *f = fopen(sys_path(YT_STATE_PATH), "r");
  char line[256];

  yt.poll_t = now_ms();
  yt.state[0] = yt.code[0] = yt.peer[0] = yt.title[0] = yt.quality[0] =
      yt.err[0] = 0;
  if (!f) {
    yt.online = 0;
    return;
  }
  yt.online = 1;
  while (fgets(line, sizeof(line), f)) {
    line[strcspn(line, "\r\n")] = 0;
    char *eq = strchr(line, '=');
    if (!eq)
      continue;
    *eq++ = 0;
    if (!strcmp(line, "state"))
      snprintf(yt.state, sizeof(yt.state), "%s", eq);
    else if (!strcmp(line, "code"))
      snprintf(yt.code, sizeof(yt.code), "%s", eq);
    else if (!strcmp(line, "peer"))
      snprintf(yt.peer, sizeof(yt.peer), "%s", eq);
    else if (!strcmp(line, "title"))
      snprintf(yt.title, sizeof(yt.title), "%s", eq);
    else if (!strcmp(line, "quality"))
      snprintf(yt.quality, sizeof(yt.quality), "%s", eq);
    else if (!strcmp(line, "error") && eq[0])
      snprintf(yt.err, sizeof(yt.err), "%s", eq);
    else if (!strcmp(line, "lounge_error") && eq[0] && !yt.err[0])
      snprintf(yt.err, sizeof(yt.err), "%s", eq);
  }
  fclose(f);
}

static const char *yt_status_text(void) {
  if (!yt.online || !strcmp(yt.state, "offline"))
    return I("yt.offline");
  if (!strcmp(yt.state, "playing"))
    return I("yt.st.playing");
  if (!strcmp(yt.state, "paused"))
    return I("yt.st.paused");
  if (!strcmp(yt.state, "loading") || !strcmp(yt.state, "buffering") ||
      !strcmp(yt.state, "starting"))
    return I("yt.st.starting");
  if (!strcmp(yt.state, "connected"))
    return I("yt.st.connected");
  if (!strcmp(yt.state, "error"))
    return I("yt.st.error");
  return I("yt.st.ready");
}

static void scene_youtube(void) {
  const char *hl[] = {"BACK", I("hint.return")};
  const int rx = 504, x1 = 1216;
  char fit[192], info[224];

  waiting_left(0);
  g_sprite(sprite_get("wordmark30"), 64, 84, 255);
  status_line(1);

  caps(rx, 168, yt_status_text(),
       (!yt.online || !strcmp(yt.state, "error")) ? C_WARN : C_CAST, 0);
  g_text(FN_H52, rx, 232, "YouTube", C_INK, 255, T_INK);
  draw_wrapped(FN_L24, rx, 272, x1 - rx, 30,
               yt.online ? I("yt.sub") : I("yt.offline"), C_DIM);

  /* TV pairing code card */
  g_rrect(rx, 344, x1, 452, 20, 0, 0x161922, 235);
  g_rrect(rx, 344, x1, 452, 20, F(1.4),
          yt.code[0] ? mix(C_CAST, C_AMBER, 128) : C_LINE, 210);
  caps(rx + 28, 374, I("yt.code_label"), C_LUX, 0);
  g_text(FN_H52, rx + 28, 430, yt.code[0] ? yt.code : I("yt.code_wait"),
         yt.code[0] ? C_INK : C_MUTE, 255, T_TNUM);

  if (yt.err[0]) {
    t_fit(FN_L24, yt.err, 0, x1 - rx, fit, sizeof(fit));
    g_text(FN_L24, rx, 492, fit, C_WARN, 255, 0);
  } else if (yt.title[0]) {
    if (yt.quality[0])
      snprintf(info, sizeof(info), "%s  \xc2\xb7  %s", yt.title, yt.quality);
    else
      snprintf(info, sizeof(info), "%s", yt.title);
    t_fit(FN_L24, info, 0, x1 - rx, fit, sizeof(fit));
    g_text(FN_L24, rx, 492, fit, C_INK, 255, 0);
  } else if (yt.peer[0]) {
    snprintf(info, sizeof(info), "%s: %s", I("yt.st.connected"), yt.peer);
    t_fit(FN_L24, info, 0, x1 - rx, fit, sizeof(fit));
    g_text(FN_L24, rx, 492, fit, C_OK, 255, 0);
  } else {
    t_fit(FN_L24, I("yt.code_hint"), 0, x1 - rx, fit, sizeof(fit));
    g_text(FN_L24, rx, 492, fit, C_MUTE, 255, 0);
  }
  hints(hl, 1);
}
