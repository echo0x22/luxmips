/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu screens and navigation (docs/linux/ui/LUXMENU_DESIGN.md, direction A
 * "Prism"). This file holds the state the screens share and the public ui_*
 * calls main.c and apps.c make; the screens themselves are in ui/ (included
 * below, one translation unit).
 *
 * Every screen is a function that draws the whole screen from the current state
 * with the primitives of gfx.c; geometry, colours and type follow the design
 * generator (luxmips/tools/design/luxmenu_mock.py) line by line. Nothing here
 * keeps track of pixels: the frame loop records each screen function, diffs it
 * against the previous frame and redraws only what changed (see gfx.c).
 * Animations are state that depends on the time. */
#include "../luxaud/luxaud_proto.h"
#include "../luxcopy/luxcopy_proto.h"
#include "../luxcast/lxlatency.h"
#include "../luxhdmi/hdmi_sharpness.h"
#include "../luxhdmi/hdmi_status.h"
#include "../luxterm/qrcodegen.h"
#include "games.h"
#include "geometry.h"
#include "i18n.h"
#include "keyboard.h"
#include "lamp.h"
#include "lm.h"
#include "luanti.h"
#include "picture.h"
#include "power.h"
#include "settings_file.h"
#include "sound.h"
#include "vfphoto.h"
#include "wifi.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#ifndef LUXMENU_SIM
#include <sys/prctl.h>
#endif
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
  S_HOME,
  S_AMBIENT,
  S_APPS,
  S_GAMES,
  S_SETTINGS,
  S_CAST,
  S_HDMI,
  S_MEDIA,
  S_TESTPAT,
  S_INTRO,
  S_FIRSTRUN,
  S_YOUTUBE,
  S_TIMER,
  S_SYSMON
};

int ui_quit;
long stat_frames;
long stat_scenes;
int opt_verbose, opt_idle_ms = 5 * 60 * 1000, opt_sim, opt_firstrun;
char opt_lang[16] = "en", opt_lang_cli[16];
extern char app_error[160];

static int screen = S_HOME, suspended,
           on_console; /* on_console: the Console app has tty1 */
/* The crisp layer is recorded and diffed when something may have changed: a
 * key, a crisp animation (and the frame after it), a passing deadline, and at
 * least every 250 ms; a frame that only moves the soft layer (drift,
 * cross-fade) skips it. */
static int crisp_due = 1;
static uint32_t crisp_t;

/* Morphing screen changes: most screen changes morph, Ambient above all. The
 * lens is the one element every screen has: it flies and resizes from the old
 * screen's place to the new one's, with its beam. Meanwhile the old screen's
 * items leave in the order of their distance from where the lens started
 * (nearest first: the light pulls away), the soft picture switches while the
 * crisp layer is empty, and the new screen's items arrive spreading out from
 * where the lens lands; light paths grow from the screen edge, the header's
 * accent line out of the lens. Each item fades over three frames: per frame
 * only a band of items is redrawn (gfx.c applies the cascade inside every
 * primitive). */
#define TR_OUT 140
#define TR_IN 260
#ifndef TR_FADE_OUT
#define TR_FADE_OUT                                                            \
  25 /* each item fades out in one or two in-between frames, */
#endif
#ifndef TR_FADE_IN
#define TR_FADE_IN                                                             \
  34 /* in, two or three (shorter: fewer items in flight per frame) */
#endif
#define AMBIENT_TR_MS 680
#define AMBIENT_TR_US (AMBIENT_TR_MS * 1000u)
#define PAGE_TR_US ((uint32_t)(TR_OUT + TR_IN) * 1000u)
static struct {
  int on, from, to;
  uint32_t t0_us, soft_t;
  int soft, ambient, phase, reverse;
} tr;
static int after_ambient = -1;
static void go(int s);

static int
ambient_phase(void) /* 0..4096 (12-bit precision for jitter-free motion) */
{
  int32_t el = (int32_t)(frame_us() - tr.t0_us);
  uint32_t elapsed = el > 0 ? (uint32_t)el : 0;
  int delta = elapsed < AMBIENT_TR_US
                  ? (int)((uint64_t)elapsed * 4096u / AMBIENT_TR_US)
                  : 4096;
  int p = tr.phase + (tr.to == S_AMBIENT ? delta : -delta);
  return p < 0 ? 0 : p > 4096 ? 4096 : p;
}

/* A reversal retraces the same scene and lens. The elapsed coordinate always
 * runs from the original source (0) to its destination (PAGE_TR_US, in us). */
static int page_phase_us(void) {
  int32_t el = (int32_t)(frame_us() - tr.t0_us);
  uint32_t elapsed = el > 0 ? (uint32_t)el : 0;
  int end = (int)PAGE_TR_US;
  int delta = elapsed < PAGE_TR_US ? (int)elapsed : end;
  int phase = tr.phase + (tr.reverse ? -delta : delta);
  return phase < 0 ? 0 : phase > end ? end : phase;
}

static int page_phase(void) { return page_phase_us() / 1000; }

static int page_transition(void) {
  return tr.on && !tr.ambient && !(tr.from == S_INTRO && tr.to == S_HOME);
}

static int between4096(int a, int b, int k) {
  return (int)(((int64_t)a * (4096 - k) + (int64_t)b * k + 2048) >> 12);
}
int opt_morph = 1;

struct lensdef {
  int cx, cy, r, ring, core, beam;
}; /* px; alphas 0..255 */

/* Launching: the focused element blooms (a ring expanding from it, BLOOM_MS),
 * then the app gets the screen. */
#define BLOOM_MS 200
static const struct app *bloom_app;
static uint32_t bloom_t0;
static int bloom_x, bloom_y;
static int run_app(const struct app *a);
static int playable(const struct mfile *m);

static uint32_t last_input, t_start;

/* Home */
#define A_CX 368
#define A_CY 352
#define A_R 66
#define NODE_X 786
#define ICON_X 838
#define NAME_X 872
static const uint32_t SPEC[5] = {C_CAST, C_HDMI, C_MEDIA, C_APPS, C_SET};
static int home_focus = 3, swing_from = 3 * 256, swing_to = 3, swing_old = 3,
           nudge_dir;
static uint32_t swing_t0, swing_t0_us, nudge_t0, pulse_t0;
/* Motion is a function of time, drawn at every frame (60 Hz, paced by the
 * display's frame toggle), never a fixed number of steps.
 * Durations as the design's section 10. */
#define FRAME_MS                                                               \
  16 /* animating: the main loop then waits for the display's next frame */
#define SWING_MS                                                               \
  180 /* the lit ray swings to the next destination, ease-out cubic */
#define LABEL_MS                                                               \
  220 /* old label fades out, then the new one in: one sprite per box */
/* Home at rest (no "photon" dot hopping along the beam): every PULSE_EVERY ms
 * a swell of light runs along the beam into the lens, the lens fills and glows,
 * the light runs on along the lit ray and pools in its node. Between pulses the
 * lens core is still (see breath()). */
#define PULSE_EVERY 15000
#define PULSE_MS 1900
#define BREATH_MS 5200 /* one breath of the lens core */
#define BREATH_STEP                                                            \
  100 /* looked at this often; it moves in steps of 3 levels (a frame costs ~1 \
         ms) */
#define OV_IN 120  /* overlays (volume mark, notices) fade in, */
#define OV_OUT 220 /* and out */
#define AMB_GLIDE                                                              \
  1200 /* Ambient's clock glides to its next place (once a minute) */
#define SOFT_HOME_MS                                                           \
  240 /* the fan's glow and the colour pool cross-fade on the plane, */
#define SOFT_HOME_DELAY                                                        \
  200 /* once the ray has swung and the labels have changed */
#define SOFT_HALO_MS 160 /* the Apps halo moves */

static int ease_out3_4096(int t) /* t, result: 0..4096 */
{
  int64_t u = 4096 - t;

  return 4096 - (int)((u * u * u) >> 24);
}

static int smooth(int t) { return t * t * (768 - 2 * t) >> 16; }

static int smooth4096(int t) /* t, result: 0..4096 */
{
  return (int)(((int64_t)t * t * (12288 - 2 * t)) >> 24);
}

/* Leave enough motion near both ends for the lens and fan to advance smoothly
 * on every display refresh (12-bit 0..4096 precision). */
static int fold_progress(int phase) {
  return (7 * smooth4096(phase) + phase + 4) >> 3;
}

/* Apps */
static int apps_rail, apps_page;
static const int RAIL_Y[3] = {374, 476, 578};
#define SLOT_X0 340
#define SLOT_P 146
#define SLOTS 6

/* Settings (unified 7-category layout) */
enum {
  C_WIFI,
  C_PICTURE,
  C_SOUND,
  C_INPUTS,
  C_MENU,
  C_SYSTEM,
  C_ABOUT,
  NCAT
};
static int set_cat = C_PICTURE, set_row, set_in, input_from_settings;
static int lang_pick, lang_row, lang_off;
#define R_X 496
#define R_END 1216
#define SET_Y0 188
#define SET_PITCH 56
#define SET_LINE_DY 20
#define LANG_VISIBLE 6
#define LANG_Y0 236
#define LANG_PITCH 54

/* Media */
static int med_src, med_row[MS_COUNT], med_in;
static uint32_t med_scan_t, photo_generation, slide_tick;
static int slide_running;
static struct vf_photo photo;

/* overlays and holds */
static uint32_t vol_until, notice_until, back_t, ok_t, open_t, vol_t0,
    notice_t0;
static int back_on, back_fired, ok_on, swallow = K_NONE, qp_open, qp_row,
                                       open_to = -1;
static int ok_row; /* the Settings row an OK hold began on */
enum { SOURCE_MAIN, SOURCE_HDMI, SOURCE_WIRELESS, SOURCE_COUNT };
static int source_drawer, source_focus;
static struct {
  int active, done, screen, category, row, inside, from_settings;
} app_settings;
static const char *return_receiver; /* interrupted HDMI, DLNA or Miracast while
                                       selecting a source */
static char notice[320]; /* (Thai and CJK notices take 3 bytes a character) */
static uint32_t notice_col = C_DIM, amb_t;
static int amb_pos = 8, amb_prev = 8;

static int clamp(int v, int lo, int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

static void say(const char *msg, uint32_t col, int ms) {
#ifdef LUXMENU_SIM
  fprintf(stderr, "luxmenu-sim: say \"%s\"\n", msg); /* for the scripted tests */
#endif
  if ((int32_t)(notice_until + OV_OUT - now_ms()) <= 0)
    notice_t0 = now_ms(); /* it appears (fades in) */
  snprintf(notice, sizeof(notice), "%s", msg);
  notice_col = col;
  notice_until = now_ms() + (uint32_t)ms;
}

/* 0..256: a hump that rises over the first `up` of 256 of u (0..256) and falls
 * over the rest */
static int hump(int u, int up) {
  int k;

  if (u <= 0 || u >= 256)
    return 0;
  k = u < up ? u * 256 / up : (256 - u) * 256 / (256 - up);
  return k * k * (768 - 2 * k) >> 16;
}

/* Home's lens core at rest: extra core brightness at time t. Always 0: a
 * breath (0..54 extra, one per BREATH_MS) between pulses cost ~1-2 % CPU at
 * rest, measured, and the pulse's own pooling keeps the lens alive. The hook
 * stays so the core can breathe again without touching its callers. */
static int breath(uint32_t t) {
  (void)t;
  return 0;
}

/* 0..256 of an overlay shown from t0 to `until`, then fading out */
static int ov_alpha(uint32_t t0, uint32_t until) {
  uint32_t t = now_ms();
  int a = clamp((int)(t - t0) * 256 / OV_IN, 0, 256),
      b = clamp((int)(until + OV_OUT - t) * 256 / OV_OUT, 0, 256);

  a = a < b ? a : b;
  return a * a * (768 - 2 * a) >> 16;
}

/* The screens and the machinery between frames are in ui/, one file per part, included here in
 * this order: together with this file they are one translation unit (the parts use the state
 * above and what the parts before them define; static helpers stay inlinable on the 74Kc). */
static int fe_aud_open;
#include "ui/shared.c"
#include "ui/home.c"
#include "ui/intro.c"
#include "ui/cast.c"
#include "ui/apps.c"
#include "ui/settings.c"
#include "ui/about.c"
#include "ui/wifi.c"
#include "ui/settings_scene.c"
#include "ui/media.c"
#include "ui/games_hub.c"
#include "ui/ambient.c"
#include "ui/timer.c"
#include "ui/sysmon.c"
#include "ui/lens.c"
#include "ui/firstrun.c"
#include "ui/youtube.c"
#include "ui/scenes.c"
#include "ui/pointer.c"
#include "ui/laser.c"
#include "ui/frame.c"
#include "ui/nav.c"
#include "ui/keys.c"
#include "ui/tick.c"

/* Complete Settings rendered into the foreground app’s overlay. Its event loop
 * retains the child and all device ownership while these screens are open. */
void ui_app_settings_begin(void) {
  app_settings.screen = screen;
  app_settings.category = set_cat;
  app_settings.row = set_row;
  app_settings.inside = set_in;
  app_settings.from_settings = input_from_settings;
  app_settings.active = 1;
  app_settings.done = 0;
  screen = S_SETTINGS;
  set_cat = C_PICTURE;
  set_row = set_in = lang_pick = back_on = ok_on = 0;
  notice_until = 0;
  wifi_view = W_LIST;
  pointer_hide();
  last_input = now_ms();
  crisp_due = 1;
}

void ui_app_settings_end(void) {
  if (!app_settings.active)
    return;
  if (editing)
    close_editor();
  if (about_egg_on())
    egg_stop();
  screen = app_settings.screen;
  set_cat = app_settings.category;
  set_row = app_settings.row;
  set_in = app_settings.inside;
  input_from_settings = app_settings.from_settings;
  app_settings.active = app_settings.done = 0;
  qp_open = source_drawer = back_on = ok_on = notice_until = 0;
  swallow = K_NONE;
  picture_tick(now_ms(), 1);
  geometry_tick(now_ms(), 1);
  lamp_tick(now_ms(), 1);
  tone_tick(now_ms(), 1);
}

void ui_app_settings_draw(void) {
  g_rect(0, 0, SW, SH, 0x140f0b, 255);
  scene_of(screen);
  pointer_draw();
  crisp_t = now_ms();
  crisp_due = 0;
}

int ui_app_settings_tick(int *redraw) {
  ui_tick();
  *redraw = crisp_due;
  return app_settings.done;
}

int ui_app_settings_key(const struct key_ev *ev) {
  ui_key(ev);
  return app_settings.done;
}

void ui_suspend(int on) {
  if (!on)
    on_console = 0;
  if (on == suspended)
    return;
  if (on && editing)
    close_editor();
  suspended = on;
#ifndef LUXMENU_SIM
  input_app_mode(on);
#else
  input_grab(!on);
#endif
  if (!on) {
    input_flush();
    sys_poll_fast(1);
    ui_full_redraw();
    last_input = now_ms();
  }
}

int ui_is_suspended(void) { return suspended; }

/* POWER pressed twice (sleep) or held (power off) with the menu in front
 * (power.c): no drawer, editor, swarm, slideshow or pending hold; a receiver
 * playing behind the Cast screen ends (it cannot pause). The screen stays as it
 * is for the wake. */
void ui_power_prepare(int off) {
  (void)off;
  source_drawer = 0;
  qp_open = 0;
  if (editing)
    close_editor();
  if (about_egg_on())
    egg_stop();
  if (cast_bg_pid > 0) {
    cast_bg_stop();
    cast_view = 0;
    cast_view_t0 = 0;
  }
  slide_running = 0;
  back_on = ok_on = 0;
  bloom_app = NULL;
  pointer_hide();
  crisp_due = 1;
}

/* awake again: everything redrawn, the Ambient timer counting from now */
void ui_power_wake(void) {
  last_input = now_ms();
  ui_full_redraw();
}

/* host check: redraw the crisp layer completely, leave the soft layer's state
 * alone */
void ui_crisp_redraw(void) {
  gfx_reset_record();
  dirty_all();
  crisp_due = 1;
}

/* back from the console with INPUT: Home, as INPUT means everywhere */
void ui_resume_home(void) {
  ui_suspend(0);
  go_home();
}

void ui_init(void) {
  i18n_init(opt_lang_cli[0] ? opt_lang_cli : NULL);
  menu_prefs_load();
  tone_init();
  FILE *f = fopen(sys_path(hdmi_pref), "r");
  if (f) {
    char value[4];
    hdmi_direct = fgets(value, sizeof(value), f) && !strcmp(value, "1\n") &&
                  fgetc(f) == EOF;
    fclose(f);
  }
  hdmi_mirror_vfboot(hdmi_direct);
  f = fopen(sys_path(HDMI_SHARPNESS_PATH), "r");
  int grade = hdmi_sharpness_grade(f);
  if (f)
    fclose(f);
  hdmi_sharpness = grade < 0 ? 5 : grade;
  picture_init();
  geometry_init();
  lamp_init();
  t_start = last_input = now_ms();
  swing_t0 = 0;
  fr_pending = first_run_needed();
  if (fr_pending) {
    fr_step = FR_LANG;
    fr_from_settings = 0;
    fr_row = i18n_current_index();
    fr_off = 0;
    fr_clamp_scroll();
  }
  if (opt_intro) {
    intro_full = !getenv("CASE") && !getenv("LUXMENU_LOADER_FRAME") &&
                 !getenv("LUXMENU_FAST_INTRO");
    screen = S_INTRO;
    intro_t0 = 0;
  } else if (fr_pending) {
    screen = S_FIRSTRUN;
  }
  pulse_t0 = now_ms() + 3000;
  sys_poll_fast(1);
  sys_poll_slow();
  apps_scan(opt_lang);
  games_scan(opt_lang);
  game_scan_t = now_ms();
  inputs_refresh();
  { /* Apps opens on the first app of the Games rail */
    int i;

    for (i = 0; i < n_rails; i++)
      if (!strcasecmp(RAILS[i].name, "Games")) {
        apps_rail = i;
        apps_page = i / 3;
      }
  }
  ui_full_redraw();
  if (opt_intro && !intro_full && gfx_plane) {
    dirty_all();
    gfx_draw();
    scene_home(0);
    intro_cached = disp_boot_prepare();
    dirty_erase();
  }
}

/* for the simulation script: jump to a state directly */
void ui_debug_set(const char *what, int v) {
  if (!strcmp(what, "egg")) { /* --bench: About's swarm, at once */
    screen = S_SETTINGS;
    set_cat = C_ABOUT;
    set_in = 0;
    tr.on = 0;
    ui_full_redraw();
    egg_t0 = now_ms();
    return;
  }
  if (!strcmp(what, "playtest")) { /* luxmenud --play-test: the first playable
                                      file, as OK would */
    int i;

    media_scan();
    for (i = 0; i < MEDIA.n[MS_VIDEO]; i++)
      if (playable(&MEDIA.f[MS_VIDEO][i])) {
        go(S_MEDIA);
        med_src = MS_VIDEO;
        med_row[MS_VIDEO] = i;
        med_in = 1;
        fprintf(stderr, "luxmenu: play test: %s\n", MEDIA.f[MS_VIDEO][i].name);
        play_file(&MEDIA.f[MS_VIDEO][i]);
        return;
      }
    fprintf(stderr, "luxmenu: play test: nothing playable\n");
  }
  if (!strcmp(what, "media_rescan"))
    rescan_media();
  if (!strcmp(what, "pairwait")) { /* sim: the rotate helper runs on wall time;
                                      give it up to v ms to end */
    for (int i = 0; pair_child > 0 && i < v / 5; i++) {
      usleep(5000);
      pair_collect();
    }
  }
#ifdef LUXMENU_SIM
  if (!strcmp(what, "castpin") && cast_view) {
    snprintf(cast_bg_pin, sizeof(cast_bg_pin), "%u", (unsigned)v);
    crisp_due = 1;
  }
#endif
  if (!strcmp(what, "idle"))
    opt_idle_ms = v;
}

/* a command from /run/luxmenu.ctl while the menu itself is in front (an app's
 * are handled in app_launch): "launch <id>" as if chosen in Apps, "close" and
 * "home" = Home */
void ui_ctl(const char *cmd) {
  on_console = 0;
  if (!strcmp(cmd, "source") || !strcmp(cmd, "settings")) {
    system_panel(!strcmp(cmd, "source") ? K_SOURCE : K_SETTINGS, 0);
  } else if (!strncmp(cmd, "launch ", 7)) {
    if (!strcmp(cmd + 7, "hdmi")) {
      ctl_launch[0] = ctl_home = 0;
      source_drawer = qp_open = 0;
      return_receiver = NULL;
      go(S_HDMI);
      hdmi_auto_watch = 1;
      return;
    }
    if (!strcmp(cmd + 7, "youtube")) {
      ctl_launch[0] = ctl_home = 0;
      source_drawer = qp_open = 0;
      return_receiver = NULL;
      go(S_YOUTUBE);
      return;
    }
    const struct app *a = app_by_id(cmd + 7);

    if (!a || a->needs_missing || a->exec[0] == '@') {
      if (a && !strcmp(a->exec, "@ambient"))
        ambient_now();
      return;
    }
    ctl_launch[0] = ctl_home = 0;
    source_drawer = 0;
    return_receiver = NULL;
    run_app(a);
  } else if (!strcmp(cmd, "close") || !strcmp(cmd, "home")) {
    if (about_egg_on())
      egg_stop();
    qp_open = 0;
    go_home();
  }
}
