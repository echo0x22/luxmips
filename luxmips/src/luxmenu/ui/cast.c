/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Cast (casting receivers in the background, the phone QR) and HDMI input. */

/* ---------------------------------------------------------------- Cast and
 * HDMI */
/* Device and lens joined by a dashed beam: every WAIT_EVERY ms a soft luminous
 * pulse runs along the dashes and gathers in the waiting lens. */
#define WAIT_EVERY 6000
#define WAIT_MS 1900
static void waiting_left(int laptop) {
  int cx = A_CX, cy = 344, x0 = 92 + (laptop ? 28 : 14),
      u = (int)((now_ms() - t_start) % WAIT_EVERY);
  int xa0 = x0 + 10, xa1 = cx - A_R - 10;

  g_icon(laptop ? "laptop" : "phone", laptop ? 240 : 200, 20, 92, cy, C_MUTE,
         255);
  g_dashed(xa0, xa1, cy, C_MUTE, F(2), 230, 12, 14, 0);
  lens_main(cx, cy, A_R, 158, 0);
  if (tr.on)
    return;
  if (u < 1000) {
    int k = smooth(u * 256 / 1000), hw = 80,
        at = xa0 - hw + (xa1 - xa0 + 2 * hw) * k / 256, x;

    for (x = xa0; x < xa1;
         x += 26) { /* the dashes of g_dashed: 12 on, 14 off */
      int xb = x + 12 < xa1 ? x + 12 : xa1, l = xb - x;

      if (l <= 0 || at + hw <= x || at - hw >= xb)
        continue;
      g_swell(x * 16, cy * 16, xb * 16, cy * 16, F(10), C_BEAM, 52,
              (at - x) * 4096 / l, hw * 4096 / l);
      g_swell(x * 16, cy * 16, xb * 16, cy * 16, F(3), C_BEAM, 230,
              (at - x) * 4096 / l, hw * 4096 / l);
    }
  }
  if (u >= 750 && u < WAIT_MS) {
    int h = hump((u - 750) * 256 / (WAIT_MS - 750), 80);

    /* Measured on hardware: a single halo ring is visually enough and cheaper. */
    g_ring(F(cx), F(cy), F(A_R + 5), F(5), C_BEAM, h * 46 >> 8);
    g_ring(F(cx), F(cy), F(A_R), F(2.7), C_LUX, h * 90 >> 8);
  }
}

/* Cache the matrix until the LAN address or the single-use Cast link changes.
 */
static int phone_qr(const char *url, int cx, int cy, int size) {
  static char previous[sizeof(SI.cast_qr)];
  static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
  static int n;
  if (strcmp(previous, url)) {
    uint8_t tmp[sizeof(qr)];
    snprintf(previous, sizeof(previous), "%s", url);
    n = previous[0] &&
                qrcodegen_encodeText(previous, tmp, qr, qrcodegen_Ecc_MEDIUM, 1,
                                     8, qrcodegen_Mask_AUTO, false)
            ? qrcodegen_getSize(qr)
            : 0;
  }
  if (!n)
    return 0;
  int scale = size / (n + 8);
  int x0 = cx - n * scale / 2, y0 = cy - n * scale / 2;
  g_rect(x0 - 4 * scale, y0 - 4 * scale, x0 + (n + 4) * scale,
         y0 + (n + 4) * scale, C_INK, 255);
  for (int y = 0; y < n; y++) {
    for (int x = 0; x < n;) {
      if (!qrcodegen_getModule(qr, x, y)) {
        x++;
        continue;
      }
      int first = x++;
      while (x < n && qrcodegen_getModule(qr, x, y))
        x++;
      g_rect(x0 + first * scale, y0 + y * scale, x0 + x * scale,
             y0 + (y + 1) * scale, 0x101010, 255);
    }
  }
  return 1;
}

static int cast_row, cast_view;
static uint32_t cast_view_t0, cast_bg_poll_t;
static pid_t cast_bg_pid;
static char cast_bg_state[24], cast_bg_peer[96], cast_bg_pin[16];
static int cast_bg_playing;
static const struct {
  const char *id, *bin, *arg, *status, *title, *help, *hint;
} cast_receivers[] = {
    {"miracast", "/usr/local/bin/luxmiracast", "--no-ui", "/run/luxmiracast.status",
     "cast.miracast.title", "cast.miracast.help", "cast.miracast.hint"},
    {"dlna", "/usr/local/bin/luxdlna", "--headless", "/run/luxdlna.state",
     "cast.dlna.title", "cast.dlna.help", "cast.dlna.hint"},
    {"airplay", "/usr/local/bin/luxairgroup", "--headless", "/run/luxairgroup.state",
     "cast.airplay.title", "cast.airplay.help", NULL},
};

static const char *cast_lat_label(unsigned idx) {
  static const char *const keys[5] = {"cast.lat.0", "cast.lat.1", "cast.lat.2",
                                      "cast.lat.3", "cast.lat.4"};
  return I(keys[idx < 5 ? idx : 0]);
}

/* The receivers name their states themselves: luxdlna writes "ask", luxmiracast
 * "asking" while the sender waits for OK or BACK. */
static int cast_bg_asking(void) {
  return !strcmp(cast_bg_state, "ask") || !strcmp(cast_bg_state, "asking");
}

static void cast_bg_reclaim(void) {
#ifndef LUXMENU_SIM
  if (!cast_bg_playing)
    return;
  cast_bg_playing = 0;
  app_cast_close(); /* its overlays off first */
  ui_fade_black();
  disp_reclaim();
  if (gfx_reacquire()) { /* as run_app(): the next frame has no canvas */
    fprintf(stderr, "luxmenu: out of memory after casting\n");
    if (cast_bg_pid > 0)
      kill(cast_bg_pid, SIGKILL);
    exit(1); /* the supervisor (luxmenu --daemon) starts it again */
  }
  disp_memlock(1);
  front_write("menu", NULL, 0);
  input_flush();
  ui_full_redraw();
  last_input = now_ms(); /* idle counts from when the menu is back */
#else
  cast_bg_playing = 0;
#endif
}

static void cast_bg_stop(void) {
  if (cast_bg_pid > 0) {
    int reaped = 0;
    kill(cast_bg_pid, SIGTERM);
    for (int i = 0; i < (cast_view == 3 ? 150 : 25) && !reaped; i++) {
      reaped = waitpid(cast_bg_pid, NULL, WNOHANG) == cast_bg_pid;
      if (!reaped) usleep(10000);
    }
    if (!reaped) { /* reap it here: a zombie child still counts as "running" for luxcastd */
      kill(cast_bg_pid, SIGKILL);
      while (waitpid(cast_bg_pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    cast_bg_pid = 0;
  }
  cast_bg_reclaim();
  cast_bg_state[0] = cast_bg_peer[0] = cast_bg_pin[0] = 0;
}

static void cast_bg_start(int view) {
  cast_bg_stop();
  cast_view = view;
  cast_view_t0 = now_ms() ? now_ms() : 1;
  snprintf(cast_bg_state, sizeof(cast_bg_state), "waiting");
#ifndef LUXMENU_SIM
  const char *bin = cast_receivers[view - 1].bin;
  const char *arg = cast_receivers[view - 1].arg;
  if (access(bin, X_OK)) {
    say(I("apps.not_ready"), C_WARN, 2500);
    cast_view = 0;
    return;
  }
  /* A receiver that had to be killed leaves its last state behind ("playing"
   * would hand the screen to nobody): only this one's own file counts. */
  unlink(cast_receivers[view - 1].status);
  pid_t parent = getpid();
  pid_t p = fork();
  if (p == 0) {
    signal(SIGTERM, SIG_DFL);
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent)
      _exit(127);
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
      dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
      if (fd > 2) close(fd);
    }
    execl(bin, bin, arg, (char *)NULL);
    _exit(127);
  }
  if (p > 0) {
    cast_bg_pid = p;
  } else { /* no receiver: no waiting view that nothing would ever answer */
    cast_bg_state[0] = 0;
    cast_view = 0;
    say(I("apps.not_ready"), C_WARN, 2500);
  }
#endif
}

void ui_cast_shutdown(void) {
  /* Display teardown follows. There is no next menu frame to allocate. */
  cast_bg_playing = 0;
  cast_bg_stop();
}

static void cast_bg_poll(void) {
  if (cast_bg_pid <= 0)
    return;
  int st;
  if (waitpid(cast_bg_pid, &st, WNOHANG) == cast_bg_pid) {
    cast_bg_pid = 0;
    cast_bg_reclaim(); /* with disp_reclaim(): it had the screen */
    cast_bg_state[0] = cast_bg_peer[0] = cast_bg_pin[0] = 0;
    cast_view = 0;
    cast_view_t0 = now_ms() ? now_ms() : 1;
    crisp_due = 1;
    return;
  }
  const char *path = sys_path(cast_receivers[cast_view - 1].status);
  FILE *f = fopen(path, "r");
  if (!f)
    return;
  char nstate[24] = "", npeer[96] = "", npin[16] = "", line[192];
  while (fgets(line, sizeof(line), f)) {
    char *nl = strchr(line, '\n');
    if (nl) *nl = 0;
    if (!strncmp(line, "state=", 6))
      snprintf(nstate, sizeof(nstate), "%s", line + 6);
    else if (!strncmp(line, "peer=", 5))
      snprintf(npeer, sizeof(npeer), "%s", line + 5);
    else if (!strncmp(line, "pin=", 4))
      snprintf(npin, sizeof(npin), "%s", line + 4);
  }
  fclose(f);
  if (strcmp(nstate, cast_bg_state) || strcmp(npeer, cast_bg_peer) ||
      strcmp(npin, cast_bg_pin)) {
    snprintf(cast_bg_state, sizeof(cast_bg_state), "%s", nstate);
    snprintf(cast_bg_peer, sizeof(cast_bg_peer), "%s", npeer);
    snprintf(cast_bg_pin, sizeof(cast_bg_pin), "%s", npin);
    crisp_due = 1;
  }
#ifndef LUXMENU_SIM
  int want_video = !strcmp(cast_bg_state, "starting") || !strcmp(cast_bg_state, "playing");
  if (want_video && !cast_bg_playing) {
    const struct app *a = app_by_id(cast_receivers[cast_view - 1].id);
    cast_bg_playing = 1;
    gfx_release();
    disp_memlock(0);
    disp_release();
    front_write("app", a, (int)cast_bg_pid);
  } else if (!want_video && cast_bg_playing) {
    cast_bg_reclaim();
  }
#endif
}

/* luxcastd writes its state as one English word; the page shows it in the menu's language */
static const char *cast_state_text(const char *s) {
  if (!strcmp(s, "waiting")) return I("cast.waiting");
  if (!strcmp(s, "casting")) return I("cast.state.casting");
  if (!strcmp(s, "pairing")) return I("cast.state.pairing");
  if (!strcmp(s, "code")) return I("cast.state.code");
  return s;
}

static void scene_cast(void) {
  const char *hl_open[] = {"UD", I("hint.choose"), "OK", I("hint.open"),
                           "BACK", I("hint.return")};
  const char *hl_buf[] = {"UD", I("hint.choose"), "LR", I("hint.buffer"),
                          "BACK", I("hint.return")};
  const char *hl_wait[] = {"BACK", I("hint.return")};
  const char *hl_ask[] = {"OK", I("cast.allow"), "BACK", I("cast.deny")};
  const int x0 = 504, x1 = 1216;
  const int rows = 4, row_y0 = 338, row_dy = 56;
  cast_row = clamp(cast_row, 0, rows - 1);
  int online = SI.cast_state[0] != 0;
  char buf[256];

  /* Always keep the optical lens & phone icon on the left untouched. */
  waiting_left(0);
  g_sprite(sprite_get("wordmark30"), 64, 84, 255);
  status_line(1);

  int vp = cast_view_t0 ? clamp((int)(now_ms() - cast_view_t0) * 256 / 180, 0, 256) : 256;
  int ve = smooth(vp);
  int ox = (256 - ve) * 24 / 256;
  int al = 30 + 225 * ve / 256;
  int rx = x0 + ox;

  if (cast_view != 0) {
    int index = cast_view - 1;
    int is_ask = cast_bg_asking();
    int is_conn = !strcmp(cast_bg_state, "forming") || !strcmp(cast_bg_state, "rtsp") ||
                  !strcmp(cast_bg_state, "starting") ||
                  !strcmp(cast_bg_state, "connecting"); /* luxmiracast state */
    const char *cap = is_ask ? I("cast.ask") : is_conn ? I("cast.connecting") : I("cast.waiting");
    const char *title = (is_ask && cast_bg_peer[0])
                            ? cast_bg_peer
                            : I(cast_receivers[index].title);
    caps(rx, 168, cap, C_CAST, 0);
    g_text(FN_H52, rx, 236, title, C_INK, al, T_INK);
    t_fit(FN_L24, I(cast_receivers[index].help), 0,
          x1 - rx, buf, sizeof(buf));
    g_text(FN_L24, rx, 276, buf, C_DIM, al, T_INK);
    g_rect(rx, 316, x1, 317, C_LINE, 110 * al / 255);
    if (cast_bg_pin[0]) {
      int pin_w = clamp(t_width(FN_H52, cast_bg_pin, 0) + 64, 240, x1 - rx);
      g_rrect(rx, 344, rx + pin_w, 444, 12, F(1.5), mix(C_LINE, C_CAST, 120), al);
      g_text(FN_H52, rx + pin_w / 2, 412, cast_bg_pin, C_LUX, al, T_MID);
    }
    if (cast_receivers[index].hint) {
      t_fit(FN_S22, I(cast_receivers[index].hint), 0, x1 - rx, buf, sizeof(buf));
      g_text(FN_S22, rx, cast_bg_pin[0] ? 492 : 368, buf, C_DIM, al, 0);
    }
    if (cast_view == 3 && cast_bg_pin[0]) {
      if (strlen(cast_bg_pin) == 4)
        snprintf(buf, sizeof(buf), "LuxMIPS Screen Mirroring");
      else
        snprintf(buf, sizeof(buf), "%s  ·  %s", I("media.music"), I("media.videos"));
      g_text(FN_S22, rx, 492, buf, C_DIM, al, 0);
    }
    if (SI.ip[0]) {
      snprintf(buf, sizeof(buf), "luxmips.local  ·  %s", SI.ip);
      g_text(FN_S22, rx, cast_bg_pin[0] ? 528 : 408, buf, C_MUTE, al, 0);
    }
    hints(is_ask ? hl_ask : hl_wait, is_ask ? 2 : 1);
    return;
  }

  if (!tr.on && SI.cast_qr[0])
    phone_qr(SI.cast_qr, 1134, 224, 156);
  caps(rx, 168, online ? cast_state_text(SI.cast_state) : I("cast.offline"), C_CAST, 0);
  g_text(FN_H52, rx, 232, I("cast.title"), C_INK, al, T_INK);
  t_fit(FN_L24, SI.cast_web[0] ? SI.cast_web : I("cast.scan"), 0,
        SI.cast_qr[0] ? 520 : (x1 - rx), buf, sizeof(buf));
  g_text(FN_L24, rx, 268, buf, C_DIM, al, T_INK);

  const char *help_desc = "";
  static struct tween tcast;
  int fy = tween(&tcast, row_y0 + cast_row * row_dy);

  g_plate(rx - 16, fy - 30, x1, fy + 20, C_CAST, 28 * al / 255, 36 * al / 255);
  g_line2((rx - 16) * 16, (fy - 22) * 16, (rx - 16) * 16, (fy + 12) * 16,
          40, C_CAST, al, 0);
  for (int i = 0; i < rows; i++) {
    int y = row_y0 + i * row_dy, on = i == cast_row;
    const struct app *a = i < 3 ? app_by_id(cast_receivers[i].id) : NULL;
    const char *label = I(i < 3 ? cast_receivers[i].title : "cast.buffer");

    if (!on)
      g_rect(rx, y + 20, x1, y + 21, C_LINE, 110 * al / 255);
    g_text(on ? FN_R28B : FN_R28, rx, y, label, on ? C_INK : C_DIM, al, 0);
    if (i < 3) {
      if (a && a->needs_missing)
        caps(x1 - 8, y - 2, I("apps.not_ready"), C_MUTE, T_RIGHT);
      else
        g_icon("chev", 90, 20, x1 - 18, y - 9, on ? C_CAST : C_MUTE, al);
      if (on)
        help_desc = I(cast_receivers[i].help);
    } else {
      g_text(FN_L24, x1 - 8, y, cast_lat_label(SI.cast_latency),
             on ? C_CAST : C_DIM, al, T_RIGHT);
      if (on)
        help_desc = I("cast.laptop_sub");
    }
  }
  if (help_desc[0]) {
    t_fit(FN_S22, help_desc, 0, x1 - rx, buf, sizeof(buf));
    g_text(FN_S22, rx, 580, buf, C_MUTE, al, 0);
  }
  hints(cast_row == rows - 1 ? hl_buf : hl_open, 3);
}

static struct hdmi_status hdmi;
static int hdmi_ready, hdmi_offer, hdmi_busy, hdmi_reply = -1;
static pid_t hdmi_child;
static const char *hdmi_result;
static uint32_t hdmi_checked;
static int hdmi_auto_watch;
static int hdmi_direct, hdmi_1080;
static int hdmi_sharpness = 5;
static const char hdmi_pref[] = "/var/lib/luxmips/hdmi-direct";

/* Safe Mode (luxmips/src/safemode) does not mount the main root: it reads the HDMI choice from
 * the stick's FAT partition, as the loader reads vf320.chime. "direct" (the source mirrors rows)
 * or "upright"; written only when it changes. */
static void hdmi_mirror_vfboot(int direct) {
  const char *want = direct ? "direct\n" : "upright\n";
  char have[16] = "";
  FILE *f = fopen(sys_path("/mnt/vfboot/vf320.hdmi"), "r");
  if (f) {
    if (!fgets(have, sizeof(have), f))
      have[0] = 0;
    fclose(f);
  }
  if (!strcmp(have, want) || access(sys_path("/mnt/vfboot/vf320.boot"), F_OK))
    return; /* VFBOOT not mounted: nothing to report. */
  f = fopen(sys_path("/mnt/vfboot/vf320.hdmi"), "w");
  if (!f)
    return;
  fputs(want, f);
  fflush(f);
  fsync(fileno(f));
  fclose(f);
}

/* The CLI rechecks ownership under an exclusive lock before the HPD pulse. */
static int hdmi_output_busy(void) {
  int fd = open(sys_path("/run/lxrx.lock"), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return errno != ENOENT;
  int busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
  close(fd);
  return busy;
}

static void hdmi_refresh(void) {
  hdmi_ready = hdmi_read_status(sys_path(HDMI_STATUS), &hdmi) == 0 &&
               !access(sys_path("/usr/local/bin/luxhdmi"), X_OK) &&
               (!hdmi.stream || !access(sys_path("/dev/luxhdmi"), R_OK));
  hdmi_offer =
      hdmi_ready && !hdmi.stream &&
      !access(sys_path("/sys/devices/platform/hc16xx-hdmirx/events"), R_OK) &&
      !access(sys_path("/sys/devices/platform/hc16xx-hdmirx/diagnostic"),
              R_OK | W_OK);
  hdmi_busy = hdmi_offer && (strcmp(hdmi.state, "off") || hdmi_output_busy());
  if ((!hdmi_ready || !hdmi.plugged) && hdmi_reply < 0)
    hdmi_result = NULL;
  hdmi_1080 = hdmi_direct && !access(sys_path("/dev/luxhdmi-1080"), R_OK);
  hdmi_checked = now_ms();
}

static void hdmi_poll_reply(void) {
  char buf[32];
  ssize_t n = read(hdmi_reply, buf, sizeof(buf) - 1);
  if (n < 0 && (errno == EAGAIN || errno == EINTR))
    return;
  close(hdmi_reply);
  hdmi_reply = -1;
  hdmi_checked = 0;
  buf[n > 0 ? n : 0] = 0;
  if (!strcmp(buf, "requested\n"))
    hdmi_result = "hdmi.res.requested";
  else if (!strcmp(buf, "no-request\n"))
    hdmi_result = "hdmi.res.no_request";
  else if (!strcmp(buf, "busy\n"))
    hdmi_result = "hdmi.res.busy";
  else if (!strcmp(buf, "no-source\n"))
    hdmi_result = "hdmi.res.no_source";
  else if (!strcmp(buf, "unknown\n"))
    hdmi_result = "hdmi.res.unknown";
  else
    hdmi_result = "hdmi.res.fail";
  if (screen == S_HDMI)
    crisp_due = 1;
}

static void hdmi_connect(void) {
  int fds[2];
  if (hdmi_child > 0)
    return;
  if (pipe(fds))
    goto fail;
  if (fcntl(fds[0], F_SETFL, O_NONBLOCK) || fcntl(fds[0], F_SETFD, FD_CLOEXEC))
    goto close_pipe;
  pid_t pid = fork();
  if (pid < 0)
    goto close_pipe;
  if (!pid) {
    close(fds[0]);
    if (dup2(fds[1], STDOUT_FILENO) < 0)
      _exit(127);
    close(fds[1]);
    execl(sys_path("/usr/local/bin/luxhdmi"), "luxhdmi", "connect",
          (char *)NULL);
    _exit(127);
  }
  close(fds[1]);
  hdmi_reply = fds[0];
  hdmi_child = pid;
  hdmi_result = NULL;
  return;
close_pipe:
  close(fds[0]);
  close(fds[1]);
fail:
  hdmi_result = "hdmi.res.start_fail";
}

static void scene_hdmi(void) {
  const char *idle[] = {"BACK", I("hint.return"), "MENU", I("hint.pic_sound")};
  const char *connected[] = {"OK", I("hint.watch_hdmi"), "BACK",
                             I("hint.return")};
  const char *connect[] = {"OK", I("hint.send_modes"), "BACK",
                           I("hint.return")};
  int x = 560;
  waiting_left(1);
  g_sprite(sprite_get("wordmark30"), 64, 84, 255);
  status_line(1);
  caps(x, 176,
       hdmi_reply >= 0 ? I("hdmi.cap.connecting")
       : !hdmi_ready   ? I("hdmi.cap.unavail")
       : hdmi.plugged  ? I("hdmi.cap.connected")
                       : I("hdmi.cap.waiting"),
       C_HDMI, 0);
  g_text(FN_H52, x, 244, I("hdmi.title"), C_INK, 255, T_INK);
  const char *message;
  if (hdmi_reply >= 0)
    message = I("hdmi.msg.waiting_modes");
  else if (!hdmi_ready)
    message = I("hdmi.msg.unavail");
  else if (!hdmi.plugged)
    message = I("hdmi.msg.connect");
  else if (hdmi_result)
    message = I(hdmi_result);
  else if (hdmi.stream)
    message = I("hdmi.msg.opening");
  else if (hdmi_busy)
    message = I("hdmi.msg.busy");
  else if (hdmi_offer)
    message = I("hdmi.msg.offer");
  else
    message = I("hdmi.msg.no_neg");
  g_text(FN_L24, x, 306, message, C_DIM, 255, 0);
  g_text(FN_R28B, x, 414, I("hdmi.pref_mode"), C_INK, 255, 0);
  g_text(FN_L24, x, 460,
         hdmi_1080 ? "1920 × 1080 at 60 Hz" : "1280 × 720 at 60 Hz", C_DIM, 255,
         0);
  if (hdmi_ready && !hdmi.stream)
    g_text(FN_L24, x, 540, I("hdmi.no_capture"), C_DIM, 255, 0);
  else if (hdmi_ready && hdmi.plugged)
    g_text(FN_L24, x, 540, I("hdmi.hold_back"), C_DIM, 255, 0);
  hints(hdmi_reply >= 0 || !hdmi_ready || !hdmi.plugged ? idle
        : hdmi.stream                                   ? connected
        : hdmi_offer && !hdmi_busy                      ? connect
                                                        : idle,
        2);
}

static void go_home(void);

static void hdmi_open(void) {
  struct app a = {.file = "hdmi.app",
                  .exec = "/usr/local/bin/luxhdmi",
                  .media_arg = "watch",
                  .extra_arg = hdmi_direct ? "--source-vflip" : NULL,
                  .leave_hold = 1};
  snprintf(a.name, sizeof(a.name), "%s", I("hdmi.title"));
  if (hdmi_reply >= 0)
    return;
  hdmi_refresh();
  if (!hdmi_ready)
    say(I("hdmi.notice.unavail"), C_WARN, 2500);
  else if (!hdmi.plugged)
    say(I("hdmi.notice.no_src"), C_MUTE, 2500);
  else if (hdmi.stream) {
    /* A failed acquisition or a deliberate exit must wait for an explicit
     * retry. */
    hdmi_auto_watch = 0;
    int failed = run_app(&a);
    hdmi_result = failed ? "hdmi.res.no_pic" : "hdmi.res.watch_again";
    if (!failed && screen == S_HDMI && !qp_open && !source_drawer)
      go_home();
  } else if (hdmi_busy)
    say(I("hdmi.notice.busy"), C_WARN, 2500);
  else if (hdmi_offer)
    hdmi_connect();
  else
    say(I("hdmi.notice.no_conn"), C_WARN, 2500);
}
