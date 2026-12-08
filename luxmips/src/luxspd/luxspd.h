/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd: Shattered Pixel Dungeon on the VF320 projector (LuxMIPS). The C side of the game's
 * libGDX backend; the Java side (java/lux, compiled to C by TeaVM) calls these functions
 * through LuxNative.java (@Import). Types as TeaVM passes them: int -> int32_t, long ->
 * int64_t, float -> float, Address -> void *.
 *
 *   ls_display.c  framebuffer mode + hardware scaler, present, stand-in display (PNG), timing
 *   ls_input.c    remote, USB keyboard/mouse, game controller, SSH terminal -> event queue
 *   ls_panel.c    LuxMIPS system panel (modal) and the on-screen key legend
 *   ls_gl.c       software renderer for the OpenGL ES 2.0 subset SPD uses (textured quads)
 *   ls_audio.c    sound effects (WAV) and music (Ogg, Tremor) mixed into `vf-play -`
 *   ls_stubs.c    what the game links against but never uses (ETC1 textures) */
#ifndef LUXSPD_H
#define LUXSPD_H
#include <stdint.h>

#define LS_NAME "luxspd"

/* ---- event queue (ls_poll): {type, code, value, extra} ---- */
enum {
	LS_EV_KEY = 1,		/* code: Linux key code, value 1/0/2, extra: character (US layout) or 0 */
	LS_EV_REMOTE,		/* code: RK_* (../luxgame.h), value 1 press / 0 release */
	LS_EV_MOUSE_MOVE,	/* code: dx, value: dy */
	LS_EV_MOUSE_BUTTON,	/* code: 0 left, 1 right, 2 middle; value: down */
	LS_EV_WHEEL,		/* value: steps (+ = away from the user) */
	LS_EV_PAD_BUTTON,	/* code: PB_*, value: down */
	LS_EV_PAD_AXIS,		/* code: 0 LX, 1 LY, 2 RX, 3 RY; value: -1000..1000 */
	LS_EV_PAD_CONNECT,	/* value: 1 connected / 0 unplugged */
	LS_EV_PANEL,		/* value 0: the system panel was open (game frozen meanwhile) */
	LS_EV_QUIT,		/* leave the game (system panel EXIT GAME, SIGTERM) */
};
enum { PB_CROSS, PB_CIRCLE, PB_SQUARE, PB_TRIANGLE, PB_L1, PB_R1, PB_L2, PB_R2, PB_OPTIONS, PB_CREATE, PB_PS, PB_TOUCH,
       PB_L3, PB_R3, PB_DUP, PB_DDOWN, PB_DLEFT, PB_DRIGHT, PB_N };
/* legend contexts (ls_context) */
enum { LS_CTX_WALK, LS_CTX_POINTER, LS_CTX_MENU };

/* ---- called from Java ---- */
int32_t ls_init(void);
int32_t ls_width(void);
int32_t ls_height(void);
int32_t ls_render_scale(void);
int32_t ls_present(void);
int32_t ls_poll(void *ev);
void ls_context(int32_t what, int32_t pad);
void ls_status(void *text);
void ls_shutdown(void);
void ls_exit(int32_t code);
int64_t ls_now_us(void);
void ls_sleep_us(int32_t us);
int32_t ls_rss_kb(void);
int32_t ls_c_heap_kb(void);
int32_t ls_getenv_int(void *name, int32_t dflt);
int32_t ls_getenv_buf(void *name, void *buf, int32_t cap);
void ls_shot(void *name);
void ls_urandom(void *buf, int32_t n);
void ls_bench_mark(int32_t what);
void ls_frame_mark(int what, int64_t now_us);	/* ls_frames.c: per-frame times */
void ls_frame_section(void *name);		/* prints the frame statistics since the last call */
void ls_frame_waited(int us);			/* ls_present waited this long for its refresh */
int32_t ls_idle_ms(void);			/* frame pacing: how long the loop may sleep now (0: unpaced) */
int32_t ls_last_present_us(void);
void ls_gl_report(int32_t frames);

int32_t sgl_gen_texture(void);
void sgl_delete_texture(int32_t id);
void sgl_bind_texture(int32_t id);
void sgl_tex_parameter(int32_t pname, int32_t value);
void sgl_tex_image(int32_t ifmt, int32_t w, int32_t h, int32_t fmt, int32_t type, void *pixels);
void sgl_tex_sub_image(int32_t x, int32_t y, int32_t w, int32_t h, int32_t fmt, int32_t type, void *pixels);
void sgl_pixel_store(int32_t pname, int32_t value);
int32_t sgl_gen_buffer(void);
void sgl_delete_buffer(int32_t id);
void sgl_bind_buffer(int32_t target, int32_t id);
void sgl_buffer_data(int32_t target, int32_t size, void *data);
void sgl_buffer_sub_data(int32_t target, int32_t offset, int32_t size, void *data);
void sgl_attrib_pointer(int32_t index, int32_t size, int32_t type, int32_t stride, void *ptr);
void sgl_attrib_offset(int32_t index, int32_t size, int32_t type, int32_t stride, int32_t offset);
void sgl_use_program(int32_t kind);
void sgl_uniform_matrix(int32_t which, void *m16);
void sgl_camera_ui(int32_t ui);		/* the camera just set is not the world's (Camera.main) */
void sgl_tex_ui(int32_t id);		/* this texture is a font page */
void sgl_uniform4(int32_t which, float x, float y, float z, float w);
void sgl_enable(int32_t cap, int32_t on);
void sgl_blend_func(int32_t src, int32_t dst);
void sgl_scissor(int32_t x, int32_t y, int32_t w, int32_t h);
void sgl_viewport(int32_t x, int32_t y, int32_t w, int32_t h);
void sgl_clear_color(float r, float g, float b, float a);
void sgl_clear(int32_t mask);
void sgl_draw_elements(int32_t mode, int32_t count, int32_t type, void *indices);
void sgl_draw_elements_offset(int32_t mode, int32_t count, int32_t type, int32_t offset);
void sgl_draw_arrays(int32_t mode, int32_t first, int32_t count);
void sgl_read_pixels(int32_t x, int32_t y, int32_t w, int32_t h, void *out);

int32_t ls_snd_load(void *path);
void ls_snd_free(int32_t id);
int32_t ls_snd_play(int32_t id, int32_t volume, int32_t pitch, int32_t pan, int32_t loop);
void ls_snd_stop(int32_t id, int32_t voice);
void ls_snd_set(int32_t voice, int32_t what, int32_t value);
int32_t ls_mus_open(void *path);
void ls_mus_close(int32_t id);
void ls_mus_ctl(int32_t id, int32_t op, int32_t arg);
int32_t ls_mus_get(int32_t id, int32_t what);

/* ---- between the C files ---- */
uint32_t ls_now_ms(void);
extern int ls_standin;			/* no projector framebuffer: frames stay in memory, PNGs on request */
extern int ls_fb_w, ls_fb_h;		/* the picture presented = the framebuffer mode */
extern int ls_game_w, ls_game_h, ls_rscale;	/* the screen the game lays out = world picture * ls_rscale */
extern uint16_t *ls_target;		/* what the renderer draws into now: RGB565, top-down, ls_tw per row */
extern int ls_tw, ls_th, ls_tscale;	/* its size, and game pixels per target pixel */
extern int ls_ui_pending;		/* the frame is still on the world target; the UI target comes next */
void ls_target_hi(void);		/* move the frame to the UI target (LUXSPD_UI, ls_display.c) */
/* draw what ls_gl.c keeps for the world target (in bands of rows); done(y0, y1) after each band
 * (rows y0..y1-1 final), or once for all rows when nothing was kept */
void ls_gl_flush(void (*done)(int y0, int y1));
void ls_display_restore(void);
void ls_display_flush(void);		/* the framebuffer as it is now (panel drawn over it) to the screen */
/* drawing into the framebuffer (panel, legend): panel orientation, top-left origin */
void ls_fb_fill(int x, int y, int w, int h, uint16_t c);
void ls_fb_dim(int x, int y, int w, int h);
void ls_fb_text(int x, int y, const char *t, uint16_t c);
int ls_fb_text_w(const char *t);

void ls_input_init(void);
void ls_input_close(void);
void ls_input_poll(void);		/* devices -> queue; may run the system panel (modal) */
int ls_input_help(void);		/* the legend key is held */
void ls_push_event(int type, int code, int value, int extra);

#define LS_PANEL_ITEMS	3		/* VOLUME, RESUME, EXIT GAME */
void ls_panel_draw(int sel, int level, int muted);
int ls_legend_visible(void);
void ls_legend_draw(void);		/* over the presented frame, when due */
void ls_legend_reset(void);
extern int ls_ctx, ls_ctx_pad;

void ls_audio_shutdown(void);
extern volatile int ls_quiet;		/* system panel open: the mixer is silent */

#define RGB565(r, g, b)	(uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3)

/* DRAM latency dominates on the VF320 (see ../luxcube/luxcube.h): prefetch reads, claim lines
 * that will be completely overwritten */
#ifdef __mips__
#define LS_PREFETCH(p)		__asm__ __volatile__("pref 0, 0(%0)" : : "r"(p))
#define LS_PREPARE_FOR_STORE(p)	__asm__ __volatile__("pref 30, 0(%0)" : : "r"(p) : "memory")	/* before its stores */
#else
#define LS_PREFETCH(p)		__builtin_prefetch(p)
#define LS_PREPARE_FOR_STORE(p)	((void)(p))
#endif

#endif
