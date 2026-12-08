/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * File Explorer (S_MEDIA) — hybrid Windows / macOS / Android / Linux file manager:
 *   - Sidebar with categorized places, live storage bars, auto-mounted USB drives, Android USB MTP
 *   - Fast cached MTP browsing, Sort (Name/Date/Size/Type), Filter (All/Photo/Video/Audio/Docs),
 *     Hidden files toggle, Universal Clipboard (Copy/Cut/Paste across local/USB/MTP), New Folder, Rename
 *   - Quick Look Inspector pane with async live photo thumbnails + POSIX/EXIF metadata
 *   - Fullscreen Photo Viewer (11+ formats via luximg, EXIF rotation, 90° manual rotate,
 *     background prefetch, DOWN/UP HUD toggle, graceful skip on broken/unsupported files)
 *   - Fullscreen music player: the picture is viz.c on the video plane (4 colourways, MENU), the
 *     texts are here; DOWN/UP hides and shows them, auto-advance & skip broken tracks
 *   - Built-in scrollable Text/Code Viewer with line numbers */

#define FE_MAX_PLACES    16
#define FE_MAX_ENTRIES   2048
#define FE_MAX_DEPTH     16
#define FE_TEXT_MAX      131072
#define FE_TEXT_LINES    2048
#define FE_MTP_CACHE_N   8
#define FE_LIST_ROWS     8

static void rescan_games(void);

enum { FE_LOCAL = 0, FE_USB = 1, FE_MTP = 2 };
enum { FT_UP = 0, FT_DIR, FT_PHOTO, FT_VIDEO, FT_AUDIO, FT_ROM, FT_TEXT, FT_ARCHIVE, FT_OTHER };
enum { FSORT_NAME = 0, FSORT_DATE, FSORT_SIZE, FSORT_TYPE, FSORT_COUNT };
enum { FFILT_ALL = 0, FFILT_PHOTO, FFILT_VIDEO, FFILT_AUDIO, FFILT_TEXT, FFILT_COUNT };
enum {
  FA_OPEN = 0,
  FA_COPY,
  FA_CUT,
  FA_PASTE,
  FA_COPY_MEDIA,
  FA_COPY_ROM,
  FA_MKDIR,
  FA_RENAME,
  FA_FIND,
  FA_SORT,
  FA_FILTER,
  FA_HIDDEN,
  FA_DELETE,
  FA_EJECT,
  FA_REFRESH,
  FA_JOB_PAUSE,          /* the copy in the background (luxcopy): pause or go on */
  FA_JOB_CANCEL
};

struct fe_place {
  int kind;              /* FE_LOCAL, FE_USB, FE_MTP */
  char label[64];
  char path[256];
  char mtp_dev[24];
  char mtp_storage[16];
  char mtp_desc[64];
  long long total_bytes;
  long long free_bytes;
  int hide_sys;
  int locked;
};

struct fe_entry {
  char name[192];
  char mtp_handle[16];
  long long size;
  long mtime;
  uint32_t mode;
  int type;              /* FT_* */
  uint8_t is_link;
};

struct fe_frame {
  char path[PATH_MAX];
  char mtp_handle[16];
  char crumb[64];
  int saved_row;
};

struct fe_mtp_cache {
  char key[96];
  struct fe_entry *items;
  int count;
  uint32_t stamp;
};

struct fe_clipboard {
  int active;            /* 0 = empty, 1 = copy, 2 = cut */
  int src_kind;          /* FE_LOCAL / FE_USB / FE_MTP */
  char src_path[PATH_MAX];
  char mtp_dev[24];
  char mtp_handle[16];
  char name[192];
  int is_dir;
  long long size;        /* MTP: the file's size */
};

struct limg_hdr {
  char magic[4];
  uint32_t out_w;
  uint32_t out_h;
  uint32_t orig_w;
  uint32_t orig_h;
  char fmt[12];
};

static struct fe_place fe_places[FE_MAX_PLACES];
static int fe_nplaces;
static int fe_place;
static int fe_loaded_place = -1;
static uint32_t fe_hw_scan_t;
#ifndef LUXMENU_SIM
static time_t fe_usb_mtime, fe_mnt_mtime;
#endif

/* Raw entries of current folder + filtered/sorted view */
static struct fe_entry *fe_raw;
static int fe_raw_count;
static struct fe_entry *fe_entries;
static int fe_count;
static int fe_row;
static struct fe_frame fe_stack[FE_MAX_DEPTH];
static int fe_depth;
static char fe_cur_path[PATH_MAX];
static char fe_cur_mtp[16];
static int fe_in;            /* 0 = left rail, 1 = file list */
static int fe_sort = FSORT_NAME;
static int fe_filter = FFILT_ALL;
static int fe_show_hidden;

/* Action sheet (scrollable) */
static int fe_act_open;
static int fe_act_row;
static int fe_act_ids[20];
static int fe_act_n;
static int fe_del_confirm;

/* Universal clipboard & MTP folder cache */
static struct fe_clipboard fe_clip;
static struct fe_mtp_cache fe_mtp_cache[FE_MTP_CACHE_N];

/* Fullscreen Photo Viewer state */
static int fe_photo_open;
static int fe_photo_hud = 1; /* DOWN hides the texts and shows them again */
/* UP: the picture's options (zoom, move, rotate, slideshow). Zoom 256 = fitted; cx, cy (0..65536)
 * = the point of the picture in the middle of the screen. Reset for every new picture. */
static int fe_photo_panel, fe_photo_prow, fe_photo_moving;
static int fe_photo_zoom = 256, fe_photo_cx = 32768, fe_photo_cy = 32768;
static uint32_t fe_photo_view_gen;
static char fe_photo_name[192];
static char fe_photo_err[128];
static char fe_photo_fmt[16];
static uint32_t fe_photo_orig_w, fe_photo_orig_h;
static pid_t fe_prefetch_pid;

/* Quick Look Inspector live thumbnail state */
static struct vf_photo fe_thumb;
static unsigned fe_thumb_gen;
static char fe_thumb_key[320];
static char fe_thumb_fmt[16];
static uint32_t fe_thumb_ow, fe_thumb_oh;
static int fe_thumb_ready_row = -1;
static int fe_thumb_want_row = -1;
static uint32_t fe_thumb_hover_t;
static pid_t fe_thumb_pid;
static char fe_thumb_out[160];

/* Fullscreen Audio Player + Real-Time Equalizer state */
static int fe_aud_open;
static int fe_aud_hud = 1;   /* DOWN hides the texts and shows them again */
static int fe_aud_panel;     /* UP: the options over the picture (time, style); 0 = closed */
static int fe_aud_prow;      /* its row: 0 time, 1 speed, 2 style */
static int fe_aud_speed = 100; /* percent, kept from track to track; luxaud's "speed N" */
static const int fe_aud_speeds[] = {50, 75, 100, 125, 150, 175, 200};

static void fe_aud_send_speed(void);
static int fe_aud_row = -1;
static int fe_aud_paused;
static int fe_aud_repeat;
static int fe_aud_theme;     /* the picture's colours: 0..VIZ_PALETTES-1 (MENU) */
static int fe_aud_err;
static int fe_aud_skip_tries;
static char fe_aud_name[192];
static char fe_aud_err_msg[128];
static pid_t fe_aud_pid;
static int fe_aud_ctl_fd = -1;
static struct luxaud_state *fe_aud_st;
static uint32_t fe_aud_tick_t;
static struct viz_in fe_viz;          /* what the picture (viz.c) is drawn from, per frame */
static int fe_viz_cur[VIZ_BANDS];    /* 0..255 << 4, smoothed columns */
static int fe_viz_agc[VIZ_BANDS];    /* each band's own recent maximum << 4 */
static int fe_viz_peak[VIZ_BANDS], fe_viz_hold[VIZ_BANDS];
static int fe_viz_level, fe_viz_kick, fe_viz_snare;
static uint32_t fe_hud_key;          /* what the player's texts were last drawn for */

/* Built-in fullscreen text viewer state */
static int fe_text_open;
static int fe_text_hud = 1;
static char *fe_text_buf;
static char *fe_text_lines[FE_TEXT_LINES];
static int fe_text_nlines;
static int fe_text_top;
static char fe_text_title[192];

/* ---------------------------------------------------------------- Utilities */

#ifndef LUXMENU_SIM	/* (only the luximg thumbnail cache uses it) */
static uint32_t fe_hash_str(const char *s) {
  uint32_t h = 2166136261u;
  for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
  return h;
}
#endif

static void fmt_size(long long b, char *o, size_t cap) {
  if (b >= 1000000000LL)
    snprintf(o, cap, "%lld.%lld GB", b / 1000000000LL,
             (b % 1000000000LL) / 100000000LL);
  else if (b >= 1000000LL)
    snprintf(o, cap, "%lld.%lld MB", b / 1000000LL,
             (b % 1000000LL) / 100000LL);
  else if (b >= 1000LL)
    snprintf(o, cap, "%lld kB", (b + 500) / 1000LL);
  else
    snprintf(o, cap, "%lld B", b);
}

static void fmt_time_ms(uint32_t ms, char *o, size_t cap) {
  uint32_t s = ms / 1000u;
  uint32_t m = s / 60u;
  uint32_t h = m / 60u;
  if (h > 0)
    snprintf(o, cap, "%u:%02u:%02u", h, m % 60u, s % 60u);
  else
    snprintf(o, cap, "%02u:%02u", m, s % 60u);
}

static void fmt_mode(uint32_t m, int is_link, char *o, size_t cap) {
  if (!m) { o[0] = 0; return; }
  snprintf(o, cap, "%c%c%c%c%c%c%c%c%c%c",
           is_link ? 'l' : (S_ISDIR(m) ? 'd' : '-'),
           (m & S_IRUSR) ? 'r' : '-', (m & S_IWUSR) ? 'w' : '-', (m & S_IXUSR) ? 'x' : '-',
           (m & S_IRGRP) ? 'r' : '-', (m & S_IWGRP) ? 'w' : '-', (m & S_IXGRP) ? 'x' : '-',
           (m & S_IROTH) ? 'r' : '-', (m & S_IWOTH) ? 'w' : '-', (m & S_IXOTH) ? 'x' : '-');
}

static const char *fe_ext(const char *name) {
  const char *e = strrchr(name, '.');
  return (e && e != name) ? e + 1 : "";
}

static const char *fe_rom_subdir(const char *name) {
  const char *e = fe_ext(name);
  if (!strcasecmp(e, "nes")) return "nes";
  if (!strcasecmp(e, "smc") || !strcasecmp(e, "sfc")) return "snes";
  if (!strcasecmp(e, "gba")) return "gba";
  if (!strcasecmp(e, "gb") || !strcasecmp(e, "gbc")) return "gb";
  if (!strcasecmp(e, "md") || !strcasecmp(e, "gen") || !strcasecmp(e, "smd")) return "md";
  if (!strcasecmp(e, "chd") || !strcasecmp(e, "cue") || !strcasecmp(e, "pbp")) return "psx";
  if (!strcasecmp(e, "wad")) return "doom";
  return NULL;
}

static int fe_photo_viewable(const char *name) {
  const char *e = fe_ext(name);
  static const char *const exts[] = {
      "jpg", "jpeg", "jpe", "png", "webp", "gif", "bmp", "tga", "qoi",
      "ppm", "pgm", "pbm", "ico", "heic", "heif", "dng", "cr2", "nef", "arw", NULL};
  for (int i = 0; exts[i]; i++)
    if (!strcasecmp(e, exts[i])) return 1;
  return 0;
}

static int fe_video_playable(const char *name) {
  const char *e = fe_ext(name);
  return (!strcasecmp(e, "mp4") || !strcasecmp(e, "m4v") || !strcasecmp(e, "mov") ||
          !strcasecmp(e, "3gp") || !strcasecmp(e, "264")) &&
         !access(sys_path("/usr/local/bin/luxplay"), X_OK);
}

static int fe_audio_playable(const char *name) {
  const char *e = fe_ext(name);
  static const char *const exts[] = {
      "mp3", "flac", "wav", "ogg", "opus", "aac", "m4a", "alac", "aiff",
      "aif", "wma", "weba", "mka", "mp2", "ape", "wv", "amr", "caf", "au", NULL};
  for (int i = 0; exts[i]; i++)
    if (!strcasecmp(e, exts[i])) return 1;
  return 0;
}

static int fe_classify(const char *name, int is_dir) {
  if (is_dir) return FT_DIR;
  const char *e = fe_ext(name);
  if (!e[0]) {
    if (!strcasecmp(name, "README") || !strcasecmp(name, "LICENSE") ||
        !strcasecmp(name, "Makefile") || !strcasecmp(name, "COPYING"))
      return FT_TEXT;
    return FT_OTHER;
  }
  if (fe_photo_viewable(name)) return FT_PHOTO;
  if (fe_audio_playable(name)) return FT_AUDIO;
  static const char *const vid[] = {
      "mp4", "m4v", "mov", "3gp", "264", "mkv", "avi", "webm", "ts", "mpg", "mpeg", "flv", "wmv", NULL};
  for (int i = 0; vid[i]; i++) if (!strcasecmp(e, vid[i])) return FT_VIDEO;
  if (fe_rom_subdir(name)) return FT_ROM;
  static const char *const txt[] = {
      "txt", "md", "log", "conf", "cfg", "ini", "sh", "json", "xml", "html", "htm",
      "css", "js", "ts", "lang", "app", "csv", "tsv", "c", "h", "cpp", "hpp", "py",
      "rs", "go", "java", "yml", "yaml", "toml", "sql", "env", "nfo", "srt", "vtt",
      "m3u", "pls", "diff", "patch", NULL};
  for (int i = 0; txt[i]; i++) if (!strcasecmp(e, txt[i])) return FT_TEXT;
  static const char *const arc[] = {
      "zip", "tar", "gz", "tgz", "bz2", "xz", "7z", "rar", "zst", NULL};
  for (int i = 0; arc[i]; i++) if (!strcasecmp(e, arc[i])) return FT_ARCHIVE;
  return FT_OTHER;
}

static uint32_t fe_type_color(int type) {
  switch (type) {
  case FT_UP:      return C_MUTE;
  case FT_DIR:     return C_LUX;
  case FT_PHOTO:   return C_OK;
  case FT_VIDEO:   return C_MEDIA;
  case FT_AUDIO:   return 0xFFAE42; /* warm studio amber */
  case FT_ROM:     return 0xFF6B6B; /* coral */
  case FT_TEXT:    return 0x67C8FF; /* sky cyan */
  case FT_ARCHIVE: return 0xC9A86A; /* brass */
  default:         return C_MUTE;
  }
}

static int fe_is_sys_dir(const char *n) {
  static const char *const sys[] = {
      "bin", "boot", "dev", "etc", "home", "lib", "lib32", "lib64", "libx32",
      "lost+found", "media", "mnt", "opt", "proc", "root", "run", "sbin",
      "srv", "sys", "tmp", "usr", "var", "luxmips", "snap", NULL};
  for (int i = 0; sys[i]; i++)
    if (!strcmp(n, sys[i])) return 1;
  return 0;
}

static int fe_cur_writable(void) {
  if (fe_nplaces <= 0 || fe_place < 0 || fe_place >= fe_nplaces) return 0;
  const struct fe_place *pl = &fe_places[fe_place];
  if (pl->kind == FE_MTP) return 0;
  if (!strcmp(pl->path, "/")) return 0; /* guard system root */
  return 1;
}

/* Kept for scenes.c header/breadcrumb compatibility */
static const char *src_label(int i) {
  if (fe_nplaces > 0 && i >= 0 && i < fe_nplaces)
    return fe_places[i].label;
  return I("media.title");
}

/* ---------------------------------------------------------------- Cleanup helpers */

static void fe_reap_child(pid_t *pid, int force) {
  if (*pid <= 0) return;
  if (force) kill(*pid, SIGTERM);
  int st = 0;
  pid_t r = waitpid(*pid, &st, force ? 0 : WNOHANG);
  if (r == *pid || (r < 0 && errno == ECHILD))
    *pid = 0;
}

static void fe_clear_thumb(void) {
  fe_reap_child(&fe_thumb_pid, 1);
  vf_photo_free(&fe_thumb);
  fe_thumb_key[0] = 0;
  fe_thumb_fmt[0] = 0;
  fe_thumb_ow = fe_thumb_oh = 0;
  fe_thumb_ready_row = -1;
  fe_thumb_want_row = -1;
}

static void fe_close_text(void) {
  free(fe_text_buf);
  fe_text_buf = NULL;
  fe_text_nlines = 0;
  fe_text_top = 0;
  fe_text_open = 0;
  fe_text_hud = 1;
  crisp_due = 1;
}

static void close_photo(void) {
  fe_reap_child(&fe_prefetch_pid, 1);
  vf_photo_free(&photo);
  g_photo_forget(); /* the zoomed view's pan cache (up to 3.5 MiB) */
  fe_photo_open = 0;
  fe_photo_hud = 1;
  fe_photo_panel = fe_photo_moving = 0;
  fe_photo_zoom = 256;
  fe_photo_cx = fe_photo_cy = 32768;
  slide_running = 0;
  fe_photo_name[0] = 0;
  fe_photo_err[0] = 0;
  fe_photo_fmt[0] = 0;
  fe_photo_orig_w = fe_photo_orig_h = 0;
  crisp_due = 1;
}

static void fe_close_audio(void) {
  if (fe_aud_ctl_fd >= 0) {
    ssize_t ign = write(fe_aud_ctl_fd, "quit\n", 5);
    (void)ign;
    close(fe_aud_ctl_fd);
    fe_aud_ctl_fd = -1;
  }
  if (fe_aud_pid > 0) {
    /* Let luxaud run CloseSession cleanly over USB MTP before falling back to SIGTERM */
    int st = 0, reaped = 0;
    for (int i = 0; i < 40; i++) {
      pid_t r = waitpid(fe_aud_pid, &st, WNOHANG);
      if (r == fe_aud_pid || (r < 0 && errno == ECHILD)) { reaped = 1; break; }
      struct timespec ts = { 0, 10000000L };
      nanosleep(&ts, NULL);
    }
    if (!reaped) {
      kill(fe_aud_pid, SIGTERM);
      while (waitpid(fe_aud_pid, &st, 0) < 0 && errno == EINTR) {}
    }
    fe_aud_pid = 0;
  }
  if (fe_aud_st && fe_aud_st != MAP_FAILED) {
    munmap(fe_aud_st, sizeof(*fe_aud_st));
    fe_aud_st = NULL;
  }
#ifndef LUXMENU_SIM
  if (fe_aud_open) {
    struct sched_param sp = { .sched_priority = 1 };
#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000
#endif
    sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp);
  }
#endif
  fe_aud_open = 0;
  fe_aud_panel = 0;
  fe_aud_hud = 1;
  fe_aud_paused = 0;
  fe_aud_err = 0;
  fe_aud_skip_tries = 0;
  memset(&fe_viz, 0, sizeof(fe_viz));
  memset(fe_viz_cur, 0, sizeof(fe_viz_cur));
  memset(fe_viz_agc, 0, sizeof(fe_viz_agc));
  memset(fe_viz_peak, 0, sizeof(fe_viz_peak));
  memset(fe_viz_hold, 0, sizeof(fe_viz_hold));
  fe_viz_level = fe_viz_kick = fe_viz_snare = 0;
  fe_hud_key = 0;
  crisp_due = 1;
}

static void fe_mtp_cache_clear(void) {
  for (int i = 0; i < FE_MTP_CACHE_N; i++) {
    free(fe_mtp_cache[i].items);
    memset(&fe_mtp_cache[i], 0, sizeof(fe_mtp_cache[i]));
  }
}

/* ---------------------------------------------------------------- Sorting & Filtering */

static int fe_entry_cmp(const void *a, const void *b) {
  const struct fe_entry *x = (const struct fe_entry *)a;
  const struct fe_entry *y = (const struct fe_entry *)b;
  if (x->type == FT_UP && y->type != FT_UP) return -1;
  if (y->type == FT_UP && x->type != FT_UP) return 1;
  int xd = x->type == FT_DIR, yd = y->type == FT_DIR;
  if (xd != yd) return yd - xd;

  if (fe_sort == FSORT_DATE) {
    if (x->mtime != y->mtime) return y->mtime > x->mtime ? 1 : -1;
  } else if (fe_sort == FSORT_SIZE) {
    if (x->size != y->size) return y->size > x->size ? 1 : -1;
  } else if (fe_sort == FSORT_TYPE) {
    if (x->type != y->type) return x->type - y->type;
  }
  return strcasecmp(x->name, y->name);
}

static int fe_filter_match(const struct fe_entry *e) {
  if (e->type == FT_UP || e->type == FT_DIR) return 1;
  if (!fe_show_hidden && e->name[0] == '.') return 0;
  switch (fe_filter) {
  case FFILT_PHOTO: return e->type == FT_PHOTO;
  case FFILT_VIDEO: return e->type == FT_VIDEO;
  case FFILT_AUDIO: return e->type == FT_AUDIO;
  case FFILT_TEXT:  return e->type == FT_TEXT;
  default:          return 1;
  }
}

static void fe_apply_view(const char *keep_name) {
  if (!fe_entries)
    fe_entries = calloc(FE_MAX_ENTRIES, sizeof(*fe_entries));
  fe_count = 0;
  for (int i = 0; i < fe_raw_count && fe_count < FE_MAX_ENTRIES; i++) {
    if (fe_raw[i].type == FT_DIR && !fe_show_hidden && fe_raw[i].name[0] == '.')
      continue;
    if (fe_filter_match(&fe_raw[i]))
      fe_entries[fe_count++] = fe_raw[i];
  }
  if (fe_count > 1)
    qsort(fe_entries, (size_t)fe_count, sizeof(*fe_entries), fe_entry_cmp);
  int new_row = clamp(fe_row, 0, fe_count ? fe_count - 1 : 0);
  if (keep_name && keep_name[0]) {
    for (int i = 0; i < fe_count; i++) {
      if (!strcmp(fe_entries[i].name, keep_name)) { new_row = i; break; }
    }
  }
  fe_row = new_row;
  fe_clear_thumb();
  crisp_due = 1;
}

/* ---------------------------------------------------------------- Places discovery */

static void fe_add_place(int kind, const char *label, const char *path,
                         const char *mtp_dev, const char *mtp_storage, const char *mtp_desc,
                         long long total_b, long long free_b, int hide_sys, int locked) {
  if (fe_nplaces >= FE_MAX_PLACES) return;
  struct fe_place *p = &fe_places[fe_nplaces++];
  memset(p, 0, sizeof(*p));
  p->kind = kind;
  snprintf(p->label, sizeof(p->label), "%s", label);
  if (path) snprintf(p->path, sizeof(p->path), "%s", path);
  if (mtp_dev) snprintf(p->mtp_dev, sizeof(p->mtp_dev), "%s", mtp_dev);
  if (mtp_storage) snprintf(p->mtp_storage, sizeof(p->mtp_storage), "%s", mtp_storage);
  if (mtp_desc) snprintf(p->mtp_desc, sizeof(p->mtp_desc), "%s", mtp_desc);
  p->total_bytes = total_b;
  p->free_bytes = free_b;
  p->hide_sys = hide_sys;
  p->locked = locked;
}

static int fe_hw_changed(void) {
#ifdef LUXMENU_SIM
  return 0;
#else
  struct stat su, sm;
  time_t ut = !stat("/dev/bus/usb/001", &su) ? su.st_mtime : 0;
  time_t mt = !stat("/media", &sm) ? sm.st_mtime : 0;
  if (ut != fe_usb_mtime || mt != fe_mnt_mtime) {
    fe_usb_mtime = ut;
    fe_mnt_mtime = mt;
    return 1;
  }
  return 0;
#endif
}

/* Discover local places, mounted external USB sticks (/media/<label>), and connected Android MTP phones. */
static void fe_scan_places(int probe_hw) {
  uint32_t now = now_ms();
  int changed = fe_hw_changed();
  if (!probe_hw && fe_nplaces > 0 && !changed && now - fe_hw_scan_t < 15000)
    return;
  if (probe_hw || changed)
    fe_mtp_cache_clear();
  fe_hw_scan_t = now;

  char prev_key[128] = "";
  if (fe_nplaces > 0 && fe_place >= 0 && fe_place < fe_nplaces) {
    if (fe_places[fe_place].kind == FE_MTP)
      snprintf(prev_key, sizeof(prev_key), "mtp:%s:%s", fe_places[fe_place].mtp_dev, fe_places[fe_place].mtp_storage);
    else
      snprintf(prev_key, sizeof(prev_key), "fs:%s", fe_places[fe_place].path);
  }

  fe_nplaces = 0;
  struct statvfs vs;
  long long root_tot = 0, root_free = 0;
  if (!statvfs(sys_path("/root/media"), &vs) && vs.f_blocks) {
    root_tot = (long long)vs.f_blocks * (long long)vs.f_frsize;
    root_free = (long long)vs.f_bavail * (long long)vs.f_frsize;
  }

  /* Built-in Favorites */
  fe_add_place(FE_LOCAL, I("fe.place.media"), "/root/media", NULL, NULL, NULL, root_tot, root_free, 0, 0);
  fe_add_place(FE_LOCAL, I("fe.place.roms"), "/root/roms", NULL, NULL, NULL, root_tot, root_free, 0, 0);
  if (!statvfs(sys_path("/mnt/stick"), &vs) && vs.f_blocks) {
    fe_add_place(FE_LOCAL, I("fe.place.stick"), "/mnt/stick", NULL, NULL, NULL,
                 (long long)vs.f_blocks * (long long)vs.f_frsize,
                 (long long)vs.f_bavail * (long long)vs.f_frsize, 1, 0);
  }

#ifndef LUXMENU_SIM
  /* External USB drives */
  if ((probe_hw || changed) && !access("/usr/local/sbin/lux-usb-mount", X_OK)) {
    FILE *pf = popen("/usr/local/sbin/lux-usb-mount scan 2>/dev/null", "r");
    if (pf) pclose(pf);
  }
  if (!access("/usr/local/sbin/lux-usb-mount", X_OK)) {
    FILE *pf = popen("/usr/local/sbin/lux-usb-mount list 2>/dev/null", "r");
    if (pf) {
      char line[512];
      while (fgets(line, sizeof(line), pf)) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char *dev = line;
        char *lbl = strchr(dev, '\t'); if (!lbl) continue; *lbl++ = 0;
        char *mp  = strchr(lbl, '\t'); if (!mp)  continue; *mp++  = 0;
        char *tb  = strchr(mp,  '\t'); if (!tb)  continue; *tb++  = 0;
        char *fb  = strchr(tb,  '\t'); if (!fb)  continue; *fb++  = 0;
        fe_add_place(FE_USB, lbl[0] ? lbl : "USB", mp, NULL, NULL, dev,
                     strtoll(tb, NULL, 10), strtoll(fb, NULL, 10), 0, 0);
      }
      pclose(pf);
    }
  } else
#endif
  {
    DIR *md = opendir(sys_path("/media"));
    struct dirent *de;
    while (md && (de = readdir(md))) {
      if (de->d_name[0] == '.') continue;
      char mp[300];
      snprintf(mp, sizeof(mp), "/media/%s", de->d_name);
      struct stat st;
      if (!stat(sys_path(mp), &st) && S_ISDIR(st.st_mode))
        fe_add_place(FE_USB, de->d_name, mp, NULL, NULL, NULL, 0, 0, 0, 0);
    }
    if (md) closedir(md);
  }

#ifndef LUXMENU_SIM
  /* Android USB MTP phones. A phone that does not answer (plugged in with its screen locked) costs
   * a bulk OUT timeout, and on this USB controller each of those has reset the system stick, which
   * is on the same bus (docs/linux/FILES_MEDIA_2026-12-07.md). So a phone is spoken to only when
   * the user asks (OK or PLAY on its entry, Rescan): until then it is listed from sysfs alone,
   * as locked, with the text that says to unlock it and press OK; what it answered is remembered
   * until a USB device comes or goes. */
  static struct fe_place mtp_keep[4];
  static int mtp_keep_n = -1;
  if (changed && !probe_hw) mtp_keep_n = -1;
  if (!probe_hw && mtp_keep_n >= 0) {
    for (int i = 0; i < mtp_keep_n; i++)
      fe_add_place(FE_MTP, mtp_keep[i].label, NULL, mtp_keep[i].mtp_dev, mtp_keep[i].mtp_storage, mtp_keep[i].mtp_desc,
                   mtp_keep[i].total_bytes, mtp_keep[i].free_bytes, 0, mtp_keep[i].locked);
  } else if (!probe_hw) {
    DIR *ud = opendir("/sys/bus/usb/devices");
    struct dirent *de;
    while (ud && (de = readdir(ud))) {
      char p[320], cls[8] = "", bus[8] = "", dev[8] = "", prod[64] = "", bdev[24];
      int still = 0;
      if (de->d_name[0] == '.' || strchr(de->d_name, ':') || !strncmp(de->d_name, "usb", 3)) continue;
      for (int i = 0; i < 4 && !still; i++) { /* an interface of the still-image class: MTP or PTP */
        snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/%s:1.%d/bInterfaceClass", de->d_name, de->d_name, i);
        FILE *f = fopen(p, "r");
        if (f) { if (fgets(cls, sizeof(cls), f) && !strncmp(cls, "06", 2)) still = 1; fclose(f); }
      }
      if (!still) continue;
      snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/busnum", de->d_name);
      FILE *f = fopen(p, "r"); if (f) { if (!fgets(bus, sizeof(bus), f)) bus[0] = 0; fclose(f); }
      snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/devnum", de->d_name);
      f = fopen(p, "r"); if (f) { if (!fgets(dev, sizeof(dev), f)) dev[0] = 0; fclose(f); }
      snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/product", de->d_name);
      f = fopen(p, "r"); if (f) { if (!fgets(prod, sizeof(prod), f)) prod[0] = 0; fclose(f); }
      prod[strcspn(prod, "\n")] = 0;
      snprintf(bdev, sizeof(bdev), "%d:%d", atoi(bus), atoi(dev));
      fe_add_place(FE_MTP, prod[0] ? prod : "Android USB", NULL, bdev, "0", "", 0, 0, 0, 1);
    }
    if (ud) closedir(ud);
  } else if (!access("/usr/local/bin/luxmtp", X_OK)) {
    FILE *pf = popen("/usr/local/bin/luxmtp list 2>/dev/null", "r");
    mtp_keep_n = 0;
    if (pf) {
      char line[512];
      while (fgets(line, sizeof(line), pf)) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char *bdev = line;
        char *name = strchr(bdev, '\t'); if (!name) continue; *name++ = 0;
        char *sid  = strchr(name, '\t'); if (!sid)  continue; *sid++  = 0;
        char *desc = strchr(sid,  '\t'); if (!desc) continue; *desc++ = 0;
        char *tb   = strchr(desc, '\t'); if (!tb)   continue; *tb++   = 0;
        char *fb   = strchr(tb,   '\t'); if (!fb)   continue; *fb++   = 0;
        int locked = !strcmp(sid, "0");
        fe_add_place(FE_MTP, name[0] ? name : "Android USB", NULL, bdev, sid, desc,
                     strtoll(tb, NULL, 10), strtoll(fb, NULL, 10), 0, locked);
        if (mtp_keep_n < 4 && fe_nplaces > 0)
          mtp_keep[mtp_keep_n++] = fe_places[fe_nplaces - 1];
      }
      pclose(pf);
    }
  }
#endif

  /* Full Linux root filesystem */
  fe_add_place(FE_LOCAL, I("fe.place.system"), "/", NULL, NULL, NULL, root_tot, root_free, 0, 0);

  int found = 0;
  for (int i = 0; i < fe_nplaces; i++) {
    char key[128];
    if (fe_places[i].kind == FE_MTP)
      snprintf(key, sizeof(key), "mtp:%s:%s", fe_places[i].mtp_dev, fe_places[i].mtp_storage);
    else
      snprintf(key, sizeof(key), "fs:%s", fe_places[i].path);
    if (prev_key[0] && !strcmp(prev_key, key)) {
      fe_place = i;
      found = 1;
      break;
    }
  }
  if (!found) {
    fe_place = clamp(fe_place, 0, fe_nplaces ? fe_nplaces - 1 : 0);
    fe_loaded_place = -1;
    fe_depth = 0;
  }
}

/* ---------------------------------------------------------------- Directory loading */

static void fe_load_dir(void) {
  if (!fe_raw)
    fe_raw = calloc(FE_MAX_ENTRIES, sizeof(*fe_raw));
  fe_raw_count = 0;
  fe_act_open = 0;
  fe_del_confirm = 0;
  if (fe_nplaces <= 0 || fe_place < 0 || fe_place >= fe_nplaces) {
    fe_apply_view(NULL);
    return;
  }
  const struct fe_place *pl = &fe_places[fe_place];

  if (fe_depth > 0) {
    struct fe_entry *up = &fe_raw[fe_raw_count++];
    memset(up, 0, sizeof(*up));
    snprintf(up->name, sizeof(up->name), "..");
    up->type = FT_UP;
  }

  if (pl->kind == FE_MTP) {
    if (pl->locked) { fe_apply_view(NULL); return; }
#ifndef LUXMENU_SIM
    char ckey[96];
    snprintf(ckey, sizeof(ckey), "%s:%s:%s", pl->mtp_dev, pl->mtp_storage,
             fe_cur_mtp[0] ? fe_cur_mtp : "ffffffff");
    /* Check in-memory MTP directory cache first (0 ms instant!) */
    for (int c = 0; c < FE_MTP_CACHE_N; c++) {
      if (fe_mtp_cache[c].items && !strcmp(fe_mtp_cache[c].key, ckey)) {
        fe_mtp_cache[c].stamp = now_ms();
        for (int i = 0; i < fe_mtp_cache[c].count && fe_raw_count < FE_MAX_ENTRIES; i++)
          fe_raw[fe_raw_count++] = fe_mtp_cache[c].items[i];
        fe_apply_view(NULL);
        return;
      }
    }
    int base = fe_raw_count;
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "/usr/local/bin/luxmtp ls %s %s %s 2>/dev/null",
             pl->mtp_dev, pl->mtp_storage, fe_cur_mtp[0] ? fe_cur_mtp : "ffffffff");
    FILE *pf = popen(cmd, "r");
    if (pf) {
      char line[512];
      while (fgets(line, sizeof(line), pf) && fe_raw_count < FE_MAX_ENTRIES) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        char *h  = line;
        char *k  = strchr(h, '\t'); if (!k) continue; *k++ = 0;
        char *sz = strchr(k, '\t'); if (!sz) continue; *sz++ = 0;
        char *mt = strchr(sz, '\t'); if (!mt) continue; *mt++ = 0;
        char *nm = strchr(mt, '\t'); if (!nm) continue; *nm++ = 0;
        if (!nm[0]) continue;
        struct fe_entry *e = &fe_raw[fe_raw_count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", nm);
        snprintf(e->mtp_handle, sizeof(e->mtp_handle), "%s", h);
        e->size = strtoll(sz, NULL, 10);
        e->mtime = strtol(mt, NULL, 10);
        e->type = fe_classify(nm, k[0] == 'D');
      }
      pclose(pf);
    }
    /* Store in LRU cache */
    int n_got = fe_raw_count - base;
    if (n_got > 0) {
      int slot = 0;
      for (int c = 1; c < FE_MTP_CACHE_N; c++) {
        if (!fe_mtp_cache[c].items) { slot = c; break; }
        if (fe_mtp_cache[c].stamp < fe_mtp_cache[slot].stamp) slot = c;
      }
      free(fe_mtp_cache[slot].items);
      fe_mtp_cache[slot].items = malloc((size_t)n_got * sizeof(struct fe_entry));
      if (fe_mtp_cache[slot].items) {
        memcpy(fe_mtp_cache[slot].items, fe_raw + base, (size_t)n_got * sizeof(struct fe_entry));
        fe_mtp_cache[slot].count = n_got;
        fe_mtp_cache[slot].stamp = now_ms();
        snprintf(fe_mtp_cache[slot].key, sizeof(fe_mtp_cache[slot].key), "%s", ckey);
      }
    }
#endif
  } else {
    const char *dirp = fe_cur_path[0] ? fe_cur_path : pl->path;
    DIR *d = opendir(sys_path(dirp));
    if (d) {
      struct dirent *de;
      while ((de = readdir(d)) && fe_raw_count < FE_MAX_ENTRIES) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (pl->hide_sys && fe_depth == 0 && fe_is_sys_dir(de->d_name)) continue;
        char full[PATH_MAX];
        if (!strcmp(dirp, "/"))
          snprintf(full, sizeof(full), "/%s", de->d_name);
        else
          snprintf(full, sizeof(full), "%s/%s", dirp, de->d_name);
        struct stat lst, st;
        int is_link = (lstat(sys_path(full), &lst) == 0 && S_ISLNK(lst.st_mode));
        if (stat(sys_path(full), &st) != 0) {
          if (!is_link) continue;
          st = lst;
        }
        int is_dir = S_ISDIR(st.st_mode);
        if (!is_dir && !S_ISREG(st.st_mode)) continue;
        struct fe_entry *e = &fe_raw[fe_raw_count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        e->size = is_dir ? 0 : (long long)st.st_size;
        e->mtime = (long)st.st_mtime;
        e->mode = (uint32_t)st.st_mode;
        e->is_link = (uint8_t)is_link;
        e->type = fe_classify(de->d_name, is_dir);
      }
      closedir(d);
    }
  }
  fe_apply_view(NULL);
}

static void fe_select_place(int idx) {
  if (fe_nplaces <= 0) return;
  fe_place = clamp(idx, 0, fe_nplaces - 1);
  fe_loaded_place = fe_place;
  fe_depth = 0;
  fe_row = 0;
  fe_act_open = 0;
  fe_del_confirm = 0;
  const struct fe_place *pl = &fe_places[fe_place];
  snprintf(fe_cur_path, sizeof(fe_cur_path), "%s", pl->path);
  snprintf(fe_cur_mtp, sizeof(fe_cur_mtp), "ffffffff");
  fe_load_dir();
}

static void rescan_media(void) {
  fe_scan_places(0);
  if (fe_loaded_place != fe_place || fe_raw_count == 0)
    fe_select_place(fe_place);
  else
    fe_load_dir();
  med_scan_t = now_ms();
}

static void fe_enter_dir(int row) {
  if (row < 0 || row >= fe_count || fe_nplaces <= 0) return;
  const struct fe_entry *e = &fe_entries[row];
  const struct fe_place *pl = &fe_places[fe_place];
  if (e->type == FT_UP) {
    if (fe_depth > 0) {
      fe_depth--;
      snprintf(fe_cur_path, sizeof(fe_cur_path), "%s", fe_stack[fe_depth].path);
      snprintf(fe_cur_mtp, sizeof(fe_cur_mtp), "%s", fe_stack[fe_depth].mtp_handle);
      int prev = fe_stack[fe_depth].saved_row;
      fe_load_dir();
      fe_row = clamp(prev, 0, fe_count ? fe_count - 1 : 0);
    }
    return;
  }
  if (e->type != FT_DIR || fe_depth >= FE_MAX_DEPTH) return;
  snprintf(fe_stack[fe_depth].path, sizeof(fe_stack[fe_depth].path), "%s", fe_cur_path);
  snprintf(fe_stack[fe_depth].mtp_handle, sizeof(fe_stack[fe_depth].mtp_handle), "%s", fe_cur_mtp);
  snprintf(fe_stack[fe_depth].crumb, sizeof(fe_stack[fe_depth].crumb), "%s", e->name);
  fe_stack[fe_depth].saved_row = row;
  fe_depth++;

  if (pl->kind == FE_MTP) {
    snprintf(fe_cur_mtp, sizeof(fe_cur_mtp), "%s", e->mtp_handle);
  } else {
    char next[PATH_MAX];
    if (!strcmp(fe_cur_path, "/"))
      snprintf(next, sizeof(next), "/%s", e->name);
    else
      snprintf(next, sizeof(next), "%s/%s", fe_cur_path, e->name);
    snprintf(fe_cur_path, sizeof(fe_cur_path), "%s", next);
  }
  fe_row = 0;
  fe_load_dir();
}

static int fe_go_up(void) {
  if (fe_depth <= 0) return 0;
  fe_depth--;
  snprintf(fe_cur_path, sizeof(fe_cur_path), "%s", fe_stack[fe_depth].path);
  snprintf(fe_cur_mtp, sizeof(fe_cur_mtp), "%s", fe_stack[fe_depth].mtp_handle);
  int prev = fe_stack[fe_depth].saved_row;
  fe_load_dir();
  fe_row = clamp(prev, 0, fe_count ? fe_count - 1 : 0);
  return 1;
}

/* ---------------------------------------------------------------- File staging & luximg */

/* Resolve an entry to a local readable path; for MTP entries, fetch via luxmtp into cache. */
static int fe_entry_local_path(const struct fe_entry *e, char *out, size_t cap, int for_video, int silent) {
  const struct fe_place *pl = &fe_places[fe_place];
  if (pl->kind != FE_MTP) {
    if (!strcmp(fe_cur_path, "/"))
      snprintf(out, cap, "/%s", e->name);
    else
      snprintf(out, cap, "%s/%s", fe_cur_path, e->name);
    return 0;
  }
#ifdef LUXMENU_SIM
  (void)for_video; (void)silent;
  out[0] = 0;
  return -1;
#else
  const char *cdir = (for_video && e->size > 12 * 1024 * 1024LL)
                         ? "/root/media/.mtp-cache"
                         : "/tmp/luxmtp-cache";
  mkdir(cdir, 0755);
  const char *ext = fe_ext(e->name);
  snprintf(out, cap, "%s/%s.%s", cdir, e->mtp_handle, ext[0] ? ext : "bin");
  struct stat st;
  if (!stat(out, &st) && (long long)st.st_size == e->size && e->size > 0)
    return 0;
  if (!silent) {
    say(I("fe.fetching"), C_MEDIA, 60000);
    ui_frame();
  }
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    execl("/usr/local/bin/luxmtp", "luxmtp", "get", pl->mtp_dev, e->mtp_handle, out, (char *)NULL);
    _exit(127);
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  if (!silent) notice_until = 0;
  return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
#endif
}

/* Load a pre-decoded .limg file produced by luximg into struct vf_photo. */
static int fe_load_limg(const char *limg_path, struct vf_photo *out,
                        uint32_t *orig_w, uint32_t *orig_h, char *fmt, size_t fmt_cap) {
  int fd = open(limg_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  struct limg_hdr hdr;
  if (read(fd, &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) ||
      memcmp(hdr.magic, "LIMG", 4) ||
      !hdr.out_w || !hdr.out_h || hdr.out_w > 1920 || hdr.out_h > 1080) {
    close(fd);
    return -1;
  }
  size_t bytes = (size_t)hdr.out_w * hdr.out_h * 4;
  uint32_t *px = malloc(bytes);
  if (!px) { close(fd); return -1; }
  size_t got = 0;
  uint8_t *bp = (uint8_t *)px;
  while (got < bytes) {
    ssize_t n = read(fd, bp + got, bytes - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) { free(px); close(fd); return -1; }
    got += (size_t)n;
  }
  close(fd);
  vf_photo_free(out);
  out->pixels = px;
  out->width = hdr.out_w;
  out->height = hdr.out_h;
  if (orig_w) *orig_w = hdr.orig_w;
  if (orig_h) *orig_h = hdr.orig_h;
  if (fmt && fmt_cap) snprintf(fmt, fmt_cap, "%.11s", hdr.fmt);
  return 0;
}

#ifndef LUXMENU_SIM
static void fe_limg_cache_path(const char *key, int max_w, int max_h, char *out, size_t cap) {
  mkdir("/tmp/luximg-cache", 0755);
  snprintf(out, cap, "/tmp/luximg-cache/%08x_%dx%d.limg", fe_hash_str(key), max_w, max_h);
}
#endif

/* Decode an image via /usr/local/bin/luximg (cached in /tmp/luximg-cache), fallback to vf_photo_load. */
static int fe_decode_photo(const char *path, const char *cache_key, struct vf_photo *out,
                           int max_w, int max_h, uint32_t *ow, uint32_t *oh,
                           char *fmt, size_t fmt_cap, char *err, size_t err_cap) {
#ifndef LUXMENU_SIM
  if (!access("/usr/local/bin/luximg", X_OK)) {
    char limg[160];
    fe_limg_cache_path(cache_key, max_w, max_h, limg, sizeof(limg));
    if (fe_load_limg(limg, out, ow, oh, fmt, fmt_cap) == 0)
      return 0;
    char mw[16], mh[16];
    snprintf(mw, sizeof(mw), "%d", max_w);
    snprintf(mh, sizeof(mh), "%d", max_h);
    pid_t pid = fork();
    if (pid == 0) {
      int dn = open("/dev/null", O_RDWR);
      if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
      execl("/usr/local/bin/luximg", "luximg", path, limg, mw, mh, (char *)NULL);
      _exit(127);
    }
    if (pid > 0) {
      int st = 0;
      uint32_t t0 = now_ms();
      int done = 0;
      while (now_ms() - t0 < 8000) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) { done = 1; break; }
        if (r < 0 && errno != EINTR) break;
        struct timespec ts = { 0, 10000000L };
        nanosleep(&ts, NULL);
      }
      if (!done) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
      } else if (WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
                 fe_load_limg(limg, out, ow, oh, fmt, fmt_cap) == 0) {
        return 0;
      }
      if (err && err_cap) snprintf(err, err_cap, "%s", I("media.err_photo"));
      return -1;
    }
  }
#endif
  int fd = open(sys_path(path), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  int ok = fd >= 0 && vf_photo_load(out, fd, err, err_cap) == 0;
  if (fd >= 0) close(fd);
  if (ok) {
    if (ow) *ow = out->width;
    if (oh) *oh = out->height;
    if (fmt && fmt_cap) snprintf(fmt, fmt_cap, "%s", fe_ext(path));
    return 0;
  }
  return -1;
}

/* ---------------------------------------------------------------- Photo Viewer + Prefetch */

static int fe_find_next_photo(int from, int step) {
  if (fe_count <= 0) return -1;
  for (int i = 1; i < fe_count; i++) {
    int r = (from + i * step + fe_count * 4) % fe_count;
    if (fe_entries[r].type == FT_PHOTO && fe_photo_viewable(fe_entries[r].name))
      return r;
  }
  return -1;
}

/* Non-blocking background prefetch of the next photo (downloads MTP + runs luximg in child). */
static void fe_prefetch_next_photo(int cur_row) {
#ifdef LUXMENU_SIM
  (void)cur_row;
#else
  fe_reap_child(&fe_prefetch_pid, 0);
  if (fe_prefetch_pid > 0 || access("/usr/local/bin/luximg", X_OK) != 0) return;
  int nxt = fe_find_next_photo(cur_row, 1);
  if (nxt < 0 || nxt == cur_row) return;
  const struct fe_entry *e = &fe_entries[nxt];
  const struct fe_place *pl = &fe_places[fe_place];
  char key[320], limg[160], src[PATH_MAX];
  if (pl->kind == FE_MTP) {
    snprintf(key, sizeof(key), "mtp:%s:%s:%lld", pl->mtp_dev, e->mtp_handle, e->size);
    const char *ext = fe_ext(e->name);
    mkdir("/tmp/luxmtp-cache", 0755);
    snprintf(src, sizeof(src), "/tmp/luxmtp-cache/%s.%s", e->mtp_handle, ext[0] ? ext : "bin");
  } else {
    if (!strcmp(fe_cur_path, "/")) snprintf(src, sizeof(src), "/%s", e->name);
    else snprintf(src, sizeof(src), "%s/%s", fe_cur_path, e->name);
    snprintf(key, sizeof(key), "fs:%s:%ld:%lld", src, e->mtime, e->size);
  }
  fe_limg_cache_path(key, 1280, 720, limg, sizeof(limg));
  if (!access(limg, R_OK)) return; /* already prefetched! */

  pid_t pid = fork();
  if (pid == 0) {
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    if (pl->kind == FE_MTP) {
      struct stat st;
      if (stat(src, &st) != 0 || (long long)st.st_size != e->size) {
        pid_t mp = fork();
        if (mp == 0) {
          execl("/usr/local/bin/luxmtp", "luxmtp", "get", pl->mtp_dev, e->mtp_handle, src, (char *)NULL);
          _exit(127);
        }
        int mst = 0;
        if (mp > 0) waitpid(mp, &mst, 0);
        if (!WIFEXITED(mst) || WEXITSTATUS(mst) != 0) _exit(1);
      }
    }
    execl("/usr/local/bin/luximg", "luximg", src, limg, "1280", "720", (char *)NULL);
    _exit(127);
  }
  if (pid > 0) fe_prefetch_pid = pid;
#endif
}

/* Open photo at `row`. If `skip_step != 0` and it's unreadable/corrupt, skip forward/back cleanly
 * without ever kicking the user out to the file list! */
static int fe_open_photo_ex(int row, int skip_step) {
  if (fe_count <= 0) return -1;
  int max_tries = skip_step ? fe_count : 1;
  int cur = clamp(row, 0, fe_count - 1);
  int skipped = 0;
  char last_err[128] = "";
  const struct fe_place *pl = &fe_places[fe_place];

  for (int t = 0; t < max_tries; t++) {
    const struct fe_entry *e = &fe_entries[cur];
    if (e->type == FT_PHOTO && fe_photo_viewable(e->name)) {
      char path[PATH_MAX], key[320], err[128], fmt[16] = "";
      uint32_t ow = 0, oh = 0;
      snprintf(err, sizeof(err), "%s", I("media.err_photo"));
      int ok = 0;
      if (fe_entry_local_path(e, path, sizeof(path), 0, skip_step != 0 && slide_running) == 0) {
        if (pl->kind == FE_MTP)
          snprintf(key, sizeof(key), "mtp:%s:%s:%lld", pl->mtp_dev, e->mtp_handle, e->size);
        else
          snprintf(key, sizeof(key), "fs:%s:%ld:%lld", path, e->mtime, e->size);
        ok = fe_decode_photo(path, key, &photo, 1280, 720, &ow, &oh, fmt, sizeof(fmt), err, sizeof(err)) == 0;
      } else {
        snprintf(err, sizeof(err), "%s", I("fe.err.fetch"));
      }
      if (ok) {
        fe_row = cur;
        fe_photo_open = 1;
        fe_photo_err[0] = 0;
        snprintf(fe_photo_name, sizeof(fe_photo_name), "%s", e->name);
        snprintf(fe_photo_fmt, sizeof(fe_photo_fmt), "%s", fmt);
        fe_photo_orig_w = ow;
        fe_photo_orig_h = oh;
        photo_generation++;
        slide_tick = now_ms();
        crisp_due = 1;
        if (skipped > 0)
          say(I("fe.skipped_bad"), C_MUTE, 1800);
        else
          notice_until = 0;
        fe_prefetch_next_photo(cur);
        return 0;
      }
      snprintf(last_err, sizeof(last_err), "%s", err);
      skipped++;
    }
    if (!skip_step) break;
    int nxt = fe_find_next_photo(cur, skip_step);
    if (nxt < 0 || nxt == row) break;
    cur = nxt;
  }

  /* Stay gracefully inside the viewer with a clean placeholder card instead of booting to menu */
  fe_row = clamp(row, 0, fe_count - 1);
  vf_photo_free(&photo);
  fe_photo_open = 1;
  slide_running = 0;
  snprintf(fe_photo_name, sizeof(fe_photo_name), "%s", fe_entries[fe_row].name);
  snprintf(fe_photo_err, sizeof(fe_photo_err), "%s", last_err[0] ? last_err : I("media.err_photo"));
  fe_photo_fmt[0] = 0;
  fe_photo_orig_w = fe_photo_orig_h = 0;
  crisp_due = 1;
  return -1;
}

static void fe_open_photo(int row) { fe_open_photo_ex(row, 0); }

static void next_photo(int step) {
  if (fe_count <= 0) { slide_running = 0; crisp_due = 1; return; }
  int nxt = fe_find_next_photo(fe_row, step);
  if (nxt < 0) { slide_running = 0; crisp_due = 1; return; }
  fe_open_photo_ex(nxt, step);
}

/* Rotate currently displayed photo 90° clockwise in pure integer RAM. */
static const int fe_photo_zooms[] = {256, 384, 512, 768, 1024, 1536, 2048};

/* a new picture (or a turned one) starts fitted and centred */
static void fe_photo_view_sync(void) {
  if (fe_photo_view_gen == photo_generation) return;
  fe_photo_view_gen = photo_generation;
  fe_photo_zoom = 256;
  fe_photo_cx = fe_photo_cy = 32768;
  fe_photo_moving = 0;
}

static void fe_photo_rotate(void);

/* The keys of the picture viewer. MENU is not among them (the Settings panel, as everywhere).
 * Returns 1 when BACK only left the options or the moving mode. */
static int fe_photo_key(int k) {
  int nz = (int)(sizeof(fe_photo_zooms) / sizeof(fe_photo_zooms[0])), zi = 0;

  fe_photo_view_sync();
  while (zi < nz - 1 && fe_photo_zooms[zi] < fe_photo_zoom) zi++;
  crisp_due = 1;
  if (fe_photo_moving) { /* the arrows move the enlarged picture by an eighth of the screen */
    int step = 8192 * 256 / fe_photo_zoom;
    if (k == K_LEFT) fe_photo_cx -= step;
    else if (k == K_RIGHT) fe_photo_cx += step;
    else if (k == K_UP) fe_photo_cy -= step;
    else if (k == K_DOWN) fe_photo_cy += step;
    else if (k == K_OK || k == K_PLAY || k == K_BACK) { fe_photo_moving = 0; return k == K_BACK; }
    fe_photo_cx = clamp(fe_photo_cx, 0, 65536);
    fe_photo_cy = clamp(fe_photo_cy, 0, 65536);
    return 0;
  }
  if (fe_photo_panel) {
    if (k == K_BACK) { fe_photo_panel = 0; return 1; }
    if (k == K_UP) { if (fe_photo_prow > 0) fe_photo_prow--; }
    else if (k == K_DOWN) { if (fe_photo_prow < 3) fe_photo_prow++; else fe_photo_panel = 0; }
    else if (fe_photo_prow == 0 && (k == K_LEFT || k == K_RIGHT)) {
      zi = clamp(zi + (k == K_RIGHT ? 1 : -1), 0, nz - 1);
      fe_photo_zoom = fe_photo_zooms[zi];
    } else if (fe_photo_prow == 1 && (k == K_OK || k == K_PLAY || k == K_RIGHT)) {
      if (fe_photo_zoom <= 256) fe_photo_zoom = fe_photo_zooms[2]; /* nothing to move at 1x: 2x first */
      fe_photo_panel = 0;
      fe_photo_moving = 1;
    } else if (fe_photo_prow == 2 && (k == K_OK || k == K_PLAY || k == K_LEFT || k == K_RIGHT)) {
      fe_photo_rotate();
      fe_photo_view_sync();
    } else if (fe_photo_prow == 3 && (k == K_OK || k == K_PLAY || k == K_LEFT || k == K_RIGHT)) {
      slide_running = !slide_running;
      slide_tick = now_ms();
    }
    return 0;
  }
  if (k == K_BACK) return 0;
  if (k == K_RIGHT || k == K_LEFT) next_photo(k == K_RIGHT ? 1 : -1);
  else if (k == K_DOWN) fe_photo_hud = 0;
  else if (k == K_UP && !fe_photo_hud) fe_photo_hud = 1; /* the texts back first, the options on the next UP */
  else if (k == K_UP) { fe_photo_panel = 1; fe_photo_prow = 0; }
  else if (k == K_PLAY || k == K_OK) { slide_running = !slide_running; slide_tick = now_ms(); }
  return 0;
}

static void fe_photo_rotate(void) {
  if (!photo.pixels || !photo.width || !photo.height) return;
  unsigned sw = photo.width, sh = photo.height;
  uint32_t *dst = malloc((size_t)sw * sh * 4);
  if (!dst) return;
  for (unsigned y = 0; y < sh; y++)
    for (unsigned x = 0; x < sw; x++)
      dst[(size_t)x * sh + (sh - 1 - y)] = photo.pixels[(size_t)y * sw + x];
  free(photo.pixels);
  photo.pixels = dst;
  photo.width = sh;
  photo.height = sw;
  photo_generation++;
  crisp_due = 1;
}

/* ---------------------------------------------------------------- Quick Look Async Thumbnail */

static void fe_thumb_schedule(uint32_t t) {
#ifdef LUXMENU_SIM
  (void)t;
#else
  if (fe_photo_open || fe_aud_open || fe_text_open || fe_act_open || !fe_in ||
      fe_count <= 0 || fe_row < 0 || fe_row >= fe_count)
    return;
  const struct fe_entry *e = &fe_entries[fe_row];
  if (e->type != FT_PHOTO || !fe_photo_viewable(e->name)) {
    if (fe_thumb.pixels) fe_clear_thumb();
    return;
  }
  if (fe_thumb_ready_row == fe_row) return;
  if (fe_thumb_want_row != fe_row) {
    fe_thumb_want_row = fe_row;
    fe_thumb_hover_t = t;
    return;
  }
  if (t - fe_thumb_hover_t < 160 || fe_thumb_pid > 0) return;
  if (access("/usr/local/bin/luximg", X_OK) != 0) return;

  const struct fe_place *pl = &fe_places[fe_place];
  char key[320], src[PATH_MAX];
  int is_mtp = (pl->kind == FE_MTP);
  if (is_mtp) {
    snprintf(key, sizeof(key), "mtpth:%s:%s:%lld", pl->mtp_dev, e->mtp_handle, e->size);
    mkdir("/tmp/luxmtp-cache", 0755);
    snprintf(src, sizeof(src), "/tmp/luxmtp-cache/th_%s.jpg", e->mtp_handle);
  } else {
    if (!strcmp(fe_cur_path, "/")) snprintf(src, sizeof(src), "/%s", e->name);
    else snprintf(src, sizeof(src), "%s/%s", fe_cur_path, e->name);
    snprintf(key, sizeof(key), "fsth:%s:%ld:%lld", src, e->mtime, e->size);
  }
  fe_limg_cache_path(key, 344, 192, fe_thumb_out, sizeof(fe_thumb_out));
  if (fe_load_limg(fe_thumb_out, &fe_thumb, &fe_thumb_ow, &fe_thumb_oh,
                   fe_thumb_fmt, sizeof(fe_thumb_fmt)) == 0) {
    fe_thumb_ready_row = fe_row;
    fe_thumb_gen++;
    crisp_due = 1;
    return;
  }

  pid_t pid = fork();
  if (pid == 0) {
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    if (is_mtp) {
      if (access(src, R_OK) != 0) {
        pid_t mp = fork();
        if (mp == 0) {
          execl("/usr/local/bin/luxmtp", "luxmtp", "thumb", pl->mtp_dev, e->mtp_handle, src, (char *)NULL);
          _exit(127);
        }
        int mst = 0;
        if (mp > 0) waitpid(mp, &mst, 0);
        if (!WIFEXITED(mst) || WEXITSTATUS(mst) != 0) _exit(1);
      }
    }
    execl("/usr/local/bin/luximg", "luximg", src, fe_thumb_out, "344", "192", (char *)NULL);
    _exit(127);
  }
  if (pid > 0) fe_thumb_pid = pid;
#endif
}

/* ---------------------------------------------------------------- Audio Player + Equalizer */

static int fe_find_next_audio(int from, int step) {
  if (fe_count <= 0) return -1;
  for (int i = 1; i <= fe_count; i++) {
    int r = (from + i * step + fe_count * 4) % fe_count;
    if (fe_entries[r].type == FT_AUDIO && fe_audio_playable(fe_entries[r].name))
      return r;
  }
  return -1;
}

static int fe_open_audio(int row, int skip_step) {
  if (fe_count <= 0) return -1;
  fe_reap_child(&fe_thumb_pid, 1);
  fe_reap_child(&fe_prefetch_pid, 1);
  int keep_theme = fe_aud_theme, keep_rep = fe_aud_repeat, keep_hud = fe_aud_hud;
  fe_close_audio();
  fe_aud_theme = keep_theme;
  fe_aud_repeat = keep_rep;
  fe_aud_hud = keep_hud;

  int max_tries = skip_step ? fe_count : 1;
  int cur = clamp(row, 0, fe_count - 1);

  for (int tries = 0; tries < max_tries; tries++) {
    const struct fe_entry *e = &fe_entries[cur];
    if (e->type == FT_AUDIO && fe_audio_playable(e->name)) {
      char path[PATH_MAX];
      const struct fe_place *pl = &fe_places[fe_place];
      int got_path = 0;
      if (pl->kind == FE_MTP && e->size > 0) {
        snprintf(path, sizeof(path), "mtp://%s/%s/%lld", pl->mtp_dev, e->mtp_handle, e->size);
        got_path = 1;
      } else if (fe_entry_local_path(e, path, sizeof(path), 0, skip_step != 0) == 0) {
        got_path = 1;
      }
      if (got_path) {
        fe_row = cur;
        fe_aud_row = cur;
        fe_aud_open = 1;
        fe_aud_paused = 0;
        fe_aud_err = 0;
        fe_aud_err_msg[0] = 0;
        snprintf(fe_aud_name, sizeof(fe_aud_name), "%s", e->name);
#ifndef LUXMENU_SIM
        if (access("/usr/local/bin/luxaud", X_OK) != 0) {
          fe_aud_err = 1;
          snprintf(fe_aud_err_msg, sizeof(fe_aud_err_msg), "%s", I("media.say.no_play"));
          crisp_due = 1;
          return -1;
        }
        int p[2];
        if (pipe(p) == 0) {
          /* Pre-create state file so mmap works immediately */
          int sfd = open(LUXAUD_STATE_PATH, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
          if (sfd >= 0) {
            if (ftruncate(sfd, sizeof(struct luxaud_state)) == 0)
              fe_aud_st = mmap(NULL, sizeof(*fe_aud_st), PROT_READ, MAP_SHARED, sfd, 0);
            close(sfd);
          }
          pid_t pid = fork();
          if (pid == 0) {
            dup2(p[0], 0);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            close(p[0]); close(p[1]);
            execl("/usr/local/bin/luxaud", "luxaud", path, LUXAUD_STATE_PATH, (char *)NULL);
            _exit(127);
          }
          close(p[0]);
          if (pid > 0) {
            /* Yield SCHED_FIFO while audio plays so luxaud & vf-play never starve for CPU! */
            struct sched_param sp = { .sched_priority = 0 };
            sched_setscheduler(0, SCHED_OTHER, &sp);
            fe_aud_pid = pid;
            fe_aud_ctl_fd = p[1];
            if (fe_aud_speed != 100) fe_aud_send_speed(); /* the speed carries on to the next track */
            fe_aud_tick_t = now_ms();
            crisp_due = 1;
            return 0;
          }
          close(p[1]);
        }
#else
        crisp_due = 1;
        return 0;
#endif
      }
    }
    if (!skip_step) break;
    int nxt = fe_find_next_audio(cur, skip_step);
    if (nxt < 0 || nxt == row) break;
    cur = nxt;
  }
  fe_aud_open = 1;
  fe_aud_err = 1;
  snprintf(fe_aud_name, sizeof(fe_aud_name), "%s", fe_entries[clamp(row, 0, fe_count - 1)].name);
  snprintf(fe_aud_err_msg, sizeof(fe_aud_err_msg), "%s", I("fe.err.audio"));
  crisp_due = 1;
  return -1;
}

static void fe_aud_toggle_pause(void) {
  if (!fe_aud_open || fe_aud_err) return;
  fe_aud_paused = !fe_aud_paused;
  if (fe_aud_ctl_fd >= 0) {
    const char *cmd = fe_aud_paused ? "pause\n" : "resume\n";
    ssize_t ign = write(fe_aud_ctl_fd, cmd, strlen(cmd));
    (void)ign;
  }
  crisp_due = 1;
}

static void fe_aud_step(int dir);

/* The options' time row: LEFT/RIGHT move the position by 5 s. */
static void fe_aud_seek(int dir) {
  if (!fe_aud_open || fe_aud_err || fe_aud_ctl_fd < 0 || !fe_aud_st || fe_aud_st == MAP_FAILED ||
      fe_aud_st->magic != LUXAUD_MAGIC)
    return;
  long long pos = (long long)fe_aud_st->pos_ms + dir * 5000, dur = fe_aud_st->dur_ms;
  char cmd[40];
  if (pos < 0) pos = 0;
  if (dur > 1000 && pos > dur - 1000) pos = dur - 1000;
  snprintf(cmd, sizeof(cmd), "seek %lld\n", pos);
  ssize_t ign = write(fe_aud_ctl_fd, cmd, strlen(cmd));
  (void)ign;
  fe_hud_key = 0;
  crisp_due = 1;
}

/* The keys of the music player. The MENU key is not among them: it belongs to the menu's own
 * Settings panel everywhere. Returns 1 when BACK only closed the options. */
static int fe_aud_key(int k) {
  if (fe_aud_panel) {
    if (k == K_BACK) { fe_aud_panel = 0; crisp_due = 1; return 1; }
    if (k == K_UP) { if (fe_aud_prow > 0) fe_aud_prow--; }
    else if (k == K_DOWN) { if (fe_aud_prow < 2) fe_aud_prow++; else fe_aud_panel = 0; }
    else if (k == K_LEFT || k == K_RIGHT) {
      if (fe_aud_prow == 0) {
        fe_aud_seek(k == K_RIGHT ? 1 : -1);
      } else if (fe_aud_prow == 1) {
        int n = (int)(sizeof(fe_aud_speeds) / sizeof(fe_aud_speeds[0])), i = 0;
        while (i < n - 1 && fe_aud_speeds[i] < fe_aud_speed) i++;
        i = clamp(i + (k == K_RIGHT ? 1 : -1), 0, n - 1);
        fe_aud_speed = fe_aud_speeds[i];
        fe_aud_send_speed();
      } else {
        fe_aud_theme = (fe_aud_theme + (k == K_RIGHT ? 1 : VIZ_PALETTES - 1)) % VIZ_PALETTES;
      }
    } else if (k == K_OK || k == K_PLAY) fe_aud_toggle_pause();
    crisp_due = 1;
    return 0;
  }
  if (k == K_BACK) return 0;
  if (k == K_OK || k == K_PLAY) fe_aud_toggle_pause();
  else if (k == K_LEFT || k == K_RIGHT) fe_aud_step(k == K_RIGHT ? 1 : -1);
  else if (k == K_DOWN) fe_aud_hud = 0;
  else if (k == K_UP && !fe_aud_hud) fe_aud_hud = 1; /* the texts back first, the options on the next UP */
  else if (k == K_UP) { fe_aud_panel = 1; fe_aud_prow = 0; }
  crisp_due = 1;
  return 0;
}

/* Settings > Sound > Enhanced sound = the luxsound stage of every player (luxaud, lxrx, vf-play,
 * luxhdmi), the "dsp" key of /etc/luxaud.conf (default on), written by sound.c with the tone it
 * then takes from the driver. The players see the file change within 0.5 s; a playing luxaud is
 * told at once. */
int sound_enhance_get(void) { return tone_enhance_get(); }

void sound_enhance_set(int on) {
  char cmd[16];
  if (sound_enhance_get() == on) return;
  tone_enhance_set(on);
  if (fe_aud_ctl_fd >= 0) {
    snprintf(cmd, sizeof(cmd), "dsp %d\n", on);
    ssize_t ign = write(fe_aud_ctl_fd, cmd, strlen(cmd));
    (void)ign;
  }
}

static void fe_aud_send_speed(void) {
  char cmd[24];
  if (fe_aud_ctl_fd < 0) return;
  snprintf(cmd, sizeof(cmd), "speed %d\n", fe_aud_speed);
  ssize_t ign = write(fe_aud_ctl_fd, cmd, strlen(cmd));
  (void)ign;
}

static void fe_aud_step(int dir) {
  int nxt = fe_find_next_audio(fe_aud_row >= 0 ? fe_aud_row : fe_row, dir);
  if (nxt < 0) return;
  fe_aud_skip_tries = 0;
  fe_open_audio(nxt, dir);
}

/* The picture's input for the coming frame: luxaud's bands, each measured against its own recent
 * maximum (quiet treble fills its columns like loud bass does), rising fast and falling slowly,
 * with peak marks that hang and then fall. */
static void fe_viz_update(void) {
  const struct luxaud_state *st =
      fe_aud_st && fe_aud_st != MAP_FAILED && fe_aud_st->magic == LUXAUD_MAGIC ? fe_aud_st : NULL;
  int raw[VIZ_BANDS], kick = 0, snare = 0, sum = 0;

  memset(raw, 0, sizeof(raw));
  if (st && !fe_aud_paused && !fe_aud_err) {
    for (int b = 0; b < VIZ_BANDS; b++) {
      if (st->fine_n == VIZ_BANDS) {
        raw[b] = st->fine[b];
      } else { /* an older luxaud: its 24 bands, stretched */
        int p = b * (LUXAUD_BANDS - 1) * 256 / (VIZ_BANDS - 1), i = p >> 8, f = p & 255;
        raw[b] = (st->bands[i] * (256 - f) + st->bands[i + 1 < LUXAUD_BANDS ? i + 1 : i] * f) >> 8;
      }
    }
    kick = st->kick;
    snare = st->snare;
  }
#ifdef LUXMENU_SIM
  if (!st && !fe_aud_paused && !fe_aud_err) { /* the simulation has no player: a made-up track */
    uint32_t ms = now_ms();
    int beat = (int)(ms % 500), off = (int)((ms + 250) % 500);
    kick = beat < 180 ? 255 - beat * 255 / 180 : 0;
    snare = off < 120 ? 255 - off * 255 / 120 : 0;
    for (int b = 0; b < VIZ_BANDS; b++) {
      int tri = abs((int)((ms / 3 + (uint32_t)b * 37) % 512) - 256);
      int v = 150 - b * 2 + tri / 4 + (b < 10 ? kick * (10 - b) / 22 : 0) + (b > 34 ? snare * 70 / 255 : 0);
      raw[b] = clamp(v, 8, 255);
    }
  }
#endif
  for (int b = 0; b < VIZ_BANDS; b++) {
    int r16 = raw[b] << 4, v, cur = fe_viz_cur[b];

    sum += raw[b];
    if (r16 > fe_viz_agc[b]) fe_viz_agc[b] = r16;
    else fe_viz_agc[b] -= (fe_viz_agc[b] >> 9) + 1; /* halves in about 6 s */
    if (fe_viz_agc[b] < 0) fe_viz_agc[b] = 0;
    v = r16 * 236 / (fe_viz_agc[b] > (72 << 4) ? fe_viz_agc[b] : 72 << 4); /* 0..236 */
    v <<= 4;
    cur = v > cur ? cur + ((v - cur) * 9 + 8) / 16 : cur - ((cur - v) * 3 + 8) / 16;
    fe_viz_cur[b] = cur = clamp(cur, 0, 255 << 4);
    if (cur >= fe_viz_peak[b]) {
      fe_viz_peak[b] = cur;
      fe_viz_hold[b] = 18;
    } else if (fe_viz_hold[b] > 0) {
      fe_viz_hold[b]--;
    } else {
      fe_viz_peak[b] -= 40;
      if (fe_viz_peak[b] < cur) fe_viz_peak[b] = cur;
    }
    fe_viz.band[b] = (uint8_t)(cur >> 4);
    fe_viz.peak[b] = (uint8_t)(fe_viz_peak[b] >> 4);
  }
  sum /= VIZ_BANDS;
  fe_viz_level += (sum * 2 > 255 ? 255 - fe_viz_level : sum * 2 - fe_viz_level) / 8;
  fe_viz_kick = kick > fe_viz_kick ? kick : (fe_viz_kick * 13) >> 4;
  fe_viz_snare = snare > fe_viz_snare ? snare : (fe_viz_snare * 12) >> 4;
  fe_viz.level = (uint8_t)clamp(fe_viz_level, 0, 255);
  fe_viz.kick = (uint8_t)fe_viz_kick;
  fe_viz.snare = (uint8_t)fe_viz_snare;
  fe_viz.palette = (uint8_t)(fe_aud_theme % VIZ_PALETTES);
}

/* The music player's picture owns the video plane while it is open (ui/frame.c asks). */
static int fe_viz_on(void) {
  return screen == S_MEDIA && fe_aud_open && !fe_aud_err && gfx_plane && !suspended;
}

static void fe_viz_frame(void) { viz_frame(&fe_viz, now_ms()); }

static int fe_job_tick(uint32_t t, int wait); /* the copy in the background, below */

/* Called from ui/tick.c: updates slideshow, async Quick Look thumbnail, prefetch, and the music player. */
static int fe_tick(uint32_t t, int wait) {
  if (screen != S_MEDIA || suspended) return wait;
  wait = fe_job_tick(t, wait);

  /* Reap background photo prefetch */
  if (fe_prefetch_pid > 0) fe_reap_child(&fe_prefetch_pid, 0);

  /* Async Quick Look thumbnail worker */
  if (fe_thumb_pid > 0) {
    int st = 0;
    pid_t r = waitpid(fe_thumb_pid, &st, WNOHANG);
    if (r == fe_thumb_pid || (r < 0 && errno == ECHILD)) {
      fe_thumb_pid = 0;
      if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && fe_thumb_want_row == fe_row) {
        if (fe_load_limg(fe_thumb_out, &fe_thumb, &fe_thumb_ow, &fe_thumb_oh,
                         fe_thumb_fmt, sizeof(fe_thumb_fmt)) == 0) {
          fe_thumb_ready_row = fe_row;
          fe_thumb_gen++;
          crisp_due = 1;
        }
      }
    } else if (wait > 50) {
      wait = 50;
    }
  } else if (!fe_photo_open && !fe_aud_open && !fe_text_open && !fe_act_open && fe_in) {
    fe_thumb_schedule(t);
    if (fe_thumb_want_row == fe_row && fe_thumb_ready_row != fe_row &&
        t - fe_thumb_hover_t < 180 && wait > 60)
      wait = 60;
  }

  /* Photo slideshow timer */
  if (slide_running && fe_photo_open && !qp_open && !source_drawer) {
    if (t - slide_tick >= 3500)
      next_photo(1);
    if (slide_running) {
      int rem = 3500 - (int)(t - slide_tick);
      if (rem < 50) rem = 50;
      if (rem < wait) wait = rem;
    }
  }

  /* Live 30 Hz Audio Equalizer physics & EOF / error auto-advance */
  if (fe_aud_open && !qp_open && !source_drawer) {
    if (fe_aud_pid > 0) {
      int st = 0;
      pid_t r = waitpid(fe_aud_pid, &st, WNOHANG);
      if (r == fe_aud_pid || (r < 0 && errno == ECHILD)) {
        fe_aud_pid = 0;
        uint32_t astate = (fe_aud_st && fe_aud_st != MAP_FAILED && fe_aud_st->magic == LUXAUD_MAGIC)
                              ? fe_aud_st->state : LUXAUD_ERR;
        if (astate == LUXAUD_EOF) {
          fe_aud_skip_tries = 0;
          if (fe_aud_repeat) fe_open_audio(fe_aud_row, 0);
          else {
            int nxt = fe_find_next_audio(fe_aud_row, 1);
            if (nxt >= 0 && nxt != fe_aud_row) fe_open_audio(nxt, 1);
            else { fe_aud_paused = 1; crisp_due = 1; }
          }
        } else if (!fe_aud_paused) {
          /* Auto-skip broken/corrupted audio track instead of kicking back to menu! */
          fe_aud_skip_tries++;
          int nxt = fe_find_next_audio(fe_aud_row, 1);
          if (nxt >= 0 && nxt != fe_aud_row && fe_aud_skip_tries < fe_count && fe_aud_skip_tries < 16) {
            say(I("fe.skipped_bad"), C_MUTE, 1800);
            fe_open_audio(nxt, 1);
          } else {
            fe_aud_err = 1;
            snprintf(fe_aud_err_msg, sizeof(fe_aud_err_msg), "%s", I("fe.err.audio"));
            crisp_due = 1;
          }
        }
      }
    }

    if (t != fe_aud_tick_t) { /* the picture's input, once per frame */
      fe_aud_tick_t = t;
      fe_viz_update();
    }
    { /* the texts are on the crisp layer and change rarely: redraw them only then */
      const struct luxaud_state *st =
          fe_aud_st && fe_aud_st != MAP_FAILED && fe_aud_st->magic == LUXAUD_MAGIC ? fe_aud_st : NULL;
      uint32_t pos = st ? st->pos_ms : 0, dur = st ? st->dur_ms : 0;
      uint32_t key = pos / 1000u * 2654435761u ^ (dur ? (uint32_t)((uint64_t)960 * (pos > dur ? dur : pos) / dur) << 12 : 0) ^
                     (uint32_t)(fe_aud_paused | fe_aud_err << 1 | fe_aud_hud << 2 | fe_aud_panel << 3 | fe_aud_prow << 4 |
                                fe_aud_theme << 5 | fe_aud_row << 8) ^
                     (st ? (uint32_t)(unsigned char)st->title[0] * 131u + (uint32_t)(unsigned char)st->codec[0] * 7u + dur : 0);
      if (key != fe_hud_key) {
        fe_hud_key = key;
        crisp_due = 1;
      }
    }
    if (wait > 16) wait = 16;
  }

  return wait;
}

/* ---------------------------------------------------------------- Video & Text Viewers */

static void fe_play_video(int row) {
  if (row < 0 || row >= fe_count) return;
  fe_reap_child(&fe_thumb_pid, 1);
  fe_reap_child(&fe_prefetch_pid, 1);
  const struct fe_entry *e = &fe_entries[row];
  const struct fe_place *pl = &fe_places[fe_place];
  char path[PATH_MAX];
  if (pl->kind == FE_MTP && e->size > 0) {
    /* Stream straight over USB MTP via GetPartialObject — ~0.2 s startup, 0 disk space! */
    snprintf(path, sizeof(path), "mtp://%s/%s/%lld", pl->mtp_dev, e->mtp_handle, e->size);
  } else if (fe_entry_local_path(e, path, sizeof(path), 1, 0) < 0) {
    say(I("fe.err.fetch"), C_WARN, 3000);
    return;
  }
  struct app a;
  memset(&a, 0, sizeof(a));
  snprintf(a.name, sizeof(a.name), "%s", e->name);
  snprintf(a.exec, sizeof(a.exec), "/usr/local/bin/luxplay");
  a.media_arg = path;
  a.remote = 1;
  run_app(&a);
}

static void fe_open_text(int row) {
  if (row < 0 || row >= fe_count) return;
  const struct fe_entry *e = &fe_entries[row];
  char path[PATH_MAX];
  if (fe_entry_local_path(e, path, sizeof(path), 0, 0) < 0) {
    say(I("fe.err.fetch"), C_WARN, 3000);
    return;
  }
  int fd = open(sys_path(path), O_RDONLY | O_CLOEXEC);
  if (fd < 0) { say(I("fe.err.read"), C_WARN, 2500); return; }
  free(fe_text_buf);
  fe_text_buf = malloc(FE_TEXT_MAX + 1);
  if (!fe_text_buf) { close(fd); return; }
  ssize_t n = read(fd, fe_text_buf, FE_TEXT_MAX);
  close(fd);
  if (n < 0) n = 0;
  fe_text_buf[n] = 0;

  for (ssize_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)fe_text_buf[i];
    if (c == '\r') fe_text_buf[i] = ' ';
    else if (c == '\t') fe_text_buf[i] = ' ';
    else if (c < 0x20 && c != '\n') fe_text_buf[i] = ' ';
  }

  fe_text_nlines = 0;
  char *p = fe_text_buf;
  while (p && fe_text_nlines < FE_TEXT_LINES) {
    fe_text_lines[fe_text_nlines++] = p;
    char *nl = strchr(p, '\n');
    if (!nl) break;
    *nl = 0;
    p = nl + 1;
  }
  fe_text_top = 0;
  fe_text_open = 1;
  fe_text_hud = 1;
  snprintf(fe_text_title, sizeof(fe_text_title), "%s", e->name);
  crisp_due = 1;
}

/* ---------------------------------------------------------------- The copy in the background
 *
 * Copies and moves are done by luxcopy (luxmips/src/luxcopy), one at a time, as a process of its
 * own: the menu stays alive, shows the progress from luxcopy's state file under the list, and can
 * pause or cancel it from the action sheet. It goes on when the user leaves Files, and a menu that
 * was restarted finds it again by the state file. Without the program (the simulation, an older
 * system) the copies below still run in place, as they always did. */
static pid_t fe_job_pid;
static int fe_job_child;                 /* 1: ours to wait for; 0: found running, watched by pid */
static struct luxcopy_state *fe_job_st;
static char fe_job_dir[PATH_MAX];        /* where it writes: that listing is read again at the end */
static int fe_job_move, fe_job_looked;
static uint32_t fe_job_draw_t;

static const char *fe_job_bin(void) {
#ifdef LUXMENU_SIM
  const char *b = getenv("LUXMENU_LUXCOPY");
  return b ? b : "";
#else
  return "/usr/local/bin/luxcopy";
#endif
}

static int fe_job_active(void) { return fe_job_pid > 0; }

static void fe_job_map(int create) {
  int fd = open(sys_path(LUXCOPY_STATE_PATH), create ? O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC : O_RDONLY | O_CLOEXEC, 0644);
  if (fe_job_st && fe_job_st != MAP_FAILED) munmap(fe_job_st, sizeof(*fe_job_st));
  fe_job_st = NULL;
  if (fd < 0) return;
  if (!create || !ftruncate(fd, sizeof(*fe_job_st))) {
    struct stat s;
    if (!fstat(fd, &s) && (size_t)s.st_size >= sizeof(*fe_job_st)) {
      void *p = mmap(NULL, sizeof(*fe_job_st), PROT_READ, MAP_SHARED, fd, 0);
      if (p != MAP_FAILED) fe_job_st = p;
    }
  }
  close(fd);
}

/* A copy an earlier menu started and that is still running. */
static void fe_job_adopt(void) {
  fe_job_looked = 1;
  if (fe_job_pid > 0) return;
  fe_job_map(0);
  if (fe_job_st && fe_job_st->magic == LUXCOPY_MAGIC && fe_job_st->pid > 1 &&
      (fe_job_st->state == LUXCOPY_RUN || fe_job_st->state == LUXCOPY_PAUSED) &&
      !kill((pid_t)fe_job_st->pid, 0)) {
    fe_job_pid = (pid_t)fe_job_st->pid;
    fe_job_child = 0;
    fe_job_move = 0;
    fe_job_dir[0] = 0;
  } else if (fe_job_st) {
    munmap(fe_job_st, sizeof(*fe_job_st));
    fe_job_st = NULL;
  }
}

/* 0 = started; -1 = one is running (said so); -2 = no luxcopy here: the caller copies in place. */
static int fe_job_start(const char *const *args, const char *dest_dir, int move) {
  const char *bin = fe_job_bin();
  char *argv[12];
  int n = 0;

  if (!fe_job_looked) fe_job_adopt();
  if (fe_job_pid > 0) {
    say(I("fe.job.busy"), C_WARN, 3000);
    return -1;
  }
  if (!bin[0] || access(bin, X_OK)) return -2;
  argv[n++] = (char *)bin;
  argv[n++] = (char *)"--state";
  argv[n++] = strdup(sys_path(LUXCOPY_STATE_PATH));
  for (; *args && n < 11; args++) argv[n++] = strdup(*args);
  argv[n] = NULL;
  fe_job_map(1);
  pid_t pid = fork();
  if (pid == 0) {
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    execv(bin, argv);
    _exit(127);
  }
  for (int i = 2; i < n; i++) free(argv[i]);
  if (pid < 0) return -2;
  fe_job_pid = pid;
  fe_job_child = 1;
  fe_job_move = move;
  snprintf(fe_job_dir, sizeof(fe_job_dir), "%s", dest_dir);
  fe_job_draw_t = 0;
  crisp_due = 1;
  return 0;
}

static void fe_load_dir(void);

/* From the tick: the end of the copy, and a redraw of its progress four times a second. */
static int fe_job_tick(uint32_t t, int wait) {
  if (!fe_job_looked) fe_job_adopt();
  if (fe_job_pid <= 0) return wait;
  int ended = 0, code = 1, stt = 0;
  if (fe_job_child) {
    pid_t r = waitpid(fe_job_pid, &stt, WNOHANG);
    if (r == fe_job_pid) { ended = 1; code = WIFEXITED(stt) ? WEXITSTATUS(stt) : 1; }
    else if (r < 0 && errno == ECHILD) ended = 2;
  } else if (kill(fe_job_pid, 0) < 0) {
    ended = 2;
  }
  if (ended == 2)   /* not ours to wait for: its state file says how it ended */
    code = fe_job_st && fe_job_st->state == LUXCOPY_DONE ? 0 : fe_job_st && fe_job_st->state == LUXCOPY_CANCELLED ? 2 : 1;
  if (!ended) {
    if (t - fe_job_draw_t >= 250) {
      fe_job_draw_t = t;
      crisp_due = 1;
    }
    return wait > 250 ? 250 : wait;
  }
  fe_job_pid = 0;
  if (code == 0) {
    say(I(fe_job_move ? "fe.pasted" : "fe.copied"), C_OK, 2500);
    if (fe_job_move) fe_clip.active = 0;
    if (strstr(fe_job_dir, "/roms")) rescan_games();
  } else if (code == 2) {
    say(I("fe.job.cancelled"), C_MUTE, 2500);
  } else {
    say(I("fe.err.copy"), C_WARN, 3500);
  }
  if (fe_job_st) { munmap(fe_job_st, sizeof(*fe_job_st)); fe_job_st = NULL; }
  if (fe_nplaces > 0 && fe_places[fe_place].kind != FE_MTP && !fe_photo_open && !fe_aud_open && !fe_text_open &&
      (fe_job_move || !strcmp(fe_cur_path, fe_job_dir))) {
    char keep[192] = "";
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count) snprintf(keep, sizeof(keep), "%s", fe_entries[fe_row].name);
    fe_load_dir();
    for (int i = 0; keep[0] && i < fe_count; i++)
      if (!strcmp(fe_entries[i].name, keep)) { fe_row = i; break; }
  }
  crisp_due = 1;
  return wait;
}

/* Under the list: the file, how far it is, how fast, how long still; a line that fills. */
static void fe_draw_job(void) {
  const struct luxcopy_state *s = fe_job_st;
  char name[192], fit[192], info[160];

  if (fe_job_pid <= 0 || !s || s->magic != LUXCOPY_MAGIC) return;
  uint64_t total = s->total, done = s->done > s->total ? s->total : s->done;
  unsigned pct = total ? (unsigned)(done * 100 / total) : 0;
  if (s->state == LUXCOPY_PAUSED) {
    snprintf(info, sizeof(info), "%s  ·  %u %%", I("fe.job.paused"), pct);
  } else if (s->bps > 0 && total > done) {
    char sp[24];
    uint64_t left = (total - done) / s->bps;
    fmt_size((long long)s->bps, sp, sizeof(sp));
    snprintf(info, sizeof(info), "%u %%  ·  %s/s  ·  %u:%02u", pct, sp, (unsigned)(left / 60), (unsigned)(left % 60));
  } else {
    snprintf(info, sizeof(info), "%u %%", pct);
  }
  int w = g_text(FN_S22, 800, 632, info, s->state == LUXCOPY_PAUSED ? C_LUX : C_DIM, 255, T_RIGHT | T_TNUM);
  if (s->files_total > 1)
    snprintf(name, sizeof(name), "%u/%u  %s", s->files_done + 1 > s->files_total ? s->files_total : s->files_done + 1,
             s->files_total, s->name);
  else
    snprintf(name, sizeof(name), "%s", s->name);
  t_fit(FN_S22, name, 0, clamp(800 - 352 - w - 20, 60, 448), fit, sizeof(fit));
  g_text(FN_S22, 352, 632, fit, C_INK, 255, 0);
  g_line2(F(352), 646 * 16, F(800), 646 * 16, F(3), C_LINE, 255, 1);
  if (total > 0) {
    int x = 352 + (int)((uint64_t)(800 - 352) * done / total);
    if (x > 354) g_line2(F(352), 646 * 16, x * 16, 646 * 16, F(3), s->state == LUXCOPY_PAUSED ? C_LUX : C_MEDIA, 255, 1);
  }
}

/* ---------------------------------------------------------------- File Operations */

static int fe_copy_file(const char *src, const char *dst) {
  int in = open(sys_path(src), O_RDONLY | O_CLOEXEC);
  if (in < 0) return -1;
  char tmp[PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s.part", dst);
  int out = open(sys_path(tmp), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (out < 0) { close(in); return -1; }
  char buf[32768];
  ssize_t n;
  int ok = 1;
  while ((n = read(in, buf, sizeof(buf))) > 0) {
    ssize_t w = 0;
    while (w < n) {
      ssize_t r = write(out, buf + w, (size_t)(n - w));
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) { ok = 0; break; }
      w += r;
    }
    if (!ok) break;
  }
  if (n < 0) ok = 0;
  close(in);
  if (close(out) < 0) ok = 0;
  if (!ok) { unlink(sys_path(tmp)); return -1; }
  if (rename(sys_path(tmp), sys_path(dst)) < 0) { unlink(sys_path(tmp)); return -1; }
  return 0;
}

static int fe_copy_tree(const char *src, const char *dst, int depth) {
  if (depth > 10) return -1;
  struct stat st;
  if (stat(sys_path(src), &st) < 0) return -1;
  if (!S_ISDIR(st.st_mode))
    return fe_copy_file(src, dst);
  mkdir(sys_path(dst), 0755);
  DIR *d = opendir(sys_path(src));
  if (!d) return -1;
  struct dirent *de;
  int rc = 0;
  while ((de = readdir(d))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    char s2[PATH_MAX], d2[PATH_MAX];
    snprintf(s2, sizeof(s2), "%s/%s", src, de->d_name);
    snprintf(d2, sizeof(d2), "%s/%s", dst, de->d_name);
    if (fe_copy_tree(s2, d2, depth + 1) < 0) rc = -1;
  }
  closedir(d);
  return rc;
}

static int fe_rm_tree(const char *path, int depth) {
  if (depth > 10 || !path[0] || !strcmp(path, "/")) return -1;
  struct stat st;
  if (lstat(sys_path(path), &st) < 0) return -1;
  if (!S_ISDIR(st.st_mode))
    return unlink(sys_path(path));
  DIR *d = opendir(sys_path(path));
  if (!d) return -1;
  struct dirent *de;
  while ((de = readdir(d))) {
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    char sub[PATH_MAX];
    snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
    fe_rm_tree(sub, depth + 1);
  }
  closedir(d);
  return rmdir(sys_path(path));
}

static void fe_do_copy(int row, const char *dest_dir) {
  if (row < 0 || row >= fe_count) return;
  const struct fe_entry *e = &fe_entries[row];
  if (e->type == FT_DIR || e->type == FT_UP) return;
  char src[PATH_MAX], dst[PATH_MAX];
  mkdir(sys_path(dest_dir), 0755);
  snprintf(dst, sizeof(dst), "%s/%s", dest_dir, e->name);
  { /* in the background, a phone's file straight into place (not through a cache on the stick) */
    const struct fe_place *pl = &fe_places[fe_place];
    char rdst[PATH_MAX], rsrc[PATH_MAX], sz[32];
    int r;
    snprintf(rdst, sizeof(rdst), "%s", sys_path(dst));
    if (pl->kind == FE_MTP) {
      snprintf(sz, sizeof(sz), "%lld", e->size);
      const char *args[] = {"--mtp", pl->mtp_dev, e->mtp_handle, sz, rdst, NULL};
      r = e->size > 0 ? fe_job_start(args, dest_dir, 0) : -2;
    } else {
      if (!strcmp(fe_cur_path, "/")) snprintf(src, sizeof(src), "/%s", e->name);
      else snprintf(src, sizeof(src), "%s/%s", fe_cur_path, e->name);
      if (!strcmp(src, dst)) { say(I("fe.copied"), C_OK, 2000); return; }
      snprintf(rsrc, sizeof(rsrc), "%s", sys_path(src));
      const char *args[] = {rsrc, rdst, NULL};
      r = fe_job_start(args, dest_dir, 0);
    }
    if (r != -2) return;
  }
  if (fe_entry_local_path(e, src, sizeof(src), 1, 0) < 0) {
    say(I("fe.err.fetch"), C_WARN, 3000);
    return;
  }
  if (!strcmp(src, dst)) { say(I("fe.copied"), C_OK, 2000); return; }
  say(I("fe.copying"), C_MEDIA, 60000);
  ui_frame();
  if (fe_copy_file(src, dst) == 0) {
    say(I("fe.copied"), C_OK, 2500);
    if (strstr(dest_dir, "/roms")) rescan_games();
  } else {
    say(I("fe.err.copy"), C_WARN, 3000);
  }
}

static void fe_clip_set(int row, int mode) {
  if (row < 0 || row >= fe_count || fe_nplaces <= 0) return;
  const struct fe_entry *e = &fe_entries[row];
  const struct fe_place *pl = &fe_places[fe_place];
  if (e->type == FT_UP) return;
  if (mode == 2 && !fe_cur_writable()) return;
  memset(&fe_clip, 0, sizeof(fe_clip));
  fe_clip.active = mode;
  fe_clip.src_kind = pl->kind;
  fe_clip.is_dir = (e->type == FT_DIR);
  snprintf(fe_clip.name, sizeof(fe_clip.name), "%s", e->name);
  if (pl->kind == FE_MTP) {
    if (e->type == FT_DIR) { fe_clip.active = 0; return; }
    snprintf(fe_clip.mtp_dev, sizeof(fe_clip.mtp_dev), "%s", pl->mtp_dev);
    snprintf(fe_clip.mtp_handle, sizeof(fe_clip.mtp_handle), "%s", e->mtp_handle);
    fe_clip.size = e->size;
  } else {
    if (!strcmp(fe_cur_path, "/"))
      snprintf(fe_clip.src_path, sizeof(fe_clip.src_path), "/%s", e->name);
    else
      snprintf(fe_clip.src_path, sizeof(fe_clip.src_path), "%s/%s", fe_cur_path, e->name);
  }
  say(mode == 2 ? I("fe.cut_ready") : I("fe.copy_ready"), C_LUX, 2000);
}

static void fe_clip_paste(void) {
  if (!fe_clip.active || !fe_cur_writable()) return;
  char dst[PATH_MAX];
  snprintf(dst, sizeof(dst), "%s/%s", fe_cur_path, fe_clip.name);
  if (fe_clip.src_kind != FE_MTP && !strcmp(fe_clip.src_path, dst)) {
    say(I("fe.pasted"), C_OK, 1800);
    return;
  }
  { /* in the background */
    char rdst[PATH_MAX], rsrc[PATH_MAX], sz[32];
    int r;
    snprintf(rdst, sizeof(rdst), "%s", sys_path(dst));
    if (fe_clip.src_kind == FE_MTP) {
      snprintf(sz, sizeof(sz), "%lld", fe_clip.size);
      const char *args[] = {"--mtp", fe_clip.mtp_dev, fe_clip.mtp_handle, sz, rdst, NULL};
      r = fe_clip.size > 0 ? fe_job_start(args, fe_cur_path, 0) : -2;
    } else {
      snprintf(rsrc, sizeof(rsrc), "%s", sys_path(fe_clip.src_path));
      const char *args_copy[] = {rsrc, rdst, NULL}, *args_move[] = {"--move", rsrc, rdst, NULL};
      r = fe_job_start(fe_clip.active == 2 ? args_move : args_copy, fe_cur_path, fe_clip.active == 2);
    }
    if (r != -2) return;
  }
  say(I("fe.copying"), C_MEDIA, 60000);
  ui_frame();
  int ok = 0;
  if (fe_clip.src_kind == FE_MTP) {
#ifndef LUXMENU_SIM
    pid_t pid = fork();
    if (pid == 0) {
      int dn = open("/dev/null", O_RDWR);
      if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
      execl("/usr/local/bin/luxmtp", "luxmtp", "get", fe_clip.mtp_dev, fe_clip.mtp_handle, dst, (char *)NULL);
      _exit(127);
    }
    int st = 0;
    if (pid > 0) {
      while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
      ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    }
#endif
  } else if (fe_clip.active == 2) {
    /* Try atomic rename first, fall back to copy + delete across filesystems */
    if (rename(sys_path(fe_clip.src_path), sys_path(dst)) == 0) {
      ok = 1;
    } else if (fe_copy_tree(fe_clip.src_path, dst, 0) == 0) {
      fe_rm_tree(fe_clip.src_path, 0);
      ok = 1;
    }
    if (ok) fe_clip.active = 0;
  } else {
    ok = fe_copy_tree(fe_clip.src_path, dst, 0) == 0;
  }
  if (ok) {
    say(I("fe.pasted"), C_OK, 2200);
    if (strstr(fe_cur_path, "/roms")) rescan_games();
    fe_load_dir();
  } else {
    say(I("fe.err.copy"), C_WARN, 3000);
  }
}

static int fe_do_mkdir(const char *name) {
  if (!name || !name[0] || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..") || !fe_cur_writable())
    return 0;
  char dst[PATH_MAX];
  snprintf(dst, sizeof(dst), "%s/%s", fe_cur_path, name);
  if (mkdir(sys_path(dst), 0755) == 0) {
    fe_load_dir();
    fe_apply_view(name);
    say(I("fe.created"), C_OK, 2000);
    return 1;
  }
  return 0;
}

static int fe_do_rename(const char *new_name) {
  if (!new_name || !new_name[0] || strchr(new_name, '/') || !strcmp(new_name, ".") ||
      !strcmp(new_name, "..") || !fe_cur_writable() || fe_row < 0 || fe_row >= fe_count)
    return 0;
  const struct fe_entry *e = &fe_entries[fe_row];
  if (e->type == FT_UP) return 0;
  char src[PATH_MAX], dst[PATH_MAX];
  snprintf(src, sizeof(src), "%s/%s", fe_cur_path, e->name);
  snprintf(dst, sizeof(dst), "%s/%s", fe_cur_path, new_name);
  if (rename(sys_path(src), sys_path(dst)) == 0) {
    fe_load_dir();
    fe_apply_view(new_name);
    say(I("fe.renamed"), C_OK, 2000);
    return 1;
  }
  return 0;
}

static void fe_do_delete(int row) {
  if (row < 0 || row >= fe_count || !fe_cur_writable()) return;
  const struct fe_entry *e = &fe_entries[row];
  if (e->type == FT_UP) return;
  char full[PATH_MAX];
  snprintf(full, sizeof(full), "%s/%s", fe_cur_path, e->name);
  if (fe_rm_tree(full, 0) == 0) {
    say(I("fe.deleted"), C_OK, 2000);
    fe_load_dir();
  } else {
    say(I("fe.err.delete"), C_WARN, 2500);
  }
}

static void fe_do_eject(void) {
  if (fe_nplaces <= 0 || fe_places[fe_place].kind != FE_USB) return;
  if (fe_job_active()) { /* it may be writing to this drive */
    say(I("fe.job.busy"), C_WARN, 3000);
    return;
  }
#ifndef LUXMENU_SIM
  char cmd[320];
  snprintf(cmd, sizeof(cmd), "/usr/local/sbin/lux-usb-mount eject '%s' 2>/dev/null",
           fe_places[fe_place].path);
  int r = system(cmd);
  if (r == 0) {
    say(I("fe.ejected"), C_OK, 2500);
    fe_place = 0;
    fe_in = 0;
    fe_scan_places(1);
    fe_select_place(0);
  } else {
    say(I("fe.err.eject"), C_WARN, 3000);
  }
#endif
}

/* ---------------------------------------------------------------- Action Sheet */

static const char *fe_sort_name(void) {
  switch (fe_sort) {
  case FSORT_DATE: return I("fe.sort.date");
  case FSORT_SIZE: return I("fe.sort.size");
  case FSORT_TYPE: return I("fe.sort.type");
  default:         return I("fe.sort.name");
  }
}

static const char *fe_filter_name(void) {
  switch (fe_filter) {
  case FFILT_PHOTO: return I("fe.filt.photo");
  case FFILT_VIDEO: return I("fe.filt.video");
  case FFILT_AUDIO: return I("fe.filt.audio");
  case FFILT_TEXT:  return I("fe.filt.text");
  default:          return I("fe.filt.all");
  }
}

static void fe_open_actions(void) {
  if (fe_nplaces <= 0) return;
  const struct fe_place *pl = &fe_places[fe_place];
  int wr = fe_cur_writable();
  fe_act_n = 0;
  fe_act_row = 0;
  fe_del_confirm = 0;
  if (fe_job_active()) {
    fe_act_ids[fe_act_n++] = FA_JOB_PAUSE;
    fe_act_ids[fe_act_n++] = FA_JOB_CANCEL;
  }

  if (fe_in && fe_count > 0 && fe_row >= 0 && fe_row < fe_count) {
    const struct fe_entry *e = &fe_entries[fe_row];
    if (e->type == FT_DIR || e->type == FT_UP ||
        (e->type == FT_PHOTO && fe_photo_viewable(e->name)) ||
        (e->type == FT_VIDEO && fe_video_playable(e->name)) ||
        (e->type == FT_AUDIO && fe_audio_playable(e->name)) ||
        e->type == FT_TEXT)
      fe_act_ids[fe_act_n++] = FA_OPEN;
    if (e->type != FT_UP && !(pl->kind == FE_MTP && e->type == FT_DIR))
      fe_act_ids[fe_act_n++] = FA_COPY;
    if (e->type != FT_UP && wr)
      fe_act_ids[fe_act_n++] = FA_CUT;
    if (fe_clip.active && wr)
      fe_act_ids[fe_act_n++] = FA_PASTE;
    if (e->type != FT_DIR && e->type != FT_UP) {
      if (strcmp(fe_cur_path, "/root/media"))
        fe_act_ids[fe_act_n++] = FA_COPY_MEDIA;
      if (e->type == FT_ROM && fe_rom_subdir(e->name))
        fe_act_ids[fe_act_n++] = FA_COPY_ROM;
    }
    if (e->type != FT_UP && wr)
      fe_act_ids[fe_act_n++] = FA_RENAME;
    if (e->type != FT_UP && wr)
      fe_act_ids[fe_act_n++] = FA_DELETE;
  } else if (fe_clip.active && wr) {
    fe_act_ids[fe_act_n++] = FA_PASTE;
  }

  if (wr) fe_act_ids[fe_act_n++] = FA_MKDIR;
  if (fe_count > 0) fe_act_ids[fe_act_n++] = FA_FIND;
  fe_act_ids[fe_act_n++] = FA_SORT;
  fe_act_ids[fe_act_n++] = FA_FILTER;
  fe_act_ids[fe_act_n++] = FA_HIDDEN;
  if (pl->kind == FE_USB) fe_act_ids[fe_act_n++] = FA_EJECT;
  fe_act_ids[fe_act_n++] = FA_REFRESH;
  fe_act_open = fe_act_n > 0;
}

static void fe_act_label(int id, char *out, size_t cap) {
  switch (id) {
  case FA_OPEN:       snprintf(out, cap, "%s", I("hint.open")); break;
  case FA_COPY:       snprintf(out, cap, "%s", I("fe.act.copy")); break;
  case FA_CUT:        snprintf(out, cap, "%s", I("fe.act.cut")); break;
  case FA_PASTE:      snprintf(out, cap, "%s", I("fe.act.paste")); break;
  case FA_COPY_MEDIA: snprintf(out, cap, "%s", I("fe.act.copy_media")); break;
  case FA_COPY_ROM:   snprintf(out, cap, "%s", I("fe.act.copy_roms")); break;
  case FA_MKDIR:      snprintf(out, cap, "%s", I("fe.act.mkdir")); break;
  case FA_RENAME:     snprintf(out, cap, "%s", I("fe.act.rename")); break;
  case FA_FIND:       snprintf(out, cap, "%s", I("hint.find")); break;
  case FA_SORT:       snprintf(out, cap, "%s: %s", I("fe.act.sort"), fe_sort_name()); break;
  case FA_FILTER:     snprintf(out, cap, "%s: %s", I("fe.act.filter"), fe_filter_name()); break;
  case FA_HIDDEN:     snprintf(out, cap, "%s: %s", I("fe.act.hidden"),
                               fe_show_hidden ? I("fe.on") : I("fe.off")); break;
  case FA_DELETE:     snprintf(out, cap, "%s", fe_del_confirm ? I("fe.act.delete_confirm") : I("lua.btn.delete")); break;
  case FA_EJECT:      snprintf(out, cap, "%s", I("fe.act.eject")); break;
  case FA_JOB_PAUSE:  snprintf(out, cap, "%s", fe_job_st && fe_job_st->state == LUXCOPY_PAUSED
                                               ? I("fe.act.job_resume") : I("fe.act.job_pause")); break;
  case FA_JOB_CANCEL: snprintf(out, cap, "%s", I("fe.act.job_cancel")); break;
  default:            snprintf(out, cap, "%s", I("fe.act.refresh")); break;
  }
}

static void fe_open_current(int row) {
  if (row < 0 || row >= fe_count) return;
  const struct fe_entry *e = &fe_entries[row];
  if (e->type == FT_DIR || e->type == FT_UP)
    fe_enter_dir(row);
  else if (e->type == FT_PHOTO && fe_photo_viewable(e->name))
    fe_open_photo(row);
  else if (e->type == FT_AUDIO && fe_audio_playable(e->name))
    fe_open_audio(row, 0);
  else if (e->type == FT_VIDEO && fe_video_playable(e->name))
    fe_play_video(row);
  else if (e->type == FT_TEXT)
    fe_open_text(row);
  else if (e->type == FT_ROM)
    fe_open_actions();
  else
    say(e->type == FT_VIDEO ? I("media.say.format") : I("media.say.no_play"),
        C_MUTE, 2500);
}

static void fe_run_action(void) {
  if (!fe_act_open || fe_act_row < 0 || fe_act_row >= fe_act_n) return;
  int id = fe_act_ids[fe_act_row];
  if (id == FA_DELETE && !fe_del_confirm) { fe_del_confirm = 1; return; }
  /* In-place toggles keep the action sheet open for rapid tweaking */
  if (id == FA_SORT) {
    char keep[192] = "";
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count)
      snprintf(keep, sizeof(keep), "%s", fe_entries[fe_row].name);
    fe_sort = (fe_sort + 1) % FSORT_COUNT;
    fe_apply_view(keep);
    return;
  }
  if (id == FA_FILTER) {
    fe_filter = (fe_filter + 1) % FFILT_COUNT;
    fe_apply_view(NULL);
    return;
  }
  if (id == FA_HIDDEN) {
    char keep[192] = "";
    if (fe_count > 0 && fe_row >= 0 && fe_row < fe_count)
      snprintf(keep, sizeof(keep), "%s", fe_entries[fe_row].name);
    fe_show_hidden = !fe_show_hidden;
    fe_apply_view(keep);
    return;
  }

  fe_act_open = 0;
  fe_del_confirm = 0;

  if (id == FA_JOB_PAUSE) {
    if (fe_job_active()) kill(fe_job_pid, SIGUSR1);
    crisp_due = 1;
  } else if (id == FA_JOB_CANCEL) {
    if (fe_job_active()) kill(fe_job_pid, SIGTERM); /* luxcopy ends cleanly and removes the partial file */
  } else if (id == FA_OPEN && fe_count > 0) {
    fe_open_current(fe_row);
  } else if (id == FA_COPY) {
    fe_clip_set(fe_row, 1);
  } else if (id == FA_CUT) {
    fe_clip_set(fe_row, 2);
  } else if (id == FA_PASTE) {
    fe_clip_paste();
  } else if (id == FA_COPY_MEDIA) {
    fe_do_copy(fe_row, "/root/media");
  } else if (id == FA_COPY_ROM && fe_count > 0) {
    const char *sub = fe_rom_subdir(fe_entries[fe_row].name);
    if (sub) {
      char dir[128];
      snprintf(dir, sizeof(dir), "/root/roms/%s", sub);
      mkdir(sys_path("/root/roms"), 0755);
      fe_do_copy(fe_row, dir);
    }
  } else if (id == FA_MKDIR) {
    editing = EDIT_MKDIR;
    find_error[0] = 0;
    kb_open(&editor, 64, 0, !strcmp(opt_lang, "ru") || !strcmp(opt_lang, "uk"));
  } else if (id == FA_RENAME && fe_count > 0 && fe_row >= 0 && fe_row < fe_count) {
    editing = EDIT_RENAME;
    find_error[0] = 0;
    kb_open(&editor, 128, 0, !strcmp(opt_lang, "ru") || !strcmp(opt_lang, "uk"));
    snprintf(editor.value, sizeof(editor.value), "%s", fe_entries[fe_row].name);
    editor.cursor = (unsigned)strlen(editor.value);
  } else if (id == FA_FIND) {
    editing = EDIT_FIND;
    find_error[0] = 0;
    kb_open(&editor, 128, 0, !strcmp(opt_lang, "ru") || !strcmp(opt_lang, "uk"));
  } else if (id == FA_DELETE) {
    fe_do_delete(fe_row);
  } else if (id == FA_EJECT) {
    fe_do_eject();
  } else if (id == FA_REFRESH) {
    say(I("fe.scanning"), C_MEDIA, 1500);
    fe_scan_places(1);
    fe_select_place(fe_place);
  }
}

/* ---------------------------------------------------------------- Drawing: Photo Viewer */

static void media_photo(void) {
  g_rect(0, 0, SW, SH, 0, 255);
  fe_photo_view_sync();
  if (photo.pixels) {
    int full = !fe_photo_hud || fe_photo_moving || fe_photo_zoom > 256; /* enlarged: the whole screen */
    g_photo_zoom(photo.pixels, (int)photo.width, (int)photo.height, 0, 0, SW, full ? SH : SH - 70,
                 fe_photo_zoom, fe_photo_cx, fe_photo_cy, photo_generation);
  } else {
    /* Graceful in-viewer card for broken/unsupported files (never kicks back to menu) */
    g_rrect(320, 220, 960, 440, 12, F(1.5), C_LINE, 255);
    g_text(FN_T36B, 640, 310, I("fe.err.view_title"), C_INK, 255, T_MID);
    char fit[160];
    t_fit(FN_L24, fe_photo_name, 0, 560, fit, sizeof(fit));
    g_text(FN_L24, 640, 360, fit, C_DIM, 255, T_MID);
    t_fit(FN_S22, fe_photo_err[0] ? fe_photo_err : I("media.err_photo"), 0, 560, fit, sizeof(fit));
    g_text(FN_S22, 640, 404, fit, C_MUTE, 255, T_MID);
  }

  if (fe_photo_moving) {
    const char *mv[] = {"DPAD", I("fe.photo.move"), "OK", I("hint.confirm")};
    g_rect(0, SH - 70, SW, SH, 0x05070B, 160);
    hints(mv, 2);
    return;
  }
  if (!fe_photo_hud) return;
  if (fe_photo_zoom > 256) /* the enlarged picture fills the screen: a veil under the key line */
    g_rect(0, SH - 70, SW, SH, 0x05070B, 175);

  /* Top sleek translucent caption bar: filename on left, resolution/format on right (zero overlap with bottom hints!) */
  g_rect(0, 0, SW, 54, 0x05070B, 175);
  char fit[180], meta[96] = "";
  if (fe_photo_orig_w && fe_photo_orig_h && fe_photo_fmt[0])
    snprintf(meta, sizeof(meta), "%u × %u · %s", fe_photo_orig_w, fe_photo_orig_h, fe_photo_fmt);
  else if (fe_photo_fmt[0])
    snprintf(meta, sizeof(meta), "%s", fe_photo_fmt);
  int mw = meta[0] ? g_text(FN_S22, 1236, 35, meta, C_DIM, 255, T_RIGHT | T_TNUM) : 0;
  t_fit(FN_L24, fe_photo_name, 0, 1236 - 44 - mw - 24, fit, sizeof(fit));
  g_text(FN_L24, 44, 36, fit, C_INK, 255, 0);

  if (fe_photo_panel && photo.pixels) { /* the options, over the picture */
    const int x0 = 250, x1 = 1030, y0 = 400, y1 = 612, lx = 330, rx = 950;
    const char *names[4] = {I("fe.photo.zoom"), I("fe.photo.move"), I("fe.hint.rotate"), I("hint.slideshow")};
    char vals[4][40];
    snprintf(vals[0], sizeof(vals[0]), "\xE2\x80\xB9   %d.%d\xC3\x97   \xE2\x80\xBA", fe_photo_zoom / 256,
             fe_photo_zoom % 256 * 10 / 256);
    snprintf(vals[1], sizeof(vals[1]), "OK");
    snprintf(vals[2], sizeof(vals[2]), "OK");
    snprintf(vals[3], sizeof(vals[3]), "%s", slide_running ? I("common.on") : I("common.off"));
    g_rrect(x0, y0, x1, y1, 18, 0, 0x06070A, 214);
    g_rrect(x0, y0, x1, y1, 18, F(1.5), mix(C_LINE, C_DIM, 77), 255);
    for (int i = 0; i < 4; i++) {
      int y = y0 + 52 + i * 46;
      uint32_t on = i == fe_photo_prow ? C_INK : mix(C_INK, 0x000000, 110);
      if (i == fe_photo_prow) g_disc((x0 + 28) * 16, (y - 8) * 16, F(4), C_LUX, 255);
      g_text(FN_L24, lx, y, names[i], on, 255, 0);
      g_text(FN_L24, rx, y, vals[i], on, 255, T_RIGHT | T_TNUM);
    }
    const char *pc[] = {"LR", I("hint.adjust"), "UD", I("hint.choose"), "OK", I("hint.confirm"),
                        "BACK", I("hint.return")};
    hints(pc, 4);
    return;
  }
  char updown[96]; /* UP: the options, DOWN: the texts away and back */
  snprintf(updown, sizeof(updown), "%s / %s", I("hint.options"), I("fe.hint.hide"));
  const char *controls[] = {
      "LR",   I("hint.photo"),
      "OK",   slide_running ? I("hint.pause") : I("hint.slideshow"),
      "UD",   updown,
      "BACK", I("hint.files")};
  hints(controls, 4);
}

/* ---------------------------------------------------------------- Drawing: Music player */

/* Only the texts: the picture behind them is viz.c on the video plane, which shows through the
 * crisp layer's transparent pixels. Dark veils keep the texts readable over the columns of light. */
static void fe_draw_audio_player(void) {
  const struct luxaud_state *st = (fe_aud_st && fe_aud_st != MAP_FAILED && fe_aud_st->magic == LUXAUD_MAGIC)
                                      ? fe_aud_st : NULL;
  const uint32_t ink = 0xF5F1E9;
  char title[192], sub[192], tech[96], fit[192], t_cur[24], t_dur[24], both[64];

  if (!gfx_plane || fe_aud_err) /* no video plane, or nothing plays: a plain dark page */
    g_rect(0, 0, SW, SH, 0x06070A, 255);
  if (st && st->title[0])
    snprintf(title, sizeof(title), "%s", st->title);
  else {
    snprintf(title, sizeof(title), "%s", fe_aud_name);
    char *dot = strrchr(title, '.');
    if (dot && dot != title) *dot = 0;
  }
  if (fe_aud_err) {
    t_fit(FN_L24, title, 0, 900, fit, sizeof(fit));
    g_text(FN_L24, 640, 330, fit, C_DIM, 255, T_MID);
    g_text(FN_L24, 640, 380, fe_aud_err_msg[0] ? fe_aud_err_msg : I("fe.err.audio"), C_WARN, 255, T_MID);
  }
  if (!fe_aud_hud) return; /* DOWN: the picture alone */

  if (!fe_aud_err) {
    static const int veil[5] = {168, 150, 112, 70, 32}; /* fading out downwards */
    g_rect(0, 0, SW, 84, 0x000000, veil[0]);
    for (int i = 1; i < 5; i++) g_rect(0, 84 + (i - 1) * 14, SW, 84 + i * 14, 0x000000, veil[i]);
    for (int i = 1; i < 5; i++) g_rect(0, 648 - i * 14, SW, 648 - (i - 1) * 14, 0x000000, veil[i]);
    g_rect(0, 648, SW, SH, 0x000000, veil[0]);
  }

  /* the line of the track along the top, as thin as a hair until it is played */
  int px0 = 72, px1 = 1208, py = 26;
  uint32_t pos = st ? st->pos_ms : 0, dur = st ? st->dur_ms : 0;
  if (dur > 0 && pos > dur) pos = dur;
  g_line2(px0 * 16, py * 16, px1 * 16, py * 16, F(1.5), ink, 90, 1);
  if (dur > 0) {
    int fill_x = px0 + (int)((uint64_t)(px1 - px0) * pos / dur);
    if (fill_x > px0 + 2) g_line2(px0 * 16, py * 16, fill_x * 16, py * 16, F(3), ink, 255, 1);
    g_disc(fill_x * 16, py * 16, F(5), ink, 255);
  }

  if (!fe_aud_err) {
    t_fit(FN_T36B, title, 0, 760, fit, sizeof(fit));
    g_text(FN_T36B, 72, 78, fit, ink, 255, 0);
  }
  if (st && st->artist[0] && st->album[0])
    snprintf(sub, sizeof(sub), "%s  ·  %s", st->artist, st->album);
  else if (st && st->artist[0])
    snprintf(sub, sizeof(sub), "%s", st->artist);
  else
    snprintf(sub, sizeof(sub), "%s", fe_nplaces > 0 ? fe_places[fe_place].label : "");
  t_fit(FN_L24, sub, 0, 760, fit, sizeof(fit));
  g_text(FN_L24, 72, 112, fit, mix(ink, 0x000000, 70), 255, 0);

  fmt_time_ms(pos, t_cur, sizeof(t_cur));
  if (dur > 0) fmt_time_ms(dur, t_dur, sizeof(t_dur));
  else snprintf(t_dur, sizeof(t_dur), "--:--");
  snprintf(both, sizeof(both), "%s / %s", t_cur, t_dur);
  g_text(FN_L24, 1208, 76, both, ink, 255, T_RIGHT | T_TNUM);

  int aud_tot = 0, aud_idx = 0;
  for (int i = 0; i < fe_count; i++) {
    if (fe_entries[i].type == FT_AUDIO) {
      aud_tot++;
      if (i == fe_aud_row) aud_idx = aud_tot;
    }
  }
  if (st && st->codec[0] && st->bitrate_kbps > 0)
    snprintf(tech, sizeof(tech), "%s · %u.%u kHz · %u kbps  ·  %d / %d", st->codec, st->sample_rate / 1000u,
             (st->sample_rate % 1000u) / 100u, st->bitrate_kbps, aud_idx ? aud_idx : 1, aud_tot ? aud_tot : 1);
  else if (st && st->codec[0])
    snprintf(tech, sizeof(tech), "%s · %u.%u kHz  ·  %d / %d", st->codec, st->sample_rate / 1000u,
             (st->sample_rate % 1000u) / 100u, aud_idx ? aud_idx : 1, aud_tot ? aud_tot : 1);
  else
    snprintf(tech, sizeof(tech), "%d / %d", aud_idx ? aud_idx : 1, aud_tot ? aud_tot : 1);
  g_text(FN_S22, 1208, 110, tech, mix(ink, 0x000000, 90), 255, T_RIGHT | T_TNUM);

  if (fe_aud_panel && !fe_aud_err) { /* the options: time, speed and style, over the picture */
    int x0 = 250, x1 = 1030, y0 = 398, y1 = 606, sx0 = 370, sx1 = 910, ty = 446;
    char val[32];
    g_rrect(x0, y0, x1, y1, 18, 0, 0x06070A, 214);
    g_rrect(x0, y0, x1, y1, 18, F(1.5), mix(C_LINE, C_DIM, 77), 255);
    /* time: a slider with the position on its left and the length on its right */
    uint32_t on0 = fe_aud_prow == 0 ? ink : mix(ink, 0x000000, 110);
    g_text(FN_S22, sx0 - 22, ty + 8, t_cur, on0, 255, T_RIGHT | T_TNUM);
    g_text(FN_S22, sx1 + 22, ty + 8, t_dur, mix(ink, 0x000000, 110), 255, T_TNUM);
    g_line2(sx0 * 16, ty * 16, sx1 * 16, ty * 16, F(3), mix(ink, 0x000000, 170), 255, 1);
    if (dur > 0) {
      int kx = sx0 + (int)((uint64_t)(sx1 - sx0) * pos / dur);
      if (kx > sx0 + 2) g_line2(sx0 * 16, ty * 16, kx * 16, ty * 16, F(4), on0, 255, 1);
      g_disc(kx * 16, ty * 16, fe_aud_prow == 0 ? F(9) : F(6), on0, 255);
    }
    /* speed: 0.5x .. 2x, the pitch stays (luxaud's tempo stage) */
    uint32_t on1 = fe_aud_prow == 1 ? ink : mix(ink, 0x000000, 110);
    g_text(FN_L24, sx0, 516, I("fe.aud.speed"), on1, 255, 0);
    snprintf(val, sizeof(val), "\xE2\x80\xB9   %d.%02d\xC3\x97   \xE2\x80\xBA", fe_aud_speed / 100, fe_aud_speed % 100);
    g_text(FN_L24, sx1, 516, val, on1, 255, T_RIGHT | T_TNUM);
    /* style: one of the colourways */
    uint32_t on2 = fe_aud_prow == 2 ? ink : mix(ink, 0x000000, 110);
    g_text(FN_L24, sx0, 570, I("fe.hint.theme"), on2, 255, 0);
    snprintf(val, sizeof(val), "\xE2\x80\xB9   %d / %d   \xE2\x80\xBA", fe_aud_theme % VIZ_PALETTES + 1, VIZ_PALETTES);
    g_text(FN_L24, sx1, 570, val, on2, 255, T_RIGHT | T_TNUM);
    g_disc((x0 + 28) * 16, (fe_aud_prow == 0 ? ty : fe_aud_prow == 1 ? 508 : 562) * 16, F(4), C_LUX, 255);
    const char *pc[] = {
        "LR", I("hint.adjust"),
        "UD", I("hint.choose"),
        "OK", fe_aud_paused ? I("fe.hint.resume") : I("hint.pause"),
        "BACK", I("hint.return")};
    hints(pc, 4);
    return;
  }
  char updown[96]; /* UP: the options, DOWN: the texts away and back */
  snprintf(updown, sizeof(updown), "%s / %s", I("hint.options"), I("fe.hint.hide"));
  const char *controls[] = {
      "OK",   fe_aud_paused ? I("fe.hint.resume") : I("hint.pause"),
      "LR",   I("fe.hint.track"),
      "UD",   updown,
      "BACK", I("hint.files")};
  hints(controls, 4);
}

/* ---------------------------------------------------------------- Drawing: Text Viewer */

static void fe_draw_text_viewer(void) {
  const char *controls[] = {
      "UD", I("hint.scroll"), "LR", I("fe.hint.page"),
      "OK", fe_text_hud ? I("fe.hint.hide") : I("fe.hint.show"),
      "BACK", I("hint.files")};
  char sub[64];
  int per_page = fe_text_hud ? 16 : 20;
  int top_y = fe_text_hud ? 148 : 36;
  int bot_y = fe_text_hud ? 634 : 684;
  snprintf(sub, sizeof(sub), "%d / %d", fe_text_top + 1, fe_text_nlines ? fe_text_nlines : 1);
  g_rect(0, 0, SW, SH, 0x090b10, 255);
  if (fe_text_hud) {
    char tfit[128];
    t_fit(FN_T36B, fe_text_title, 0, 500, tfit, sizeof(tfit));
    header(tfit, C_MEDIA, sub);
  }
  g_rrect(44, top_y, 1236, bot_y, 8, F(1.5), C_LINE, 255);
  for (int i = 0; i < per_page && fe_text_top + i < fe_text_nlines; i++) {
    char lno[12], fit[200];
    int y = top_y + 34 + i * 29;
    snprintf(lno, sizeof(lno), "%4d", fe_text_top + i + 1);
    g_text(FN_S22, 98, y, lno, C_MUTE, 170, T_RIGHT | T_TNUM);
    t_fit(FN_S22, fe_text_lines[fe_text_top + i], 0, 1096, fit, sizeof(fit));
    g_text(FN_S22, 114, y, fit, C_INK, 255, 0);
  }
  if (fe_text_hud) hints(controls, 4);
}

/* ---------------------------------------------------------------- Drawing: File Explorer */

static const char *fe_place_icon(const struct fe_place *pl) {
  if (pl->kind == FE_MTP) return "apps";
  if (pl->kind == FE_USB) return "folders";
  if (!strcmp(pl->path, "/root/media")) return "videos";
  if (!strcmp(pl->path, "/root/roms"))  return "games";
  if (!strcmp(pl->path, "/"))           return "system";
  return "folders";
}

static void fe_draw_storage_bar(int x, int y, int w, long long total, long long free_b) {
  if (total <= 0) return;
  long long used = total - free_b;
  if (used < 0) used = 0;
  int pct = (int)((used * 100LL) / total);
  if (pct > 100) pct = 100;
  int fill = (w * pct) / 100;
  uint32_t col = pct >= 92 ? C_WARN : (pct >= 78 ? 0xF5A623 : C_OK);
  g_rect(x, y, x + w, y + 3, C_LINE, 200);
  if (fill > 0) g_rect(x, y, x + fill, y + 3, col, 230);
}

static void fe_draw_places(int *yl_out) {
  int page_off = fe_place >= 7 ? fe_place - 6 : 0;
  int shown = fe_nplaces - page_off;
  if (shown > 7) shown = 7;
  *yl_out = 204 + (fe_place - page_off) * 64 + 20;

  for (int i = 0; i < shown; i++) {
    int idx = page_off + i;
    const struct fe_place *pl = &fe_places[idx];
    int on = idx == fe_place, y = 204 + i * 64;
    int fn = t_width(on ? FN_R28B : FN_R28, pl->label, 0) <= 140
                 ? (on ? FN_R28B : FN_R28)
                 : (on ? FN_L24B : FN_L24);
    char sfit[64];
    t_fit(fn, pl->label, 0, 144, sfit, sizeof(sfit));
    uint32_t ic = on ? C_LUX : (pl->kind == FE_MTP ? C_OK : (pl->kind == FE_USB ? C_MEDIA : C_MUTE));
    g_icon(fe_place_icon(pl), 110, on ? 22 : 20, 108, y - 10, ic, 255);
    g_text(fn, 140, y, sfit, on ? (fe_in ? C_LUX : C_INK) : C_DIM, 255, 0);
    /* Android/macOS micro capacity bar under external devices & storage */
    if ((pl->kind != FE_LOCAL || !strcmp(pl->path, "/mnt/stick")) && pl->total_bytes > 0)
      fe_draw_storage_bar(140, y + 10, 118, pl->total_bytes, pl->free_bytes);
  }
}

static void media_light(int n, int yl, int rl, struct tween *tf) {
  if (fe_in && n) {
    int p[8];
    rl = tween(tf, rl);
    p[0] = 0;     p[1] = yl * 16;
    p[2] = 276 * 16; p[3] = yl * 16;
    p[4] = 328 * 16; p[5] = rl * 16;
    p[6] = 800 * 16; p[7] = rl * 16;
    g_plate(352 - 28, rl - 46, 800, rl, C_LUX, 36, 48);
    g_lightpath(p, 4, 255);
    g_disc(F(276), yl * 16, F(4), C_BEAM, 255);
    g_disc(F(328), rl * 16, F(4), C_BEAM, 255);
  } else {
    int p[4] = {0, yl * 16, 276 * 16, yl * 16};
    tf->init = 0;
    g_plate(0, yl - 52, 276, yl, C_LUX, 33, 48);
    g_lightpath(p, 2, 255);
    g_ring(F(285), yl * 16, F(9), F(2.2), C_BEAM, 255);
  }
}

static void fe_breadcrumb(char *out, size_t cap) {
  if (fe_nplaces <= 0) { out[0] = 0; return; }
  const struct fe_place *pl = &fe_places[fe_place];
  if (pl->kind == FE_MTP) {
    size_t len = (size_t)snprintf(out, cap, "%s", pl->label);
    for (int i = 0; i < fe_depth && len + 8 < cap; i++)
      len += (size_t)snprintf(out + len, cap - len, " › %s", fe_stack[i].crumb);
  } else {
    snprintf(out, cap, "%s", fe_cur_path[0] ? fe_cur_path : pl->path);
  }
}

static void fe_draw_list(int n, int row, int page) {
  char buf[192], sz[24], crumb[256], pills[96];

  /* Top breadcrumb + compact Windows/Android utility pills (Filter · Sort · Hidden · Clipboard) */
  snprintf(pills, sizeof(pills), "%s · %s%s%s",
           fe_filter_name(), fe_sort_name(),
           fe_show_hidden ? " · .*" : "",
           fe_clip.active == 2 ? " · CUT" : (fe_clip.active == 1 ? " · COPY" : ""));
  int pw = g_text(FN_S22, 800, 160, pills, fe_clip.active ? C_LUX : C_MUTE, 255, T_RIGHT);
  fe_breadcrumb(crumb, sizeof(crumb));
  t_fit(FN_S22, crumb, 0, clamp(800 - 352 - pw - 16, 100, 448), buf, sizeof(buf));
  g_text(FN_S22, 352, 160, buf, C_DIM, 255, 0);

  for (int i = 0; i < FE_LIST_ROWS && page * FE_LIST_ROWS + i < n; i++) {
    const struct fe_entry *e = &fe_entries[page * FE_LIST_ROWS + i];
    int y = 202 + i * 52, on = fe_in && page * FE_LIST_ROWS + i == row, w;

    if (!on)
      g_line2(F(328), (y + 18) * 16, F(800), (y + 18) * 16, F(1.2), C_LINE, 210, 0);

    /* Type-colored dot badge */
    g_disc(F(346), (y - 7) * 16, on ? F(4.2) : F(3.2), fe_type_color(e->type), on ? 255 : 210);

    if (e->type == FT_UP)
      snprintf(sz, sizeof(sz), "UP");
    else if (e->type == FT_DIR)
      snprintf(sz, sizeof(sz), "%s", I("media.dir_tag"));
    else
      fmt_size(e->size, sz, sizeof(sz));
    w = g_text(FN_S22, 794, y, sz, on ? C_DIM : C_MUTE, 255, T_RIGHT | T_TNUM);
    t_fit(on ? FN_L24B : FN_L24, e->name, 0, 794 - 16 - w - 362, buf, sizeof(buf));
    g_text(on ? FN_L24B : FN_L24, 362, y, buf,
           on ? C_INK : (e->type == FT_DIR || e->type == FT_UP ? C_INK : C_DIM), 255, 0);
  }

  if (!fe_job_active()) { /* (a copy in the background has this line: fe_draw_job) */
    snprintf(buf, sizeof(buf), I("common.of_fmt"), row + 1, n);
    g_text(FN_S22, 352, 636, buf, C_MUTE, 255, T_TNUM);
  }
  {
    int t0 = 176, t1 = 202 + (FE_LIST_ROWS - 1) * 52 + 18;
    int pages = (n + FE_LIST_ROWS - 1) / FE_LIST_ROWS;
    int len = (t1 - t0) / (pages ? pages : 1);
    if (len < 18) len = 18;
    g_line2(F(820), t0 * 16, F(820), t1 * 16, F(2), C_LINE, 255, 1);
    if (pages > 1) {
      int top = t0 + ((t1 - t0 - len) * page) / (pages - 1);
      g_line2(F(820), top * 16, F(820), (top + len) * 16, F(3), C_DIM, 255, 1);
    }
  }
}

static void fe_draw_actions(void) {
  int px = 868, py = 166;
  int vis = 7;
  int off = fe_act_row >= vis ? fe_act_row - vis + 1 : 0;
  g_rrect(px - 1, py - 1, px + 349, py + 448, 8, F(1.5), C_LUX, 255);
  caps(px + 20, py + 34, I("hint.action"), C_LUX, 0);
  for (int i = 0; i < vis && off + i < fe_act_n; i++) {
    int idx = off + i;
    int y = py + 86 + i * 50, on = idx == fe_act_row;
    if (on)
      g_plate(px + 12, y - 32, px + 336, y + 14, C_LUX, 40, 54);
    uint32_t col = (fe_act_ids[idx] == FA_DELETE && fe_del_confirm) ? C_WARN : (on ? C_INK : C_DIM);
    char lbl[96], fit[96];
    fe_act_label(fe_act_ids[idx], lbl, sizeof(lbl));
    t_fit(on ? FN_L24B : FN_L24, lbl, 0, 304, fit, sizeof(fit));
    g_text(on ? FN_L24B : FN_L24, px + 24, y, fit, col, 255, 0);
  }
  if (fe_act_n > vis) {
    char pg[24];
    snprintf(pg, sizeof(pg), "%d / %d", fe_act_row + 1, fe_act_n);
    g_text(FN_S22, px + 332, py + 34, pg, C_MUTE, 255, T_RIGHT | T_TNUM);
  }
}

static void fe_draw_details(int row) {
  if (fe_act_open) {
    fe_draw_actions();
    return;
  }
  if (fe_nplaces <= 0 || row < 0 || row >= fe_count) return;
  const struct fe_entry *e = &fe_entries[row];
  const struct fe_place *pl = &fe_places[fe_place];
  char buf[220], sz[24], tag[16] = "";
  int px = 868, py = 166;
  uint32_t tc = fe_type_color(e->type);

  /* Quick Look preview card (live photo thumbnail when decoded, else styled type badge) */
  g_rrect(px - 1, py - 1, px + 349, py + 197, 6, F(1.5), mix(C_LINE, tc, 90), 255);
  if (fe_thumb.pixels && fe_thumb_ready_row == row) {
    g_rect(px + 1, py + 1, px + 347, py + 195, 0x05070B, 255);
    g_photo_box(fe_thumb.pixels, (int)fe_thumb.width, (int)fe_thumb.height,
                px + 2, py + 2, px + 346, py + 194, fe_thumb_gen);
  } else {
    g_plate(px + 2, py + 2, px + 346, py + 194, tc, 24, 96);
    if (e->type == FT_UP)
      snprintf(tag, sizeof(tag), "..");
    else if (e->type == FT_DIR)
      snprintf(tag, sizeof(tag), "%s", I("media.dir_tag"));
    else {
      const char *ext = fe_ext(e->name);
      for (int i = 0; ext[i] && i < 6; i++)
        tag[i] = (char)(ext[i] >= 'a' && ext[i] <= 'z' ? ext[i] - 32 : ext[i]), tag[i + 1] = 0;
      if (!tag[0]) snprintf(tag, sizeof(tag), "FILE");
    }
    g_text(FN_H52, px + 174, py + 116, tag, mix(tc, C_INK, 120), 255, T_MID);
  }

  t_fit(FN_R28B, e->name, 0, 348, buf, sizeof(buf));
  g_text(FN_R28B, px, py + 240, buf, C_INK, 255, 0);

  if (e->type == FT_DIR || e->type == FT_UP) {
    snprintf(buf, sizeof(buf), "%s", pl->label);
  } else {
    fmt_size(e->size, sz, sizeof(sz));
    if (e->mtime > 0) {
      struct tm tm;
      time_t mt = e->mtime;
      char day[48];
      gmtime_r(&mt, &tm);
      date_text(day, sizeof(day), I("date.short"), tm.tm_wday, tm.tm_mday, tm.tm_mon, tm.tm_year + 1900);
      snprintf(buf, sizeof(buf), "%s  ·  %s", sz, day);
    } else {
      snprintf(buf, sizeof(buf), "%s", sz);
    }
  }
  g_text(FN_S22, px, py + 278, buf, C_DIM, 255, 0);

  /* Second metadata line: image dimensions (Quick Look) OR Linux POSIX permissions OR breadcrumb */
  if (fe_thumb.pixels && fe_thumb_ready_row == row && fe_thumb_ow && fe_thumb_oh) {
    snprintf(buf, sizeof(buf), "%u × %u  ·  %s", fe_thumb_ow, fe_thumb_oh,
             fe_thumb_fmt[0] ? fe_thumb_fmt : "IMG");
  } else if (e->mode) {
    char mb[16];
    fmt_mode(e->mode, e->is_link, mb, sizeof(mb));
    snprintf(buf, sizeof(buf), "%s%s", mb, e->is_link ? "  → symlink" : "");
  } else {
    fe_breadcrumb(buf, sizeof(buf));
  }
  {
    char fit[160];
    t_fit(FN_S22, buf, 0, 348, fit, sizeof(fit));
    g_text(FN_S22, px, py + 310, fit, C_MUTE, 255, 0);
  }

  /* Drive capacity bar in inspector */
  if (pl->total_bytes > 0) {
    char tot[24], fr[24];
    fmt_size(pl->total_bytes, tot, sizeof(tot));
    fmt_size(pl->free_bytes, fr, sizeof(fr));
    snprintf(buf, sizeof(buf), "%s / %s", fr, tot);
    fe_draw_storage_bar(px, py + 344, 348, pl->total_bytes, pl->free_bytes);
    g_text(FN_S22, px, py + 372, buf, C_MUTE, 255, T_TNUM);
  }

  const char *act_txt = I("media.no_playback");
  uint32_t dot_col = C_MUTE;
  if (e->type == FT_DIR || e->type == FT_UP) {
    act_txt = I("fe.ok_folder"); dot_col = C_OK;
  } else if (e->type == FT_PHOTO && fe_photo_viewable(e->name)) {
    act_txt = I("media.ok_photo"); dot_col = C_OK;
  } else if (e->type == FT_AUDIO && fe_audio_playable(e->name)) {
    act_txt = I("fe.ok_audio"); dot_col = 0xFFAE42;
  } else if (e->type == FT_VIDEO && fe_video_playable(e->name)) {
    act_txt = I("media.ok_video"); dot_col = C_OK;
  } else if (e->type == FT_TEXT) {
    act_txt = I("fe.ok_text"); dot_col = C_OK;
  } else if (e->type == FT_ROM) {
    act_txt = I("fe.menu_rom"); dot_col = C_MEDIA;
  }
  g_disc((px + 6) * 16, (py + 414) * 16, F(4.5), dot_col, 255);
  {
    char fit[160];
    t_fit(FN_S22, act_txt, 0, 324, fit, sizeof(fit));
    g_text(FN_S22, px + 24, py + 422, fit, dot_col != C_MUTE ? mix(dot_col, C_INK, 90) : C_DIM, 255, 0);
  }
}

static void scene_media(void) {
  const char *hl_rail[] = {"UD", I("hint.source"), "OK", I("hint.open"),
                           "PLAY", I("hint.refresh"), "BACK", I("hint.home")};
  const char *hl_files[] = {"OK", I("hint.open"), "PLAY", I("fe.hint.quick"),
                            "MENU", I("hint.action"), "BACK", I("hint.return")};
  const char *hl_act[] = {"UD", I("hint.choose"), "OK", I("hint.confirm"),
                          "BACK", I("hint.cancel")};
  static struct tween ts, tf;

  if (fe_photo_open) {
    media_photo();
    return;
  }
  if (fe_aud_open) {
    fe_draw_audio_player();
    return;
  }
  if (fe_text_open) {
    fe_draw_text_viewer();
    return;
  }
  if (fe_nplaces <= 0 || fe_loaded_place != fe_place) {
    fe_scan_places(0);
    fe_select_place(fe_place);
  }

  int yl = 224;
  const struct fe_place *pl = fe_nplaces > 0 ? &fe_places[fe_place] : NULL;
  char sub[96] = "";
  if (pl && pl->total_bytes >= 1000000000LL) {
    char tot[24], fr[24];
    fmt_size(pl->total_bytes, tot, sizeof(tot));
    if (pl->free_bytes > 0) {
      fmt_size(pl->free_bytes, fr, sizeof(fr));
      snprintf(sub, sizeof(sub), "%s  ·  %s", tot, fr);
    } else {
      snprintf(sub, sizeof(sub), "%s", tot);
    }
  } else if (pl && pl->kind == FE_MTP) {
    snprintf(sub, sizeof(sub), "%s", pl->locked ? I("fe.mtp_locked_tag") : "USB MTP");
  }
  header(I("media.title"), C_MEDIA, sub);
  fe_draw_places(&yl);

  int n = fe_count, row = clamp(fe_row, 0, n ? n - 1 : 0), page = row / FE_LIST_ROWS;
  int rl = 202 + (row % FE_LIST_ROWS) * 52 + 18;
  media_light(n, tween(&ts, yl), rl, &tf);

  if (pl && pl->kind == FE_MTP && pl->locked) {
    g_text(FN_T36B, 352, 240, pl->label, C_INK, 255, 0);
    char fit1[160], fit2[160];
    t_fit(FN_L24, I("fe.mtp_locked1"), 0, 840, fit1, sizeof(fit1));
    t_fit(FN_S22, I("fe.mtp_locked2"), 0, 840, fit2, sizeof(fit2));
    g_text(FN_L24, 352, 290, fit1, C_DIM, 255, 0);
    g_text(FN_S22, 352, 330, fit2, C_MUTE, 255, 0);
    hints(hl_rail, 4);
    return;
  }

  if (!n) {
    g_text(FN_L24, 352, 220, I("fe.empty_dir"), C_DIM, 255, 0);
    g_text(FN_S22, 352, 260, I("fe.empty_hint"), C_MUTE, 255, 0);
    if (fe_act_open) fe_draw_actions();
    fe_draw_job();
    hints(fe_act_open ? hl_act : hl_rail, fe_act_open ? 3 : 4);
    return;
  }

  fe_draw_list(n, row, page);
  fe_draw_job();
  fe_draw_details(row);
  if (fe_act_open)
    hints(hl_act, 3);
  else if (fe_in)
    hints(hl_files, 4);
  else
    hints(hl_rail, 4);
}
