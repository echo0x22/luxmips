/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Wi-Fi setup (list, actions, password) and the phone pairing card. */

enum { W_LIST, W_ACTIONS, W_PASSWORD, W_INFO };
static int wifi_view, wifi_row, wifi_off, wifi_act_row, wifi_replace;
static struct keyboard editor;
enum { EDIT_NONE, EDIT_PASSWORD, EDIT_FIND, EDIT_GAME_FIND, EDIT_LUANTI, EDIT_MKDIR, EDIT_RENAME };
static char find_error[96];
#define WIFI_VISIBLE 5
#define WIFI_ROW_Y0 264
#define WIFI_ROW_H 56

/* The phone remote's pairing link on the network details. luxremote writes its
 * URL (http://<name>:8320/#t=<token>) as the single line of /run/luxremote.url
 * and replaces the file when the address moves or the token is rotated; no file
 * means the remote is off. The QR carries that token to the landing page, so
 * the phone arrives paired. The token is a secret: never drawn as text, never
 * logged. */
#define PAIR_URL_FILE "/run/luxremote.url"
#define PAIR_TOKEN_LEN 22
static char pair_token[PAIR_TOKEN_LEN + 1]; /* "": the plain address */
static int pair_have;                       /* the file is there */
static uint32_t pair_checked; /* now_ms() of the last look; 0: look now */
static struct {
  long long sec, nsec, ino, size;
} pair_stamp;
static pid_t pair_child; /* luxremote --rotate */
static uint32_t pair_child_t0;

static int pair_view(void) {
  return screen == S_SETTINGS && set_in && set_cat == C_WIFI &&
         wifi_view == W_INFO;
}

/* OK held there: a new code, every paired phone has to scan again */
static int pair_hold(void) { return pair_view() && pair_have; }

/* a stat() about once a second while the screen is shown (tick()); the file is
 * read only when it was replaced */
static void pair_refresh(void) {
  const char *path = sys_path(PAIR_URL_FILE);
  char line[160], token[PAIR_TOKEN_LEN + 1] = "", *t;
  struct stat st;
  ssize_t n;
  int fd, i;

  pair_checked = now_ms() ? now_ms() : 1;
  if (stat(path, &st) || !S_ISREG(st.st_mode)) {
    if (pair_have || pair_token[0])
      crisp_due = 1;
    pair_have = 0;
    pair_token[0] = 0;
    return;
  }
  if (pair_have && pair_stamp.sec == (long long)st.st_mtim.tv_sec &&
      pair_stamp.nsec == (long long)st.st_mtim.tv_nsec &&
      pair_stamp.ino == (long long)st.st_ino &&
      pair_stamp.size == (long long)st.st_size)
    return;
  fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0 || fstat(fd, &st)) { /* gone meanwhile: the next look decides */
    if (fd >= 0)
      close(fd);
    return;
  }
  n = read(fd, line, sizeof(line) - 1);
  close(fd);
  line[n > 0 ? n : 0] = 0;
  t = strstr(line, "#t=");
  if (t) { /* exactly 22 of [A-Za-z0-9_-], then the end of the line */
    t += 3;
    for (i = 0; i < PAIR_TOKEN_LEN &&
                ((t[i] >= 'A' && t[i] <= 'Z') || (t[i] >= 'a' && t[i] <= 'z') ||
                 (t[i] >= '0' && t[i] <= '9') || t[i] == '_' || t[i] == '-');
         i++)
      ;
    if (i == PAIR_TOKEN_LEN && (!t[i] || t[i] == '\n' || t[i] == '\r'))
      memcpy(token, t, PAIR_TOKEN_LEN);
  }
  if (!pair_have || strcmp(token, pair_token))
    crisp_due = 1;
  memcpy(pair_token, token, sizeof(pair_token));
  pair_have = 1;
  pair_stamp.sec = (long long)st.st_mtim.tv_sec;
  pair_stamp.nsec = (long long)st.st_mtim.tv_nsec;
  pair_stamp.ino = (long long)st.st_ino;
  pair_stamp.size = (long long)st.st_size;
}

/* As hdmi_connect(): started here, collected in ui_tick(), the frames go on. */
static void pair_rotate(void) {
  const char *bin = sys_path("/usr/local/bin/luxremote");
  pid_t pid;

  if (pair_child > 0 || !pair_have)
    return;
  pid = fork();
  if (pid < 0) {
    say(I("wifi.notice.unpair_fail"), C_WARN, 3500);
    return;
  }
  if (!pid) {
    int fd = open("/dev/null", O_RDWR);

    if (fd >= 0) {
      dup2(fd, 0);
      dup2(fd, 1);
      dup2(fd, 2);
      if (fd > 2)
        close(fd);
    }
    execl(bin, "luxremote", "--rotate", (char *)NULL);
    _exit(127);
  }
  pair_child = pid;
  pair_child_t0 = now_ms();
}

static void pair_collect(void) {
  int st = 0;
  pid_t w;

  if (pair_child <= 0)
    return;
  w = waitpid(pair_child, &st, WNOHANG);
  if (!w || (w < 0 && errno == EINTR)) {
    if (now_ms() - pair_child_t0 >= 10000) /* stuck: the next look reaps it */
      kill(pair_child, SIGKILL);
    return;
  }
  pair_child = 0;
  pair_checked = 0; /* the new code: look at once */
  crisp_due = 1;
  if (w > 0 && WIFEXITED(st) && !WEXITSTATUS(st))
    say(I("wifi.notice.unpaired"), C_OK, 4000);
  else
    say(I("wifi.notice.unpair_fail"), C_WARN, 3500);
}

static int wifi_row_y(int slot) { return WIFI_ROW_Y0 + slot * WIFI_ROW_H; }
static int wifi_act_y(int row) { return 276 + row * SET_PITCH; }
static int wifi_list_count(void) {
  return wifi_list.n + 2;
} /* networks + Rescan + Details/QR */

static void wifi_clamp_scroll(void) {
  int total = wifi_list_count();
  wifi_row = clamp(wifi_row, 0, total - 1);
  if (wifi_row < wifi_off)
    wifi_off = wifi_row;
  if (wifi_row >= wifi_off + WIFI_VISIBLE)
    wifi_off = wifi_row - WIFI_VISIBLE + 1;
  if (wifi_off < 0)
    wifi_off = 0;
  if (total > WIFI_VISIBLE && wifi_off > total - WIFI_VISIBLE)
    wifi_off = total - WIFI_VISIBLE;
  if (total <= WIFI_VISIBLE)
    wifi_off = 0;
}

static void wifi_maybe_autoscan(void) {
  if (wifi_busy)
    return;
  if (wifi_last_scan_ms && now_ms() - wifi_last_scan_ms < 30000u)
    return;
  const char *iface = !strncmp(SI.ifname, "wlan", 4) ? SI.ifname : "wlan0";
  char path[64];
  snprintf(path, sizeof(path), "/run/wpa_supplicant/%s", iface);
  if (access(sys_path(path), F_OK) == 0)
    wifi_scan_start();
}

static void close_editor(void) {
  kb_clear(&editor);
  editing = EDIT_NONE;
  wifi_replace = 0;
  if (wifi_view == W_PASSWORD)
    wifi_view = W_LIST;
  find_error[0] = 0;
}

static const char *wifi_kind(const struct wifi_network *n) {
  switch (n->security) {
  case VF_WIFI_OPEN:
    return I("wifi.sec.open");
  case VF_WIFI_PSK:
    return "WPA2";
  case VF_WIFI_SAE:
    return "WPA3";
  default:
    return I("wifi.sec.enterprise");
  }
}

static const char *wifi_quality(int rssi) {
  return rssi >= -55   ? I("wifi.q.excellent")
         : rssi >= -67 ? I("wifi.q.good")
         : rssi >= -75 ? I("wifi.q.fair")
                       : I("wifi.q.weak");
}

static int wifi_bars_level(int rssi) {
  if (!rssi)
    return 0;
  return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -75 ? 2 : 1;
}

/* Crisp 4-bar signal meter, right edge at x_right, baseline at y. */
static void wifi_signal_bars(int x_right, int y, int rssi, int connected,
                             int on) {
  int lvl = wifi_bars_level(rssi);
  uint32_t lit = connected ? mix(C_OK, C_INK, 70) : on ? C_LUX : C_DIM;
  int x0 = x_right - 25;
  for (int b = 0; b < 4; b++) {
    int h = 5 + b * 4;
    int bx = x0 + b * 7;
    g_rect(bx, y - h, bx + 4, y, b < lvl ? lit : C_LINE, b < lvl ? 255 : 210);
  }
}

enum { WA_CONNECT, WA_DISCONNECT, WA_PASSWORD, WA_FORGET, WA_INFO, WA_CANCEL };

static int wifi_actions_for(const struct wifi_network *ap, int out[5],
                            const char *labels[5], const char *descs[5]) {
  int n = 0;
  if (ap->connected) {
    out[n] = WA_DISCONNECT;
    labels[n] = I("wifi.disconnect");
    descs[n] = I("wifi.help.act.disconnect");
    n++;
    if (ap->security == VF_WIFI_PSK || ap->security == VF_WIFI_SAE) {
      out[n] = WA_PASSWORD;
      labels[n] = I("wifi.change_pass");
      descs[n] = I("wifi.help.act.chpass_conn");
      n++;
    }
    out[n] = WA_FORGET;
    labels[n] = I("wifi.forget");
    descs[n] = I("wifi.help.act.forget_conn");
    n++;
    out[n] = WA_INFO;
    labels[n] = I("wifi.details_short");
    descs[n] = I("wifi.help.act.info");
    n++;
  } else if (ap->saved_id >= 0) {
    out[n] = WA_CONNECT;
    labels[n] = I("wifi.connect");
    descs[n] = I("wifi.help.act.connect");
    n++;
    if (ap->security == VF_WIFI_PSK || ap->security == VF_WIFI_SAE) {
      out[n] = WA_PASSWORD;
      labels[n] = I("wifi.change_pass");
      descs[n] = I("wifi.help.act.chpass_saved");
      n++;
    }
    out[n] = WA_FORGET;
    labels[n] = I("wifi.forget");
    descs[n] = I("wifi.help.act.forget_saved");
    n++;
  } else {
    out[n] = WA_CONNECT;
    labels[n] = I("wifi.connect_open");
    descs[n] = I("wifi.help.act.connect_open");
    n++;
    out[n] = WA_CANCEL;
    labels[n] = I("common.cancel");
    descs[n] = I("wifi.help.act.cancel");
    n++;
  }
  return n;
}

static void wifi_header_bar(void) {
  const int x = R_X + 8;
  /* fit: t_fit() must not write into its own source (the line came out empty)
   */
  char status[288], fit[288], ssid_fit[80];
  uint32_t dot_col = wifi_busy ? C_AMBER : SI.have_wifi ? C_OK : C_MUTE;

  g_disc((x + 6) * 16, 170 * 16, F(5), dot_col, 255);
  t_fit(FN_R28B, SI.have_wifi ? SI.ssid : I("common.not_connected"), 0, 390,
        ssid_fit, sizeof(ssid_fit));
  g_text(FN_R28B, x + 22, 180, ssid_fit, SI.have_wifi ? C_INK : C_DIM, 255, 0);
  if (SI.have_wifi)
    wifi_signal_bars(R_END - 8, 179, SI.rssi, 1, 1);
  if (SI.have_ip)
    g_text(FN_M22, SI.have_wifi ? R_END - 46 : R_END - 8, 179, mdns_name(),
           C_DIM, 255, T_RIGHT);

  if (wifi_busy) {
    static const char *const dots[4] = {"", ".", "..", "..."};
    snprintf(status, sizeof(status), "%s%s", wifi_message,
             dots[(now_ms() / 320) & 3]);
    t_fit(FN_S22, status, 0, R_END - x - 12, fit, sizeof(fit));
    g_text(FN_S22, x + 22, 208, fit, C_LUX, 255, 0);
  } else if (wifi_message[0]) {
    t_fit(FN_S22, wifi_message, 0, R_END - x - 12, status, sizeof(status));
    int warn = wifi_message_warn;
    g_text(FN_S22, x + 22, 208, status, warn ? C_WARN : C_DIM, 255, 0);
  } else if (SI.have_wifi) {
    if (SI.rssi && SI.gateway[0])
      snprintf(status, sizeof(status),
               "%s \xc2\xb7 %s (%d dBm) \xc2\xb7 gw %s",
               I("common.connected"), wifi_quality(SI.rssi), SI.rssi,
               SI.gateway);
    else if (SI.rssi)
      snprintf(status, sizeof(status), "%s \xc2\xb7 %s (%d dBm)",
               I("common.connected"), wifi_quality(SI.rssi), SI.rssi);
    else
      snprintf(status, sizeof(status), "%s", I("common.connected"));
    t_fit(FN_S22, status, 0, R_END - x - 12, fit, sizeof(fit));
    g_text(FN_S22, x + 22, 208, fit, C_MUTE, 255, 0);
  } else {
    g_text(FN_S22, x + 22, 208, I("wifi.select_below"), C_MUTE, 255, 0);
  }
  g_line2(R_X * 16, 224 * 16, R_END * 16, 224 * 16, F(1.5), C_LINE, 215, 0);
}

static void wifi_info_draw(void) {
  char sig[48], url[48], qr[80], fit[160];
  const char *rows[5][4];
  int w;

  caps(R_X + 8, 178,
       SI.have_wifi ? I("common.connected") : I("common.not_connected"),
       SI.have_wifi ? mix(C_OK, C_INK, 90) : C_MUTE, 0);
  g_text(FN_T36B, R_X + 8, 234,
         SI.have_wifi ? SI.ssid : I("common.not_connected"),
         SI.have_wifi ? C_INK : C_DIM, 255, 0);
  if (SI.have_wifi && SI.rssi)
    snprintf(sig, sizeof(sig), "%d dBm \xc2\xb7 %s", SI.rssi,
             wifi_quality(SI.rssi));
  else
    snprintf(sig, sizeof(sig), "\xe2\x80\x94");
  rows[0][0] = I("wifi.info.signal");
  rows[0][1] = sig;
  rows[1][0] = I("wifi.info.address");
  rows[1][1] = SI.have_ip ? SI.ip : I("common.none");
  rows[2][0] = I("wifi.info.gateway");
  rows[2][1] = SI.gateway[0] ? SI.gateway : I("common.none");
  rows[3][0] = I("wifi.info.interface");
  rows[3][1] = SI.ifname[0] ? SI.ifname : "wlan0";
  rows[4][0] = I("wifi.info.adapter");
  rows[4][1] = "RTL8733BU (USB)";
  for (int i = 0; i < 5; i++)
    rows[i][2] = rows[i][3] = NULL;
  kv_rows((const char *const(*)[4])rows, 5, 294, 48);
  caps(R_X + 8, 594, I("wifi.info.phone_qr"), C_LUX, 0);
  if (SI.have_ip) {
    snprintf(url, sizeof(url), "http://%s/", mdns_name());
    /* the code pairs (the landing page hands #t= on to the remote); the line
     * under it stays the plain address */
    snprintf(qr, sizeof(qr), "%s#t=%s", url, pair_token);
    phone_qr(pair_token[0] ? qr : url, 1104, 404, 224);
    w = g_text(FN_S22, R_X + 8, 624, url, C_INK, 255, 0);
  } else {
    w = g_text(FN_S22, R_X + 8, 624, I("wifi.info.wait_ip"), C_DIM, 255, 0);
  }
  if (pair_have) { /* the remote runs: OK held, as the rows of System */
    t_fit(FN_S22, I("wifi.info.unpair_hint"), 0, 1172 - (R_X + 8 + w + 28), fit,
          sizeof(fit));
    g_text(FN_S22, 1172, 624, fit, C_DIM, 255, T_RIGHT);
    hold_ring(624, 1);
  }
}

static void wifi_actions_draw(void) {
  if (wifi_row < 0 || wifi_row >= wifi_list.n) {
    wifi_view = W_LIST;
    return;
  }
  const struct wifi_network *ap = &wifi_list.ap[wifi_row];
  const int x = R_X + 8;
  char title[144], meta[96];
  int acts[5];
  const char *labels[5], *descs[5];
  int n = wifi_actions_for(ap, acts, labels, descs);
  wifi_act_row = clamp(wifi_act_row, 0, n - 1);

  caps(x, 174,
       ap->connected       ? I("wifi.conn_net")
       : ap->saved_id >= 0 ? I("wifi.saved_net")
                           : I("wifi.open_net"),
       ap->connected ? mix(C_OK, C_INK, 90) : C_LUX, 0);
  t_fit(FN_T36B, ap->name, 0, R_END - x - 120, title, sizeof(title));
  g_text(FN_T36B, x, 222, title, C_INK, 255, 0);
  wifi_signal_bars(R_END - 8, 218, ap->signal, ap->connected, 1);
  snprintf(meta, sizeof(meta), "%s \xc2\xb7 %s (%d dBm)", wifi_kind(ap),
           wifi_quality(ap->signal), ap->signal);
  g_text(FN_S22, R_END - 46, 219, meta, C_DIM, 255, T_RIGHT);

  for (int i = 0; i < n; i++) {
    int y = wifi_act_y(i), on = i == wifi_act_row;
    set_sep(y, on);
    row_label(y, labels[i], on, 1);
    g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
  }
  help(labels[wifi_act_row], descs[wifi_act_row]);
}

static void wifi_list_draw(int focused) {
  const int x = R_X + 8;
  char title[144], desc[144];
  int total = wifi_list_count();
  wifi_clamp_scroll();
  wifi_header_bar();

  for (int k = 0; k < WIFI_VISIBLE; k++) {
    int i = wifi_off + k;
    if (i >= total)
      break;
    int y = wifi_row_y(k), on = focused && i == wifi_row;
    set_sep(y, on);
    if (i < wifi_list.n) {
      const struct wifi_network *a = &wifi_list.ap[i];
      int nx = x;
      if (a->connected) {
        g_disc((x + 6) * 16, (y - 9) * 16, F(4.2), C_OK, 255);
        nx += 20;
      }
      t_fit(on ? FN_R28B : FN_R28, a->name, 0, 410 - (nx - x), title,
            sizeof(title));
      uint32_t col = a->security == WIFI_OTHER ? (on ? C_DIM : C_MUTE)
                                               : (on             ? C_INK
                                                  : a->connected ? C_INK
                                                                 : C_DIM);
      g_text(on ? FN_R28B : FN_R28, nx, y, title, col, 255, 0);

      wifi_signal_bars(R_END - 8, y - 1, a->signal, a->connected, on);
      int rx = R_END - 44;
      if (a->security != VF_WIFI_OPEN) {
        g_icon("lock", 80, 18, rx - 8, y - 9, on ? C_DIM : C_MUTE, 255);
        rx -= 26;
      }
      const char *tag = a->connected       ? I("common.connected")
                        : a->saved_id >= 0 ? I("common.saved")
                                           : wifi_kind(a);
      uint32_t tcol = a->connected       ? mix(C_OK, C_INK, 90)
                      : a->saved_id >= 0 ? C_LUX
                                         : C_MUTE;
      g_text(FN_S22, rx, y, tag, tcol, 255, T_RIGHT);
    } else if (i == wifi_list.n) {
      row_label(y,
                wifi_busy == WIFI_SCAN ? I("wifi.scanning") : I("wifi.rescan"),
                on, !wifi_busy);
      g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
    } else {
      row_label(y, I("wifi.details"), on, 1);
      g_icon("chev", 90, 20, 1198, y - 9, on ? C_LUX : C_MUTE, 255);
    }
  }

  /* Scroll indicator when more networks sit above/below the viewport. */
  if (wifi_off > 0 || wifi_off + WIFI_VISIBLE < total) {
    char more[48];
    int below = total - (wifi_off + WIFI_VISIBLE);
    if (below > 0)
      snprintf(more, sizeof(more), I("common.below_fmt"), below);
    else
      snprintf(more, sizeof(more), I("common.above_fmt"), wifi_off);
    g_text(FN_S22, R_END - 8, 566, more, C_MUTE, 255, T_RIGHT);
  }

  if (!focused) {
    if (SI.have_ip) {
      snprintf(desc, sizeof(desc), I("wifi.help.idle_ip"), mdns_name());
      help(I("set.cat.network"), desc);
    } else {
      help(I("set.cat.network"), I("wifi.help.idle_noip"));
    }
    return;
  }
  if (wifi_row < wifi_list.n) {
    const struct wifi_network *a = &wifi_list.ap[wifi_row];
    if (a->security == WIFI_OTHER)
      help(a->name, I("wifi.help.unsupported"));
    else if (a->connected)
      snprintf(desc, sizeof(desc), "%s \xc2\xb7 %s (%d dBm)", wifi_kind(a),
               wifi_quality(a->signal), a->signal),
          help(a->name, desc);
    else if (a->saved_id >= 0)
      snprintf(desc, sizeof(desc), "%s \xc2\xb7 %s \xc2\xb7 %s (%d dBm)",
               I("common.saved"), wifi_kind(a), wifi_quality(a->signal),
               a->signal),
          help(a->name, desc);
    else
      snprintf(desc, sizeof(desc), "%s \xc2\xb7 %s (%d dBm)", wifi_kind(a),
               wifi_quality(a->signal), a->signal),
          help(a->name, desc);
  } else if (wifi_row == wifi_list.n) {
    help(I("wifi.rescan"), I("wifi.help.rescan"));
  } else {
    help(I("wifi.details"), I("wifi.help.details"));
  }
}

static void wifi_open_password(const struct wifi_network *ap, int replace) {
  close_editor();
  wifi_message[0] = 0;
  wifi_replace = replace;
  wifi_view = W_PASSWORD;
  editing = EDIT_PASSWORD;
  kb_open(&editor, ap->security == VF_WIFI_SAE ? 63 : 64, 1, 0);
}

static void wifi_setup_key(int k) {
  if (wifi_view == W_INFO) {
    if (k == K_LEFT)
      wifi_view = W_LIST;
    else if (k == K_OK || k == K_PLAY) {
      wifi_view = W_LIST;
      if (!wifi_busy)
        wifi_scan_start();
    }
    return;
  }
  if (wifi_view == W_ACTIONS) {
    if (wifi_row < 0 || wifi_row >= wifi_list.n) {
      wifi_view = W_LIST;
      return;
    }
    const struct wifi_network *ap = &wifi_list.ap[wifi_row];
    int acts[5];
    const char *labels[5], *descs[5];
    int n = wifi_actions_for(ap, acts, labels, descs);
    if (k == K_UP) {
      if (wifi_act_row > 0)
        wifi_act_row--;
    } else if (k == K_DOWN) {
      if (wifi_act_row < n - 1)
        wifi_act_row++;
    } else if (k == K_LEFT)
      wifi_view = W_LIST;
    else if (k == K_OK && !wifi_busy) {
      int act = acts[clamp(wifi_act_row, 0, n - 1)];
      if (act == WA_CONNECT) {
        if (wifi_join_start(wifi_row, "", 0))
          wifi_view = W_LIST;
      } else if (act == WA_DISCONNECT) {
        if (wifi_disconnect_start())
          wifi_view = W_LIST;
      } else if (act == WA_PASSWORD) {
        wifi_open_password(ap, 1);
      } else if (act == WA_FORGET) {
        if (wifi_forget_start(wifi_row))
          wifi_view = W_LIST;
      } else if (act == WA_INFO) {
        wifi_view = W_INFO;
      } else {
        wifi_view = W_LIST;
      }
    }
    return;
  }
  /* W_LIST: never lock out navigation while scanning! */
  int total = wifi_list_count();
  if (k == K_UP) {
    if (wifi_row > 0)
      wifi_row--;
    wifi_clamp_scroll();
  } else if (k == K_DOWN) {
    if (wifi_row < total - 1)
      wifi_row++;
    wifi_clamp_scroll();
  } else if (k == K_LEFT) {
    if (wifi_busy == WIFI_SCAN)
      wifi_cancel();
    set_in = 0;
  } else if (k == K_PLAY) {
    if (!wifi_busy)
      wifi_scan_start();
  } else if (k == K_OK) {
    if (wifi_row == wifi_list.n) {
      if (!wifi_busy)
        wifi_scan_start();
      return;
    }
    if (wifi_row == wifi_list.n + 1) {
      wifi_view = W_INFO;
      return;
    }
    if (wifi_busy) {
      if (wifi_busy == WIFI_SCAN)
        wifi_cancel();
      say(I("wifi.notice.busy"), C_MUTE, 1200);
      return;
    }
    const struct wifi_network *ap = &wifi_list.ap[wifi_row];
    if (ap->security == WIFI_OTHER) {
      say(I("wifi.notice.unsupported"), C_MUTE, 2200);
      return;
    }
    if (ap->saved_id >= 0 || ap->connected || ap->security == VF_WIFI_OPEN) {
      wifi_act_row = 0;
      wifi_view = W_ACTIONS;
    } else {
      wifi_open_password(ap, 0);
    }
  }
}

static void wifi_hover(int x, int y) {
  if (x < R_X)
    return;
  if (wifi_view == W_LIST && y >= WIFI_ROW_Y0 - 34 &&
      y < WIFI_ROW_Y0 - 34 + WIFI_ROW_H * WIFI_VISIBLE) {
    int i = wifi_off + (y - (WIFI_ROW_Y0 - 34)) / WIFI_ROW_H;
    if (i >= 0 && i < wifi_list_count())
      wifi_row = i;
  } else if (wifi_view == W_ACTIONS && wifi_row < wifi_list.n) {
    int acts[5];
    const char *labels[5], *descs[5];
    int n = wifi_actions_for(&wifi_list.ap[wifi_row], acts, labels, descs);
    if (y >= 242 && y < 242 + n * SET_PITCH)
      wifi_act_row = (y - 242) / SET_PITCH;
  }
}

static void page_wifi(void) {
  if (set_in && wifi_view == W_INFO) {
    wifi_info_draw();
    return;
  }
  if (set_in && wifi_view == W_ACTIONS) {
    wifi_actions_draw();
    return;
  }
  wifi_list_draw(set_in);
}
