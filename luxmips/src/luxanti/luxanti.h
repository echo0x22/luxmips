/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: Luanti (Minetest) on the VF320 projector (LuxMIPS). Interfaces between the platform
 * files: la_fb.cpp (framebuffer, legend bars, system panel drawing, screenshots), la_device.cpp
 * (IrrlichtMt device: run loop, cursor, clock), la_input.cpp (remote, controller, keyboard,
 * mouse, SSH terminal, test scripts), la_driver.cpp (fixed-point software video driver),
 * la_sound.cpp (sound effects -> vf-play), la_bench.cpp (benchmark mode, memory accounting). */
#ifndef LUXANTI_H
#define LUXANTI_H
#include <stdint.h>
#include <time.h>

#define LA_NAME "luxanti"

uint32_t la_now_ms(void);		/* real monotonic time (never paused) */
uint64_t la_now_us(void);

/* the libc symbol behind clock_gettime(), wrapped by the build (see la_device.cpp) */
#if defined _REDIR_TIME64 && _REDIR_TIME64
#define LA_CLOCK_SYMBOL "__clock_gettime64"
#else
#define LA_CLOCK_SYMBOL "clock_gettime"
#endif
extern "C" int la_real_clock_gettime(clockid_t id, struct timespec *t) __asm__("__real_" LA_CLOCK_SYMBOL);
void la_clock_pause(int paused);	/* stops the game's monotonic clock (system panel) */

/* ---- display (la_fb.cpp) ---- */
extern int la_standin;			/* 1 = no projector framebuffer: frames stay in memory, PNGs on request */
extern const char *la_shot_dir;
int la_display_init(int *game_w, int *game_h);	/* from the device constructor */
void la_display_restore(void);		/* mode, scaler, cache flag, console: safe to call twice */
void la_present(const uint32_t *argb, int w, int h);	/* the game picture (A8R8G8B8, top-down) */
void la_display_flush(void);		/* write the cache back (and a pending shot) outside a frame */
void la_shot(const char *name);		/* write the next presented frame as <dir>/<name>.png */
void la_status(const char *text);	/* short message in the right bar ("SAVING"), NULL clears */
void la_legend_dirty(void);
void la_panel_draw(int sel, int level, int muted);	/* system panel over the frozen picture */

/* ---- input (la_input.cpp) ---- */
enum la_mode { LA_WALK, LA_LOOK };
void la_input_init(void);
int la_input_poll(void);		/* every frame from device->run(); 1 = quit requested */
void la_input_close(void);
int la_input_mode(void);
int la_input_pad(void);			/* a controller is attached and was used last */
int la_input_menu(void);		/* 0 playing, 1 a Luanti menu/formspec is open, 2 system panel */
extern volatile int la_quiet;		/* panel open: the mixer stays silent */

/* ---- benchmark, memory (la_bench.cpp) ---- */
enum la_mark { LA_MARK_FRAME, LA_MARK_RENDER, LA_MARK_PRESENT, LA_MARK_PRESENTED };
void la_mark(int what);
int la_bench_active(void);
int la_bench_norender(void);		/* LUXANTI_NORENDER=1: the driver draws nothing (engine cost) */
int la_bench_nocompact(void);		/* LUXANTI_NOCOMPACT=1: map meshes keep Luanti's float vertices */
void la_bench_frame(void);		/* every frame, from the device's run() */
void la_memory_report(const char *when);
void la_guard_start(void);		/* memory guard thread (la_bench.cpp) */
int la_guard_quit(void);		/* 1: the guard asks the game to save and leave */
void la_driver_stats(unsigned frames);	/* la_driver.cpp: 3D counters per frame, then reset */

/* ---- memory hints (see luxcube.h: DRAM latency dominates on the VF320) ---- */
#ifdef __mips__
#define LA_PREFETCH(p)		__asm__ __volatile__("pref 0, 0(%0)" : : "r"(p))
#define LA_PREPARE_FOR_STORE(p)	__asm__ __volatile__("pref 30, 0(%0)" : : "r"(p))
#else
#define LA_PREFETCH(p)		__builtin_prefetch(p)
#define LA_PREPARE_FOR_STORE(p)	((void)(p))
#endif

#endif
