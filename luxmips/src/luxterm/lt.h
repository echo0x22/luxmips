/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxTerm: SSH sessions mirrored on the wall (design docs/linux/ui/LUXMENU_DESIGN.md 9.6).
 * Shared declarations of luxtermd and its host simulation. Integer only: the 74Kc has no FPU. */
#ifndef LT_H
#define LT_H
#include <stddef.h>
#include <stdint.h>

#define SW 1280
#define SH 720

/* ---------------------------------------------------------------- colours (opaque 0xAARRGGBB) */
#define RGB(r, g, b)	(0xFF000000u | (uint32_t)(r) << 16 | (uint32_t)(g) << 8 | (uint32_t)(b))
#define C_INK		RGB(255, 240, 218)
#define C_BEAM		RGB(255, 244, 228)
#define C_LUX		RGB(255, 214, 150)
#define C_AMBER		RGB(245, 166, 60)
#define C_DIM		RGB(190, 172, 148)
#define C_MUTE		RGB(148, 133, 114)
#define C_LINE		RGB(70, 61, 51)
#define C_TERM		RGB(104, 214, 206)	/* the Terminal's wavelength */
#define C_OK		RGB(120, 228, 160)
#define C_QRL		RGB(196, 186, 170)	/* the one light surface */
#define C_QRD		RGB(10, 9, 8)
#define C_CORE		RGB(255, 244, 224)
#define C_BOX		RGB(100, 89, 75)	/* mix(LINE, DIM, .25): the command box */
#define C_TRACK		RGB(112, 100, 85)	/* mix(LINE, DIM, .35): leave bar track */
#define C_HINTBOX	RGB(106, 94, 80)	/* mix(LINE, DIM, .30) */
#define AE_BG		RGB(12, 14, 16)		/* Ashen Ember */
#define AE_FG		RGB(245, 243, 239)
#define AE_FGI		RGB(250, 248, 244)
#define AE_FGF		RGB(232, 229, 224)
extern const uint32_t AE_N[8], AE_I[8], AE_F[8];

/* fixed point: 1/16 px. Only with literal arguments (folded at compile time). */
#define F(v)		((int)((v) * 16 + ((v) < 0 ? -0.5 : 0.5)))

/* ---------------------------------------------------------------- assets (luxterm.dat) */
struct uiglyph { uint32_t cp; int16_t adv; uint8_t w, h; int8_t left, top; uint16_t pad; uint32_t off; };
struct uikern { uint16_t a, b; int16_t k; uint16_t pad; };
struct uifont {
	int px, ng, nk, asc;
	const struct uiglyph *g;
	const struct uikern *k;
	const uint8_t *base;
	int16_t lut[0x460];		/* codepoint -> glyph, -1 */
};
struct tatlas {
	int cw, ch, ng, base;
	const uint32_t *cps;
	const uint8_t *reg, *bold;
	int16_t lut[0x460];
};
extern struct uifont FONT_CAPS, FONT_22, FONT_22B, FONT_24, FONT_CLOCK, FONT_TITLE, FONT_HERO, FONT_M22, FONT_M24;
extern struct tatlas ATL_L, ATL_M;
extern const uint8_t *SOFT;		/* 640x360 RGB */
extern int SOFT_W, SOFT_H;
extern const uint8_t *WIFI;
extern int WIFI_W, WIFI_H, WIFI_X, WIFI_Y;
extern const uint16_t *RAMP24, *RAMP22;	/* blurred step, 12 bit, index d + 128 */
extern const uint8_t *PLATE_V;		/* 40 rows */
int assets_load(const char *path);
const struct uiglyph *ui_glyph(const struct uifont *f, uint32_t cp, int *idx);
int tat_index(const struct tatlas *a, uint32_t cp);

/* ---------------------------------------------------------------- canvas */
extern uint32_t *fbrow[SH];		/* screen row y -> framebuffer row (bottom-up on the device) */
struct rect { int x0, y0, x1, y1; };
extern struct rect clip;
extern struct rect ovl[4];		/* boxes over the cells (wall.c): the cells under them are not painted */
extern int novl;
extern int touch_y0, touch_y1;		/* screen rows written since the last flush */
extern int touch_guard_y, touch_guard_hit;	/* set when rows below touch_guard_y are written (keyboard.c) */
static inline void touch(int y0, int y1)
{
	if (y0 < touch_y0) touch_y0 = y0;
	if (y1 > touch_y1) touch_y1 = y1;
	if (y1 > touch_guard_y) touch_guard_hit = 1;
}
void clip_set(int x0, int y0, int x1, int y1);
void clip_all(void);
static inline int clip_hits(int x0, int y0, int x1, int y1)
{
	return x0 < clip.x1 && x1 > clip.x0 && y0 < clip.y1 && y1 > clip.y0;
}

static inline uint32_t blend(uint32_t d, uint32_t s, unsigned a)	/* a 0..256 */
{
	uint32_t rb = ((s & 0xFF00FFu) * a + (d & 0xFF00FFu) * (256 - a)) >> 8;
	uint32_t g = ((s & 0x00FF00u) * a + (d & 0x00FF00u) * (256 - a)) >> 8;

	return 0xFF000000u | (rb & 0xFF00FFu) | (g & 0x00FF00u);
}
/* floor(sqrt(v)), bit by bit. Not "inline": the compiler decides as for any static function
 * (an inline hint changes how gfx.c's strokes are compiled). */
static __attribute__((unused)) unsigned isqrt(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;

	while (b > v) b >>= 2;
	while (b) {
		if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
		b >>= 2;
	}
	return r;
}
static inline unsigned mul255(unsigned a, unsigned b)		/* (a*b)/255, rounded */
{
	unsigned t = a * b + 128;

	return (t + (t >> 8)) >> 8;
}
static inline void pix(int x, int y, uint32_t c, unsigned a255)
{
	uint32_t *p = fbrow[y] + x;

	if (a255 >= 255)
		*p = c;
	else if (a255)
		*p = blend(*p, c, a255 + (a255 >> 7));
}

/* primitives: coordinates in the generator's space, 1/16 px (F()); alpha 0..255 */
void p_fill(int x0, int y0, int x1, int y1, uint32_t c);			/* whole px */
void p_disc(int cx, int cy, int r, uint32_t c, int a);
void p_ring(int cx, int cy, int r, int w, uint32_t c, int a);		/* PIL: stroke inside r */
void p_hline(int xa, int xb, int y, int w, int caps, uint32_t c, int a);
void p_rrect(int x0, int y0, int x1, int y1, int rad, int w, uint32_t c, int a);	/* w = 0: filled */
void p_mask(const uint8_t *m, int w, int h, int x, int y, uint32_t c, int a);	/* whole px */
void p_lightpath(int xa, int xb, int y, int a);					/* the focus beam */
void p_plate(int x0, int y0, int x1, int y1, uint32_t c, int amax, int fade);	/* whole px */
struct rect rrect_box(int x0, int y0, int x1, int y1);			/* what p_rrect() may write */
struct rect disc_box(int cx, int cy, int r);				/* what p_disc() may write */

/* text (whole-pixel origins, baseline y); widths in px */
#define TR_CAPS		(1.98)		/* 18 px caps: +0.11 em */
#define TR_KEY		(1.44)		/* key legends: +0.08 em */
int text_w(const struct uifont *f, const char *s, int track16);
int text(const struct uifont *f, int x, int y, const char *s, uint32_t c, int a, int track16);
int text_r(const struct uifont *f, int xr, int y, const char *s, uint32_t c, int a, int track16);
int text_ink_l(const struct uifont *f, const char *s);
int text_fit(const struct uifont *f, const char *s, int maxw, char *out, size_t cap);
struct rect text_box(const struct uifont *f, int x, int y, const char *s);	/* its ink (x1 < x0: none) */
uint32_t utf8_next(const char **s);

/* background: what lies under everything (opaque) */
enum { BG_FLAT, BG_WAIT, BG_PANES };
struct softbox { int x0, y0, x1, y1; const uint16_t *ramp; int r, g, b, ycut; };	/* colour Q8; ycut: 0 or nothing below */
void bg_set(int kind, const struct softbox *boxes, int n);
const uint32_t *bg_row(int y);
void bg_fill(int x0, int y0, int x1, int y1);
void bg_fill_except(const struct rect *holes, int n);

/* ---------------------------------------------------------------- terminal emulator */
#define AT_BOLD		1
#define AT_FAINT	2
#define AT_INV		4
#define AT_UL		8
#define AT_WIDE2	16		/* right half of a wide character */
#define AT_HIDDEN	32
#define COL_DEF		16
struct cell { uint32_t ch; uint8_t fg, bg, at, ex; };

struct emu {
	int cols, rows;
	struct cell *mem[2], **row[2];
	int alt;
	int cx, cy, wrapnext;
	struct cell pen;
	int top, bot, origin, autowrap, insert, cursor_on;
	struct { int cx, cy, wrapnext, origin; struct cell pen; uint8_t cs[2], gl; } sv[2];
	uint8_t cs[2], gl;
	uint8_t *tabs;
	int st, par[16], npar, priv, inter;
	uint32_t u8, lastch;
	int u8n;
	uint32_t gen, bells;
	int scrolled;			/* scrolled since the screen was last cleared */
};
struct emu *emu_new(int cols, int rows);
void emu_free(struct emu *e);
struct emu *emu_snapshot(struct emu *e);
void emu_resize(struct emu *e, int cols, int rows);
void emu_feed(struct emu *e, const uint8_t *p, size_t n);
static inline struct cell *emu_line(struct emu *e, int y) { return e->row[e->alt][y]; }

/* ---------------------------------------------------------------- cell painting */
struct view {			/* a pane's cell area on the wall */
	int gx, gy, cw, ch, cols, rows;	/* grid origin (px), cell, visible grid */
	int r0;				/* first emulator row shown (strip panes: a window) */
	int cursor;			/* 0 none, 1 solid, 2 hollow */
	int fade;			/* cells faded out at the right edge (strip) */
	const struct tatlas *atl;
	struct cell *shadow;		/* what is on the wall, cols x rows; ch = ~0: unknown */
};
void view_invalidate(struct view *v);
void view_invalidate_rect(struct view *v, int x0, int y0, int x1, int y1);
int view_row_diff(struct view *v, struct emu *e, int r, int *c0, int *c1);
void view_paint_row(struct view *v, struct emu *e, int r, int c0, int c1);

/* ---------------------------------------------------------------- time */
uint32_t now_ms(void);
uint32_t now_us(void);
uint32_t cpu_us(void);			/* this thread's CPU time: the paint budget */

/* ---------------------------------------------------------------- the waiting screen's light (anim.c) */
struct anim_card { int x, y, size, mod, off, n; const uint8_t *bits; uint32_t light, dark; };
void anim_wait_snapshot(const struct anim_card *c, uint32_t now);
int anim_wait_frame(uint32_t now);
void anim_wait_free(void);
int anim_sin(int phase256);		/* -32767..32767 */

/* ---------------------------------------------------------------- the wall (wall.c) */
#define MAXS		8
enum { K_NONE, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_HOME, K_PLAY, K_MENU, K_VOL };
struct facts { char ip[48], ssid[64], host[64], fp[96], clock[8]; };
extern struct facts FACTS;
int wall_init(void);
int wall_sess_new(const char *from, const char *user, int lc, int lr, int *cols, int *rows);
void wall_sess_output(int id, const uint8_t *p, size_t n);
void wall_sess_key(int id);
void wall_sess_resized(int id, int cols, int rows);
void wall_sess_end(int id);
int wall_count(void);
void wall_show(void);
void wall_hide(void);
int wall_shown(void);
void wall_key(int key, int value, uint32_t t);		/* value: 1 down, 0 up, 2 repeat */
int wall_tick(uint32_t now);				/* ms until the next deadline, -1 none */
void wall_paint(int force_full);
int wall_leave_requested(void);
/* the docked keyboard (keyboard.c): kb_draw() recorded, the band kept drawn off screen, and only
 * what changed drawn and copied. how: KBD_KEYS (a key, the band on screen is the last one drawn),
 * KBD_BAND (the whole band onto the screen), KBD_FRAME (onto a full frame drawn off screen) */
struct keyboard;
enum { KBD_KEYS, KBD_BAND, KBD_FRAME };
void kb_draw_docked(const struct keyboard *kb, const char *submit, const char *message, int how);
void kb_docked_free(void);
void wall_damage(int x0, int y0, int x1, int y1);
void wall_facts_changed(void);
void wall_status(char *out, size_t cap);
void wall_debug(int id, int minutes, int typed_ago_ms, int out_ago_ms);
void wall_debug_focus(int id);
/* provided by the program around the wall */
void host_send_size(int id, int cols, int rows);
void facts_refresh(struct facts *f);
extern long stat_paints, stat_paint_us, stat_cells, stat_bytes, stat_chrome_us, stat_full, stat_dmg;
extern long stat_anim_frames, stat_anim_us;
extern uint32_t stat_max_paint_us;

/* ---------------------------------------------------------------- the screen (disp_dev.c on the projector, disp_sim.c on the host) */
extern char disp_err[128];		/* why disp_show() failed */
int disp_show(void);
void disp_hide(void);
int disp_vt_signal(int sig);		/* 1: repaint everything */
void disp_fatal_handlers(void);
void disp_flush(void);
int disp_fg(void);
void disp_full_begin(void);	/* a full frame: drawn off screen ... */
void disp_full_end(void);	/* ... and shown in one copy */
void disp_area_begin(void);	/* rows drawn off screen ... */
void disp_area_end(int y0, int y1);	/* ... and rows y0..y1 copied */
/* disp_sim.c only */
void disp_sim_open(void);
int disp_shot(const char *path);
void sim_clock_advance(uint32_t ms);
extern long sim_flush_bytes;

#endif
