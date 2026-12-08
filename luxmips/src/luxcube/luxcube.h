/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube: ClassiCube on the VF320 projector (LuxMIPS). Internal interfaces between the
 * platform files: lc_window.c (display, legend, ClassiCube window API), lc_input.c (remote,
 * keyboard, mouse, SSH terminal, test scripts), lc_bench.c (benchmark, autosave, memory),
 * lc_audio.c (sound effects -> vf-play), lc_gfx.c (fixed-point software renderer). */
#ifndef LUXCUBE_H
#define LUXCUBE_H
#include <stdint.h>

#define LC_NAME "luxcube"

#include <time.h>

uint32_t lc_now_ms(void);
uint64_t lc_now_us(void);

/* the libc symbol behind clock_gettime(), wrapped by the build (see lc_window.c) */
#if defined _REDIR_TIME64 && _REDIR_TIME64
#define LC_CLOCK_SYMBOL "__clock_gettime64"
#else
#define LC_CLOCK_SYMBOL "clock_gettime"
#endif
int lc_real_clock_gettime(clockid_t id, struct timespec *t) __asm__("__real_" LC_CLOCK_SYMBOL);

/* ---- display (lc_window.c) ---- */
extern int lc_standin;			/* 1 = no projector framebuffer: frames stay in memory, PNGs on request */
extern const char *lc_shot_dir;		/* where lc_shot() writes */
void lc_shot(const char *name);		/* write the next presented frame as <dir>/<name>.png */
void lc_display_restore(void);		/* mode, scaler, cache flag, console: safe to call twice */
void lc_display_flush(void);		/* write the cache back (and a pending shot) outside a frame */
void lc_status(const char *text);	/* short message in the right bar ("SAVING"), NULL clears */
#define LC_PANEL_ITEMS	5			/* VOLUME, SCREEN, RESOLUTION, RESUME, EXIT GAME */
void lc_panel_draw(int sel, int level, int muted);	/* system panel over the frozen picture */
int lc_display_wide(void);		/* layout: 1 wide, 0 classic */
int lc_display_res(void);		/* framebuffer height: 180, 216, 243, 270, 360 */
void lc_display_set(int wide, int res);	/* switch at run time (saved in options.txt) */
/* lc_window.c: the framebuffer memory beyond the largest frame, mapped cached (shared with the
 * second CPU); NULL off the projector. lc_gfx.c: give the second CPU back (at exit). */
void *lc_fb_tail(uint32_t *phys, uint32_t *len);
void lc_fb_tail_release(void);
void lc_gfx_scpu_stop(void);
void lc_panel_closed(void);
void lc_clock_pause(int paused);	/* stops the game's monotonic clock (system panel) */
void lc_request_close(void);		/* leave the game loop (lc_quit calls it after the autosave) */

/* ---- input (lc_input.c) ---- */
enum lc_mode { LC_WALK, LC_LOOK };
void lc_input_init(void);		/* after the game's options are loaded */
void lc_input_pads(void);		/* registers the remote as ClassiCube gamepad 0 */
void lc_input_poll(float delta);	/* every frame, from Window_ProcessEvents (blocks while the panel is open) */
void lc_input_close(void);
int lc_input_mode(void);
int lc_input_pad(void);			/* a controller is attached and was used last */
int lc_input_keyboard(void);		/* a USB keyboard is attached */
void lc_input_raw(float *dx, float *dy);	/* camera delta accumulated for this frame */
int lc_input_menu(void);		/* 0 playing, 1 a ClassiCube menu/picker has the input, 2 system panel */
int lc_input_help(void);		/* the help key is held (long INPUT, controller touchpad) */
extern volatile int lc_quiet;		/* panel or ClassiCube menu open: the mixer stays silent */

/* ---- benchmark, autosave, memory (lc_bench.c) ---- */
enum lc_mark { LC_MARK_FRAME, LC_MARK_RENDER, LC_MARK_PRESENT, LC_MARK_PRESENTED };
void lc_mark(int what);			/* frame timing points (cheap when not benchmarking) */
void lc_bench_init(void);
void lc_bench_tick(void);		/* every frame */
int lc_bench_active(void);
void lc_quit(int save);			/* leave the game (save = write the autosave map first) */
int lc_save_world(const char *path);
void lc_memory_report(const char *when);

/* ---- memory hints ----
 * DRAM latency dominates on the VF320: a plain sequential read gets ~147 MB/s, the same read
 * with "pref 0" 128..256 bytes ahead ~520 MB/s (several misses in flight). "pref 30" claims a
 * line that will be completely overwritten without reading it (writes 4-6x faster). Measured
 * on the 74Kc at 1008 MHz. Prefetches never fault; outside MIPS they are compiler hints. */
#ifdef __mips__
#define LC_PREFETCH(p)		__asm__ __volatile__("pref 0, 0(%0)" : : "r"(p))
#define LC_PREPARE_FOR_STORE(p)	__asm__ __volatile__("pref 30, 0(%0)" : : "r"(p))
#else
#define LC_PREFETCH(p)		__builtin_prefetch(p)
#define LC_PREPARE_FOR_STORE(p)	((void)(p))
#endif

/* ---- per-stage cycle profile (profiling build luxcube-prof: -DLC_PROF) ---- */
enum lc_prof {
	LC_P_CLEAR, LC_P_UNLOCK, LC_P_XFORM, LC_P_SETUP, LC_P_SPAN_ATEST, LC_P_SPAN_OPAQUE, LC_P_SPAN_BLEND,
	LC_P_SPAN_DEPTH, LC_P_SPAN_GENERIC, LC_P_2D, LC_P_CONVERT, LC_P_FLUSH, LC_P_N,
	LC_C_QUADS = LC_P_N, LC_C_POLYS, LC_C_SPANS, LC_C_PIXELS, LC_C_CULLED, LC_PC_N
};
#ifdef LC_PROF
extern uint64_t lc_prof[LC_PC_N];
/* the 74Kc's cycle counter (CPU clock / 2), readable from user mode on this kernel */
static inline uint32_t lc_cc(void)
{
#ifdef __mips__
	uint32_t v;

	__asm__ __volatile__(".set push\n.set mips32r2\nrdhwr %0, $2\n.set pop" : "=r"(v));
	return v;
#else
	return (uint32_t)lc_now_us();
#endif
}
#define PROF_T(v)		uint32_t v = lc_cc()
#define PROF_ADD(cat, v)	(lc_prof[cat] += (uint32_t)(lc_cc() - (v)))
#define PROF_COUNT(cat, n)	(lc_prof[cat] += (uint64_t)(n))
#else
#define PROF_T(v)		do { } while (0)
#define PROF_ADD(cat, v)	do { } while (0)
#define PROF_COUNT(cat, n)	do { } while (0)
#endif

/* ---- sound (lc_audio.c) ---- */
void lc_audio_shutdown(void);

#endif
