/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: the home menu of LuxMIPS on the VF320 projector. Shared
 * declarations.
 *
 * Integer and fixed-point only: the MIPS 74Kc has no FPU (every float traps
 * into the kernel's emulator). Geometry that needs sub-pixel precision is in
 * 1/16 px ("F" units, F(2.2) = 35); F() of a constant is folded by the
 * compiler, never computed at run time. */
#ifndef LM_H
#define LM_H
#include <stddef.h>
#include <stdint.h>

#define SW 1280
#define SH 720
#define PW 640 /* soft layer (video plane) */
#define PH 360

#define F(v) ((int)((v) * 16 + ((v) >= 0 ? 0.5 : -0.5)))

typedef struct {
  int x0, y0, x1, y1;
} rect; /* x1, y1 exclusive */

/* palette of the design (docs/linux/ui/LUXMENU_DESIGN.md, section 6) */
#define C_INK 0xFFF0DA
#define C_BEAM 0xFFF4E4
#define C_LUX 0xFFD696
#define C_AMBER 0xF5A63C
#define C_DIM 0xBEAC94
#define C_MUTE 0x948572
#define C_LINE 0x463D33
#define C_WHITE 0xFFFFFF
#define C_CAST 0xFF6054
#define C_HDMI 0xFFBE5C
#define C_MEDIA 0x78E4A0
#define C_APPS 0x60AAFF
#define C_SET 0xAC7CFF
#define C_TERM 0x68D6CE
#define C_OK C_MEDIA
#define C_WARN C_CAST
#define C_CORE 0xFFF4E0

uint32_t mix(uint32_t a, uint32_t b, int t256); /* a + (b - a) * t / 256 */
uint32_t scale_rgb(uint32_t c,
                   int s256); /* min(255, c * s / 256) per channel */

/* ---------------------------------------------------------------- assets
 * (assets.c) */
struct glyph {
  uint32_t cp;
  int32_t adv;
  int16_t bx, by;
  uint16_t w, h;
  int32_t inkl, inkr;
  uint32_t off;
};
struct font {
  char name[24];
  int size, asc, desc, nglyph, nkern;
  const struct glyph *g;
  const uint32_t
      *kern; /* pairs: [2*i] = left<<16|right, [2*i+1] = k64 (signed) */
  const uint8_t *bits;
};
struct mask {
  int w, h, ox, oy;
  const uint8_t *a;
};
struct sprite {
  int w, h, ox, oy, adv;
  const uint32_t *px;
};
struct still {
  char name[24];
  const uint8_t *z;
  uint32_t zn, rawn;
  int lz;
}; /* compressed; see still_planes */
struct patch {
  int w, h, cx, cy;
  const int8_t *dy, *du, *dv;
};

int assets_load(const char *path);
const struct font *font_get(const char *name);
const struct mask *mask_get(const char *name);
const struct sprite *sprite_get(const char *name);
const struct still *still_get(const char *name);
int still_planes(const struct still *st, const uint8_t **y, const uint8_t **u,
                 const uint8_t **v);
void stills_drop(void);
int stills_prefetch(
    void); /* decode one more still in idle time; 1 = did work */
void gfx_release(void);
int gfx_reacquire(void);
const struct patch *patch_get(const char *name);
const struct mask *icon_get(const char *name, int s10,
                            int w10); /* scale and stroke x10 */
size_t assets_ram(void);
void assets_background(void); /* unpack the rest in a normal-priority thread */
int lz4_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);

/* ---------------------------------------------------------------- drawing
 * (gfx.c) */
enum {
  FN_CAPS,
  FN_S22,
  FN_S22B,
  FN_L24,
  FN_L24B,
  FN_R28,
  FN_R28B,
  FN_T36,
  FN_T36B,
  FN_H52,
  FN_C92,
  FN_C196,
  FN_M22,
  FN_M24,
  FN_COUNT
};
/* text flags */
#define T_LEFT 0
#define T_RIGHT 1
#define T_MID 2
#define T_INK 4   /* align on measured ink instead of the glyph origin */
#define T_TNUM 8  /* tabular figures */
#define T_CAPS 16 /* micro caps: upper case, +0.11 em tracking */
#define T_KEYS 32 /* key legend tracking (+0.08 em) */

extern uint32_t *cv; /* the graphics layer in RAM: premultiplied 0xAARRGGBB */
extern int
    gfx_plane; /* 1: soft layer on the video plane (erase = transparent) */

void gfx_init(void);
void gfx_clear_text_cache(void);
void gfx_cascade(int on, int out, int px, int py, int t, int start, int spread,
                 int fade); /* transitions */
void gfx_fade(int k256);    /* scale every alpha (overlays fading); 256 = off */
void gfx_exempt(
    int on); /* 1: the next primitives are not part of the cascade */
void gfx_grow(
    int g256); /* light paths drawn up to this fraction of their length */
void gfx_record(void); /* scene calls record bounding boxes + hashes */
void gfx_draw(void);   /* scene calls draw into the dirty rectangles */
void gfx_diff(
    void); /* dirty += items that differ between the last two records */
void gfx_swap(void); /* the new record becomes the old one */
void gfx_reset_record(
    void); /* forget the old record (next diff = everything) */

void dirty_add(int x0, int y0, int x1, int y1);
void dirty_all(void);
int dirty_save(rect *out); /* out: room for 48 */
void dirty_load(const rect *in, int n);
void dirty_clear(void);
int dirty_count(void);
const rect *dirty_rects(void);
void dirty_erase(void);
const uint8_t *gfx_tile_occ(void);
/* 16x16 tiles of the canvas that may be non-zero (plane mode) */ /* transparent
                                                                     (plane)
                                                                     or the
                                                                     soft
                                                                     picture
                                                                     (graphics-only)
                                                                   */
long dirty_area(void);

void g_rect(int x0, int y0, int x1, int y1, uint32_t c, int a);
void g_hgrad(int x0, int y0, int x1, int y1, uint32_t c, int amax, int ramp_x0,
             int ramp_w); /* smoothstep in x */
void g_line(const int *pts, int n, int w16, uint32_t c, int a,
            int cap); /* pts in 1/16 px */
void g_line2(int x0, int y0, int x1, int y1, int w16, uint32_t c, int a,
             int cap);
void g_gline(int x0, int y0, int x1, int y1, int w16, uint32_t c0, uint32_t c1,
             int a);
void g_swell(int ax, int ay, int bx, int by, int w16, uint32_t c, int a, int at,
             int hw); /* light along a line */
void g_lightpath(const int *pts, int n, int a);
void g_ring(int cx, int cy, int r16, int w16, uint32_t c, int a);
void g_arc(int cx, int cy, int r16, int w16, int frac4096, uint32_t c,
           int a); /* clockwise from 12 o'clock */
void g_disc(int cx, int cy, int r16, uint32_t c, int a);
void g_rrect(int x0, int y0, int x1, int y1, int rad, int w16, uint32_t c,
             int a); /* w16 = 0: filled */
void g_mask(const struct mask *m, int x, int y, uint32_t c,
            int a); /* x, y = anchor */
void g_icon(const char *name, int s10, int w10, int cx, int cy, uint32_t c,
            int a);
void g_photo(const uint32_t *pixels, int width, int height,
             unsigned generation);
void g_photo_zoom(const uint32_t *pixels, int width, int height, int bx0, int by0, int bx1, int by1,
		  int zoom, int cx, int cy, unsigned generation);
void g_photo_box(const uint32_t *pixels, int width, int height, int bx0,
                 int by0, int bx1, int by1, unsigned generation);
void g_photo_forget(void);
int sound_enhance_get(void);		/* Settings > Sound > Enhanced sound (/etc/luxaud.conf dsp) */
void sound_enhance_set(int on);	/* frees g_photo_zoom's pan cache */

#include "viz.h" /* the music player's picture, drawn into the video plane */
void g_sprite(const struct sprite *s, int x, int y, int a);
int g_key(const char *key, int x,
          int y); /* key legend at baseline y; returns its width */
int g_key64(const char *key, int x, int y);
int t_width64(int fn, const char *s, int flags);
void g_plate(int x0, int y0, int x1, int y1, uint32_t c, int amax, int fade);
void g_dashed(int x0, int x1, int y, uint32_t c, int w16, int a, int on,
              int off, int phase);
int g_text(int fn, int x, int y, const char *s, uint32_t c, int a,
           int flags); /* returns advance px */
/* Interpolate baseline-aligned glyph boxes from left-aligned to right-aligned
 * text (phase 0..4096). */
void g_text_morph(int left_font, int lx, int ly, int right_font, int rx, int ry,
                  const char *s, uint32_t colour, int alpha, int flags,
                  int phase);
int t_width(int fn, const char *s, int flags);
void t_fit(int fn, const char *s, int flags, int maxw, char *out,
           size_t cap); /* middle ellipsis; out must not be s */
int g_hints(const char *const *items, int n, int x,
            int y); /* "KEY", "label", ... */

/* ---------------------------------------------------------------- soft layer
 * (soft.c) */
void soft_init(void);
struct soft_anchor {
  int x, y, radius;
}; /* screen pixels */
int soft_fold(const char *home, struct soft_anchor start,
              struct soft_anchor end, int node_x, int phase);
int disp_fold_supported(void);
int disp_fold_page(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                   unsigned shift);
void soft_set(const char *still); /* the next soft picture */
void soft_add_patch(const char *patch, int cx, int cy); /* plane px */
void soft_inherit(const uint8_t *yp,
                  const uint8_t *cp); /* tiled plane memory -> shown */
void soft_start_from(
    const char *still); /* shown = the still's background colour (boot intro) */
void soft_start_bg(const char *still);
void soft_wipe(int x0, int x1);
int soft_commit(
    int fade_ms,
    int delay_ms);   /* show it: plane = write, cross-fading over fade_ms; */
int soft_step(void); /* graphics-only = dirty bands. One fade frame */
int soft_fading(void);
void soft_rgb(
    rect r); /* graphics-only erase: the soft picture, scaled 2x, into cv */
enum { DRIFT_OFF, DRIFT_MENU, DRIFT_SETTINGS };
void soft_drift(
    int style); /* ember drift behind this screen (plane mode, opt_drift) */
int soft_drift_due(void); /* ms to the next drift frame, -1 = none */
void soft_drift_tick(void);
void soft_drift_hold(int busy); /* 1: animating, postpone drift updates */
extern int opt_drift, opt_drift_ms;
void soft_force(void);
void soft_rewrite(void); /* next commit rewrites everything */
const uint8_t *soft_frame_y(void);
const uint8_t *soft_frame_u(void);
const uint8_t *soft_frame_v(void);
void yuv_to_rgb_row(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                    int x0, int x1, int sy, uint32_t *out);

/* ---------------------------------------------------------------- display
 * (disp_dev.c / disp_sim.c) */
int disp_boot_prepare(void);
void disp_boot_overlay(int alpha, int force);
void disp_boot_end(void);
int disp_open(int want_plane); /* 1 = plane mode, 0 = graphics-only */
void disp_close(void);
void disp_present(void); /* dirty rects of cv -> framebuffer (bottom-up rows) */
void disp_defer_present(
    int on); /* 1: queue dirty rects until disp_flush_present() at vsync */
void disp_flush_present(void);
int disp_has_pending_present(void);
int disp_plane_begin(void); /* buffer to write (-1: none now) */
void disp_plane_y(int k, int r, int mb0, int mb1,
                  const uint8_t *src); /* row r, macroblocks [mb0, mb1) */
void disp_plane_c(int k, int r, int mb0, int mb1, const uint8_t *u,
                  const uint8_t *v);
void disp_plane_end(int k); /* flip to it */
void disp_plane_off(void);
void disp_plane_on(void);
int disp_release(
    void); /* before an app: plane off, framebuffer as the console wants it */
int disp_reclaim(void);   /* after it: our mode back, full redraw follows */
void disp_console_reset(
    void); /* an app has ended: text mode for a console it left in graphics */
int disp_console(int on); /* switch to the text console (tty1) and back */
int disp_poll_vt(void);
int disp_poll_vt_pending(void); /* a VT switch signal came */
int disp_frame_wait(
    const int *fds,
    int n); /* sleep to the next frame start; 1 = input came first */
int disp_foreground(void);
void disp_memlock(int on); /* lock=1: keep the menu in RAM while it is in front
                              (not in swap) */
extern int opt_lock;
long disp_bytes(void); /* bytes written to the framebuffer so far */
long disp_plane_bytes(void);
void disp_shot(const char *path);
void disp_fatal_handlers(void); /* sim: PNG of what the panel shows */

/* ---------------------------------------------------------------- time */
uint32_t now_us(void);
uint32_t frame_us(
    void); /* frozen frame timestamp in us (vsync-edge locked when pacing) */
uint32_t now_ms(void); /* monotonic (simulated time in the host build) */
void time_freeze(
    int on); /* 1: frame_us()/now_ms() stay at this moment (one frame) */
void sleep_until(uint32_t t, int input_fd_wait);

/* ---------------------------------------------------------------- input
 * (input.c) */
enum {
  K_NONE,
  K_UP,
  K_DOWN,
  K_LEFT,
  K_RIGHT,
  K_OK,
  K_BACK,
  K_MENU,
  K_HOME,
  K_PLAY,
  K_VOLUP,
  K_VOLDOWN,
  K_MUTE,
  K_POWER,
  K_PTR,
  K_SOURCE,
  K_SETTINGS,
  K_COUNT
};
/* value: 1 down, 2 repeat, 0 up; remote: 1 IR remote, 2 gamepad, 3 pointer
 * (mouse, phone touchpad), 0 keyboard; K_PTR: pointer motion dx, dy (device
 * units) */
struct key_ev {
  int key, value;
  int remote;
  uint32_t t;
  int dx, dy;
  int raw;
};
int input_open(void);
void input_grab(int on);
int input_fds(int *fds, int max);
int input_read(struct key_ev *ev); /* 1 = event; 0 = none pending */
int input_active(void);            /* a stick is held: keep the frames coming */
int input_is_dev(int fd);
int input_pending(
    void); /* read the devices: 1 = a key or pointer event is queued */
void input_pad_remote(
    int key,
    int value); /* the pad as the IR remote for apps ("LuxPad remote") */
void input_pad_keys(int key, int value,
                    int console); /* console: OK = Enter, BACK = Esc */
void input_flush(void);
void input_rescan(void);
void input_app_mode(int on);
void input_app_release(void);
void input_app_forward(const struct key_ev *ev);
void sim_ptr(int dx, int dy, uint32_t t); /* simulation: queue a pointer move */
const char *key_name(int k);

/* ---------------------------------------------------------------- system facts
 * (sys.c) */
enum boot_query_state { BOOT_UNKNOWN, BOOT_READING, BOOT_READY, BOOT_FAILED };
struct boot_info {
  char mode[24], next[24], current_version[48], previous_version[48];
  int current_ok, previous_ok;
  enum boot_query_state state;
};
struct sysinfo_lm {
  char ssid[40], ip[20], kernel[64], cpu[40], mem[40], swap[40], uptime[40],
      loader[48], release[48], build[48], packages[24], hostname[32],
      gateway[20], ifname[16], signal[24];
  int have_wifi, have_ip, rssi, clock_ok, hh, mm, mhz;
  char date[96], clock[8]; /* date: Thai and Arabic ones take up to ~80 bytes */
  char cast_state[16], cast_web[80], cast_qr[112];
  unsigned cast_latency;
  struct boot_info boot;
  int vol, muted;
};
extern struct sysinfo_lm SI;
int sys_cast_latency(int delta);
void sys_poll_fast(
    int quiet); /* clock, Wi-Fi, IP: every few seconds (Wi-Fi when quiet) */
void sys_poll_slow(void);      /* memory, uptime, About; time zone changes */
void sys_tz(const char *conf); /* at start: tz= from luxmenu.conf or "" */
extern int sys_volume_dry;
enum menu_sound { SOUND_INTRO, SOUND_CLICK, SOUND_EGG, SOUND_COUNT };
int sys_play(enum menu_sound sound,
             const char *wav); /* vf-play in the background; pid or 0 */
void sys_stop_sound(enum menu_sound sound);
int sys_collect_boot(void);
void sys_read_boot(void); /* vf-boot status (mounts VFBOOT) */
int sys_run(const char *const argv[], char *out,
            size_t cap);             /* fork/exec/wait, stdout+stderr */
const char *sys_path(const char *p); /* host build: under the simulation root */
int sys_volume_key(int key); /* K_VOLUP, K_VOLDOWN or K_MUTE; returns whether the level or mute changed */
void sys_time(int *wday, int *mday, int *mon, int *year, int *hh, int *mm);

/* ---------------------------------------------------------------- apps and
 * media (apps.c) */
#define MAX_APPS 48
struct app {
  /* exec: a shell command; the game launcher's holds three quoted paths
   * (games_build_app) */
  char name[96], comment[256], exec[1024], category[32], icon[24], needs[160],
      file[64];
  const char *media_arg; /* selected file, passed as a single argv entry to the
                            player */
  const char *extra_arg; /* optional second argument after media_arg */
  int remote, leave_hold, needs_missing,
      internal; /* leave_hold: 1 hold BACK, 2 hold MENU (panel) */
  int pad;      /* Pad=yes: reads the gamepad itself (Games by default) */
};
extern struct app APPS[MAX_APPS];
extern int n_apps;
struct rail {
  char name[32];
  int idx[MAX_APPS];
  int n;
  int pos, off;
};
extern struct rail RAILS[16];
extern int n_rails;
void apps_scan(const char *lang);
/* a date in the current language from a catalog pattern such as I("date.home") (sys.c) */
void date_text(char *out, size_t cap, const char *pat, int wday, int mday, int mon, int year);
/* a .app entry's Name[loc]= for the language lang: 2 the same code, 1 the base language, 0 another */
int app_lang_rank(const char *loc, const char *lang);
int app_launch(const struct app *a); /* blocks until the app ends; 0 ok */

enum { MS_VIDEO, MS_MUSIC, MS_PHOTO, MS_FOLDER, MS_COUNT };
struct mfile {
  char *name, *dir;
  long long size;
  long mtime;
  int kind, root;
};
struct media {
  struct mfile *f[MS_COUNT];
  int n[MS_COUNT], cap[MS_COUNT];
  int have_storage, scanned;
  long long total_bytes;
};
extern struct media MEDIA;
void media_scan(void);
void media_path(const struct mfile *m, char *out,
                size_t cap); /* absolute path */

/* ---------------------------------------------------------------- the menu
 * (ui.c) */
void ui_init(void);
void ui_cast_shutdown(void);
void ui_key(const struct key_ev *ev);
int ui_tick(
    void); /* animations and timers; returns ms until the next deadline */
int ui_can_prefetch(void);
void ui_frame(void); /* record, diff, draw, present */
/* per-phase frame times in us: 0 soft (commit, fade, drift), 1 record+diff, 2
 * erase, 3 draw, 4 present (copy + cache flush), 5 whole frame */
struct ui_prof {
  uint32_t sum[6], max[6], n;
};
extern struct ui_prof prof;
void ui_full_redraw(void);
void ui_suspend(int on);
int ui_is_suspended(void);
int ui_in_intro(void);
int ui_in_transition(void);
int ui_on_console(void); /* the Console app has the screen (tty1) */
void ui_ctl(
    const char *cmd); /* a line from /run/luxmenu.ctl, the menu in front */
int ui_laser_ctl(
    const char *cmd); /* "laser X Y", "laser off", "pointer center" from the FIFO
                         (never through ui_ctl()): 1 = it was one of them */
void front_write(const char *state, const struct app *a,
                 int pid); /* /run/luxmenu.front */
int ctl_fd(void);          /* /run/luxmenu.ctl, created when missing; -1 */
int ctl_read(char *out, size_t cap);         /* the next command line, or 0 */
const struct app *app_by_id(const char *id); /* "doom2" = doom2.app */
extern char ctl_launch[64];
void ui_quick_draw(int selected);
int ui_quick_key(int *selected, int key);
int app_console_key(int key, int value);
int app_console_wait(void);
void app_console_close(void);
int app_cast_key(int key, int value);   /* a Cast-page receiver playing in the background: its panel */
int app_cast_wait(void);
void app_cast_close(void);
void ui_fade_black(void);               /* the picture dark now; the next menu frame fades it in */
int ui_cast_playing(void);
void ui_console_destination(int key, int selection);
void ui_volume_draw(void);
void ui_volume_change(int key);
void ui_game_key_hint(int pane);
void ui_app_source_draw(int current, int selected);
int disp_app_begin(void);
void disp_app_compose(int pane, int hud);
int disp_app_layered(void); /* 1: the overlays are on the second hardware layer; an app cannot draw over them */
void disp_app_end(void);
void ui_app_settings_begin(void);
void ui_app_settings_end(void);
void ui_app_settings_draw(void);
int ui_app_settings_tick(int *redraw);
int ui_app_settings_key(const struct key_ev *ev);
int disp_app_full(int enable);
void disp_hdmi_overlay(int visible);
extern int ctl_system_key, ctl_source_choice;
extern int ctl_home; /* the boot intro (or its morph into Home) is playing */
extern int opt_intro;
extern int opt_firstrun;
void ui_resume_home(void);
void ui_crisp_redraw(void);
void ui_debug_set(const char *what, int v);
extern int ui_quit;
extern long stat_frames, stat_bytes_key, stat_touch, stat_erase;
extern long stat_scenes; /* crisp passes: the scene recorded and diffed (presented or not) */
extern int opt_verbose, opt_idle_ms, opt_sim, opt_morph;
extern char opt_lang[16], opt_lang_cli[16];
#endif
