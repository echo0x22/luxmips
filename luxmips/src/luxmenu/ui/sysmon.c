/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * System Monitor (@sysmon). */

static struct {
  uint32_t poll_t;
  uint64_t prev_idle, prev_tot;
  int cpu_pct;
  char loadavg[32];
  int mem_tot_mb, mem_used_mb, mem_cache_mb, mem_free_mb, mem_avail_mb;
  int swap_tot_mb, swap_used_mb;
  int wifi_dbm;
  int has_temp;
  int temp_c;
  uint32_t uptime_s;
  int disk_tot_mb, disk_used_mb;
  int boot_tot_mb, boot_used_mb;
  char kernel[48];
} smon;

static void smon_cpu(void) {
  FILE *f = fopen("/proc/stat", "r");
  if (f) {
    unsigned long long u = 0, n = 0, s = 0, id = 0, io = 0, iq = 0, si = 0;
    if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &s, &id,
               &io, &iq, &si) >= 4) {
      uint64_t idle = id + io;
      uint64_t tot = u + n + s + id + io + iq + si;
      if (smon.prev_tot && tot > smon.prev_tot) {
        uint64_t dt = tot - smon.prev_tot;
        uint64_t di = idle >= smon.prev_idle ? idle - smon.prev_idle : 0;
        smon.cpu_pct = (int)((dt - di) * 100u / dt);
      }
      smon.prev_idle = idle;
      smon.prev_tot = tot;
    }
    fclose(f);
  }
}

static void smon_loadavg(void) {
  FILE *f = fopen("/proc/loadavg", "r");
  if (f) {
    char a[12] = "", b[12] = "", c[12] = "";
    if (fscanf(f, "%11s %11s %11s", a, b, c) == 3)
      snprintf(smon.loadavg, sizeof(smon.loadavg), "%s  %s  %s", a, b, c);
    fclose(f);
  }
}

/* MiB; "used" = total - available, "cache" = buffers + page cache + reclaimable slab */
static void smon_memory(void) {
  FILE *f = fopen("/proc/meminfo", "r");
  if (f) {
    char line[96];
    long mt = 0, mf = 0, ma = 0, mb = 0, mc = 0, sr = 0, st = 0, sf = 0;
    while (fgets(line, sizeof(line), f)) {
      long v = 0;
      if (sscanf(line, "MemTotal: %ld", &v) == 1) mt = v;
      else if (sscanf(line, "MemFree: %ld", &v) == 1) mf = v;
      else if (sscanf(line, "MemAvailable: %ld", &v) == 1) ma = v;
      else if (sscanf(line, "Buffers: %ld", &v) == 1) mb = v;
      else if (sscanf(line, "Cached: %ld", &v) == 1) mc = v;
      else if (sscanf(line, "SReclaimable: %ld", &v) == 1) sr = v;
      else if (sscanf(line, "SwapTotal: %ld", &v) == 1) st = v;
      else if (sscanf(line, "SwapFree: %ld", &v) == 1) sf = v;
    }
    fclose(f);
    smon.mem_tot_mb = (int)(mt / 1024);
    smon.mem_avail_mb = (int)(ma / 1024);
    smon.mem_used_mb = smon.mem_tot_mb - smon.mem_avail_mb;
    smon.mem_cache_mb = (int)((mb + mc + sr) / 1024);
    smon.mem_free_mb = (int)(mf / 1024);
    smon.swap_tot_mb = (int)(st / 1024);
    smon.swap_used_mb = (int)((st - sf) / 1024);
  }
}

/* the signal level of the first interface in /proc/net/wireless, dBm (0: none) */
static void smon_wireless(void) {
  smon.wifi_dbm = 0;
  FILE *f = fopen("/proc/net/wireless", "r");
  if (f) {
    char line[160];
    int ln = 0;
    while (fgets(line, sizeof(line), f)) {
      ln++;
      if (ln >= 3) {
        char *colon = strchr(line, ':');
        if (colon) {
          int st_i = 0, q = 0, lvl = 0;
          if (sscanf(colon + 1, "%d %d. %d", &st_i, &q, &lvl) >= 3) {
            if (lvl > 0 && lvl < 256)
              lvl -= 256;
            smon.wifi_dbm = lvl;
          }
          break;
        }
      }
    }
    fclose(f);
  }
}

static void smon_uptime(void) {
  FILE *f = fopen("/proc/uptime", "r");
  if (f) {
    unsigned long up = 0;
    if (fscanf(f, "%lu", &up) == 1)
      smon.uptime_s = (uint32_t)up;
    fclose(f);
  }
}

static void smon_temperature(void) {
  smon.has_temp = 0;
  FILE *f = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
  if (f) {
    int mc = 0;
    if (fscanf(f, "%d", &mc) == 1) {
      smon.temp_c = mc > 1000 ? mc / 1000 : mc;
      smon.has_temp = 1;
    }
    fclose(f);
  }
}

/* the root file system (the stick) and VFBOOT, MiB */
static void smon_disks(void) {
  struct statvfs sv;
  if (statvfs("/", &sv) == 0 && sv.f_blocks > 0) {
    uint64_t tot = (uint64_t)sv.f_blocks * sv.f_frsize;
    uint64_t avail = (uint64_t)sv.f_bavail * sv.f_frsize;
    smon.disk_tot_mb = (int)(tot / (1024u * 1024u));
    smon.disk_used_mb = (int)((tot - avail) / (1024u * 1024u));
  }
  if (statvfs("/mnt/vfboot", &sv) == 0 && sv.f_blocks > 0) {
    uint64_t tot = (uint64_t)sv.f_blocks * sv.f_frsize;
    uint64_t avail = (uint64_t)sv.f_bavail * sv.f_frsize;
    smon.boot_tot_mb = (int)(tot / (1024u * 1024u));
    smon.boot_used_mb = (int)((tot - avail) / (1024u * 1024u));
  } else {
    smon.boot_tot_mb = 0;
  }
}

/* At most once a second. The paths are absolute, not sys_path(): the host
 * simulation shows the host's own values. */
static void sysmon_poll(uint32_t t) {
  if (smon.poll_t && t - smon.poll_t < 1000u)
    return;
  smon.poll_t = t;

  smon_cpu();
  smon_loadavg();
  smon_memory();
  smon_wireless();
  smon_uptime();
  smon_temperature();
  smon_disks();
  if (!smon.kernel[0]) {
    struct utsname u;
    if (uname(&u) == 0)
      snprintf(smon.kernel, sizeof(smon.kernel), "%.47s", u.release);
  }
}

static void smon_bar(int x0, int y, int w, int h, int pct, uint32_t col) {
  int fill = clamp(pct, 0, 100) * w / 100;
  g_rect(x0, y, x0 + w, y + h, C_LINE, 200);
  if (fill > 0)
    g_rect(x0, y, x0 + fill, y + h, col, 240);
}

/* a big percentage at baseline y: the digits in the clock font, which has no "%" sign, and
 * the sign in the heading font right after them */
static void smon_percent(int x, int y, int pct, uint32_t col) {
  char num[12];
  snprintf(num, sizeof(num), "%d", pct);
  g_text(FN_C92, x, y, num, col, 245, T_TNUM | T_INK);
  g_text(FN_R28B, x + t_width(FN_C92, num, T_TNUM | T_INK) - 6, y, "%", col, 245, 0);
}

static void scene_sysmon(void) {
  sysmon_poll(now_ms());

  lens_main(82, 74, 15, 255, 1);
  g_text(FN_R28B, 114, 84, I("sysmon.title"), C_INK,
         255, 0);
  status_line(1);

  char buf[96];
  /* Card 1: CPU */
  g_rect(80, 144, 624, 386, 0x14110E, 235);
  g_text(FN_S22, 106, 180, "CPU · MIPS 74Kc", C_LUX, 255, 0);
  smon_percent(106, 274, smon.cpu_pct, C_INK);
  smon_bar(106, 300, 492, 10, smon.cpu_pct, smon.cpu_pct > 85 ? C_WARN : C_BEAM);
  snprintf(buf, sizeof(buf), I("sysmon.load_fmt"), smon.loadavg[0] ? smon.loadavg : "-");
  g_text(FN_S22, 106, 354, buf, C_DIM, 255, T_TNUM);

  /* Card 2: Memory & Swap (with % and segmented visual bar) */
  g_rect(656, 144, 1200, 386, 0x14110E, 235);
  g_text(FN_S22, 682, 180, I("sysmon.memory"), C_LUX, 255, 0);
  int mpct = smon.mem_tot_mb > 0 ? smon.mem_used_mb * 100 / smon.mem_tot_mb : 0;
  int cpct = smon.mem_tot_mb > 0 ? smon.mem_cache_mb * 100 / smon.mem_tot_mb : 0;
  if (mpct + cpct > 100)
    cpct = 100 - mpct;
  smon_percent(682, 274, mpct, mpct > 85 ? C_WARN : C_INK);
  snprintf(buf, sizeof(buf), "%d / %d MiB", smon.mem_used_mb, smon.mem_tot_mb);
  g_text(FN_R28B, 1174, 244, buf, C_INK, 255, T_RIGHT | T_TNUM);
  snprintf(buf, sizeof(buf), I("sysmon.avail_fmt"),
           smon.mem_avail_mb);
  g_text(FN_S22, 1174, 276, buf, C_DIM, 255, T_RIGHT | T_TNUM);

  /* Segmented RAM bar: Used (amber) + Cache (bronze) + Free (track) */
  {
    int bx = 682, by = 294, bw = 492, bh = 12;
    int w_used = clamp(mpct, 0, 100) * bw / 100;
    int w_cache = clamp(cpct, 0, 100) * bw / 100;
    g_rect(bx, by, bx + bw, by + bh, C_LINE, 210);
    if (w_used > 0)
      g_rect(bx, by, bx + w_used, by + bh, mpct > 85 ? C_WARN : C_LUX, 245);
    if (w_cache > 0)
      g_rect(bx + w_used, by, bx + w_used + w_cache, by + bh, 0x6E5538, 235);
    /* Row 1: RAM legend (cleanly separated from Swap below) */
    g_rect(bx, by + 20, bx + 10, by + 30, C_LUX, 245);
    snprintf(buf, sizeof(buf), I("sysmon.used_fmt"), smon.mem_used_mb);
    g_text(FN_S22, bx + 16, by + 33, buf, C_DIM, 255, T_TNUM);
    g_rect(bx + 210, by + 20, bx + 220, by + 30, 0x6E5538, 235);
    snprintf(buf, sizeof(buf), I("sysmon.cache_fmt"), smon.mem_cache_mb);
    g_text(FN_S22, bx + 226, by + 33, buf, C_DIM, 255, T_TNUM);
    /* Row 2: Swap on its own clean row */
    int spct = smon.swap_tot_mb > 0 ? smon.swap_used_mb * 100 / smon.swap_tot_mb : 0;
    snprintf(buf, sizeof(buf), I("sysmon.swap_fmt"), spct,
             smon.swap_used_mb, smon.swap_tot_mb);
    g_text(FN_S22, bx, by + 64, buf, C_MUTE, 255, T_TNUM);
    smon_bar(bx, by + 74, bw, 6, spct, C_DIM);
  }

  /* Card 3: Network */
  g_rect(80, 412, 624, 622, 0x14110E, 235);
  g_text(FN_S22, 106, 448, I("sysmon.network"), C_LUX, 255, 0);
  g_text(FN_R28B, 106, 496,
         SI.have_wifi ? SI.ssid : I("common.not_connected"),
         SI.have_wifi ? C_INK : C_MUTE, 255, 0);
  snprintf(buf, sizeof(buf), "IP: %s  (%s)", SI.have_ip ? SI.ip : "-",
           mdns_name());
  g_text(FN_S22, 106, 542, buf, C_DIM, 255, T_TNUM);
  if (smon.wifi_dbm) {
    snprintf(buf, sizeof(buf), I("sysmon.signal_fmt"),
             smon.wifi_dbm);
    g_text(FN_S22, 106, 582, buf, C_DIM, 255, T_TNUM);
  }

  /* Card 4: USB Flash & System */
  g_rect(656, 412, 1200, 622, 0x14110E, 235);
  g_text(FN_S22, 682, 448, I("sysmon.storage"), C_LUX,
         255, 0);
  if (smon.disk_tot_mb > 0) {
    int dpct = smon.disk_used_mb * 100 / smon.disk_tot_mb;
    int u10 = (smon.disk_used_mb * 10 + 512) / 1024;
    int t10 = (smon.disk_tot_mb * 10 + 512) / 1024;
    snprintf(buf, sizeof(buf), "USB: %d.%d / %d.%d GiB (%d%%)", u10 / 10,
             u10 % 10, t10 / 10, t10 % 10, dpct);
    g_text(FN_R28B, 682, 492, buf, C_INK, 255, T_TNUM);
    smon_bar(682, 508, 492, 10, dpct, dpct > 85 ? C_WARN : C_BEAM);
  }
  if (smon.boot_tot_mb > 0) {
    int bpct = smon.boot_used_mb * 100 / smon.boot_tot_mb;
    snprintf(buf, sizeof(buf), "VFBOOT: %d / %d MiB (%d%%)", smon.boot_used_mb,
             smon.boot_tot_mb, bpct);
    g_text(FN_S22, 682, 550, buf, C_DIM, 255, T_TNUM);
  }
  {
    char up[48];
    snprintf(up, sizeof(up), I("sysmon.up_fmt"), smon.uptime_s / 3600u,
             (smon.uptime_s / 60u) % 60u);
    if (smon.has_temp)
      snprintf(buf, sizeof(buf), "%s · %s · %d°C", up, smon.kernel, smon.temp_c);
    else
      snprintf(buf, sizeof(buf), "%s · %s", up, smon.kernel);
  }
  g_text(FN_S22, 682, 588, buf, C_MUTE, 255, T_TNUM);

  const char *hl[] = {"BACK", I("common.back")};
  hints(hl, 1);
}
