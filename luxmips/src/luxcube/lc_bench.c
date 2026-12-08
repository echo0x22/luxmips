/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube: benchmark (LUXCUBE_BENCH=1), leaving the game with an autosave, memory accounting.
 *
 * Benchmark: once the first world is up, a fixed world is generated (seed 20261116, 128x64x128),
 * then the camera flies a fixed circle around it for 20 s (flying, noclip, teleported every
 * frame). Printed to stderr: frames, average fps, and the average time per frame spent in
 * world update (input, physics/entity ticks, everything before the 3D pass starts), render
 * (3D pass incl. chunk mesh building + HUD, ends when the picture is complete) and present
 * (RGB565 conversion, legend, cache write-back); then peak heap and RSS. Then the game exits.
 *
 * Autosave: leaving through the system panel (EXIT GAME) or ClassiCube's "Quit game" writes
 * maps/autosave.cw (gzip'd ClassiCube world); the launcher script loads it next time.
 *
 * Heap accounting: the build wraps malloc/calloc/realloc/free (-Wl,--wrap=...) and counts
 * malloc_usable_size(); exact on the projector and under qemu, where /proc/self/status shows
 * the emulator rather than the game. */
#include "Core.h"
#include "Game.h"
#include "Gui.h"
#include "World.h"
#include "Entity.h"
#include "EntityComponents.h"
#include "Generator.h"
#include "ExtMath.h"
#include "Stream.h"
#include "Deflate.h"
#include "Formats.h"
#include "Utils.h"
#include "Platform.h"
#include "String_.h"
#include "luxcube.h"

#include <errno.h>
#include <malloc.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BENCH_SEED	20261116
#define BENCH_MS	20000
#define AUTOSAVE	"maps/autosave.cw"

/*########################################################################################################################*
*------------------------------------------------------Heap accounting----------------------------------------------------*
*#########################################################################################################################*/
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
void *__wrap_malloc(size_t n);
void *__wrap_calloc(size_t n, size_t m);
void *__wrap_realloc(void *p, size_t n);
void __wrap_free(void *p);

static size_t heap_now, heap_peak;

static void heap_add(size_t n)
{
	size_t now = __atomic_add_fetch(&heap_now, n, __ATOMIC_RELAXED);

	if (now > heap_peak)		/* racy max: good enough for a report */
		heap_peak = now;
}

static void heap_sub(size_t n)
{
	__atomic_sub_fetch(&heap_now, n, __ATOMIC_RELAXED);
}

void *__wrap_malloc(size_t n)
{
	void *p = __real_malloc(n);

	if (p)
		heap_add(malloc_usable_size(p));
	return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
	void *p = __real_calloc(n, m);

	if (p)
		heap_add(malloc_usable_size(p));
	return p;
}

void *__wrap_realloc(void *p, size_t n)
{
	size_t old = p ? malloc_usable_size(p) : 0;
	void *q = __real_realloc(p, n);

	if (q || !n) {
		heap_sub(old);
		if (q)
			heap_add(malloc_usable_size(q));
	}
	return q;
}

void __wrap_free(void *p)
{
	if (p)
		heap_sub(malloc_usable_size(p));
	__real_free(p);
}

static long status_kb(const char *field)
{
	char line[128];
	long kb = -1;
	FILE *f = fopen("/proc/self/status", "r");

	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, field, strlen(field)))
			kb = atol(line + strlen(field) + 1);
	if (f)
		fclose(f);
	return kb;
}

void lc_memory_report(const char *when)
{
	fprintf(stderr, LC_NAME ": memory %s: heap %zu KiB now, %zu KiB peak; RSS %ld KiB, peak %ld KiB%s\n",
		when, heap_now >> 10, heap_peak >> 10, status_kb("VmRSS:"), status_kb("VmHWM:"),
#ifdef __mips__
		""
#else
		" (laptop build: 64-bit pointers)"
#endif
		);
}

/*########################################################################################################################*
*---------------------------------------------------------Offline---------------------------------------------------------*
*#########################################################################################################################*/
/* ClassiCube's HTTP client stays compiled in (see luxcube_config.h) and would fetch player
 * skins. The game is offline by design: the build wraps connect() and getaddrinfo() so that
 * no request can leave the device; ClassiCube then uses the texture pack's char.png. */
struct sockaddr;
int __wrap_connect(int fd, const struct sockaddr *addr, unsigned len);
int __wrap_connect(int fd, const struct sockaddr *addr, unsigned len)
{
	(void)fd; (void)addr; (void)len;
	errno = ENETUNREACH;
	return -1;
}

int __wrap_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res);
int __wrap_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
	(void)node; (void)service; (void)hints;
	*res = NULL;
	return EAI_FAIL;
}

/*########################################################################################################################*
*---------------------------------------------------------Leaving---------------------------------------------------------*
*#########################################################################################################################*/
int lc_save_world(const char *path)
{
	static const cc_string tmp_path = String_FromConst("maps/autosave.tmp");
	struct GZipState *state;
	struct Stream stream, comp;
	cc_result res;
	uint32_t t0 = lc_now_ms();

	if (!World.Loaded || !World.Blocks || !Gen_IsDone())
		return -1;
	Utils_EnsureDirectory("maps");
	state = (struct GZipState *)Mem_TryAlloc(1, sizeof(struct GZipState));
	if (!state)
		return -1;
	res = Stream_CreateFile(&stream, &tmp_path);
	if (!res) {
		GZip_MakeStream(&comp, state, &stream);
		res = Cw_Save(&comp);
		if (!res)
			res = comp.Close(&comp);
		if (stream.Close(&stream) && !res)
			res = 1;
	}
	Mem_Free(state);
	if (!res && rename("maps/autosave.tmp", path))
		res = 1;
	fprintf(stderr, LC_NAME ": %s %s (%u ms)\n", res ? "could not save" : "saved", path, lc_now_ms() - t0);
	return res ? -1 : 0;
}

void lc_quit(int save)
{
	static int quitting;

	if (quitting)
		return;
	quitting = 1;
	if (save && !lc_bench_active() && !getenv("LUXCUBE_NOSAVE")) {
		lc_status("SAVING");
		lc_save_world(AUTOSAVE);
		lc_status(NULL);
	}
	lc_request_close();
}

/*########################################################################################################################*
*--------------------------------------------------------Benchmark--------------------------------------------------------*
*#########################################################################################################################*/
enum { B_OFF, B_WAIT_FIRST, B_WAIT_GEN, B_RUN, B_DONE };
static int phase;
static uint32_t phase_ms, run_ms, gen_ms;
static int saw_gen_screen;
static uint64_t t_frame, t_render, t_present, t_presented;
static uint64_t sum_update, sum_render, sum_present, sum_frame, max_frame;
static unsigned frames;

int lc_bench_active(void) { return phase != B_OFF; }

/* Empty, distinct functions (noipa: never merged or inlined) that tools/lc_icount.c, a QEMU
 * plugin, watches to count instructions per frame phase on the laptop. */
void lc_qmark_frame(void), lc_qmark_render(void), lc_qmark_present(void), lc_qmark_presented(void), lc_qmark_end(void);
__attribute__((noipa)) void lc_qmark_frame(void)     { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void lc_qmark_render(void)    { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void lc_qmark_present(void)   { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void lc_qmark_presented(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void lc_qmark_end(void)       { __asm__ volatile("" ::: "memory"); }

void lc_bench_init(void)
{
	const char *b = getenv("LUXCUBE_BENCH");

	if (b && *b && strcmp(b, "0"))
		phase = B_WAIT_FIRST;
}

static void prof_frame(void);

void lc_mark(int what)
{
	uint64_t now;

	if (phase != B_RUN)
		return;
	now = lc_now_us();
	switch (what) {
	case LC_MARK_FRAME:
		if (t_frame && t_presented > t_frame) {	/* the previous frame is complete */
			uint64_t render_start = t_render > t_frame ? t_render : t_frame, total = now - t_frame;

			sum_update += render_start - t_frame;
			sum_render += t_present - render_start;
			sum_present += t_presented - t_present;
			sum_frame += total;
			if (total > max_frame)
				max_frame = total;
			frames++;
		}
		t_frame = now;
		break;
	case LC_MARK_RENDER: t_render = now; break;
	case LC_MARK_PRESENT: t_present = now; break;
	case LC_MARK_PRESENTED: t_presented = now; break;
	}
	if (what == LC_MARK_FRAME)
		prof_frame();
	switch (what) {
	case LC_MARK_FRAME: lc_qmark_frame(); break;
	case LC_MARK_RENDER: lc_qmark_render(); break;
	case LC_MARK_PRESENT: lc_qmark_present(); break;
	case LC_MARK_PRESENTED: lc_qmark_presented(); break;
	}
}

/* Circle of radius 0.35 x world width around the centre, 52 blocks up (sea level is 32),
 * looking at the centre and 25 degrees down; one turn in 20 s. */
static void bench_place(uint32_t ms)
{
	struct LocalPlayer *p = Entities.CurPlayer;
	struct Entity *e = &p->Base;
	struct LocationUpdate u;
	float a = (float)ms * (360.0f / BENCH_MS), r = World.Width * 0.35f, rad = a * MATH_DEG2RAD;

	u.flags = LU_HAS_POS | LU_HAS_YAW | LU_HAS_PITCH | LU_POS_ABSOLUTE_INSTANT;
	u.pos = Vec3_Create3(World.Width * 0.5f + r * Math_SinF(rad), 52.0f, World.Length * 0.5f - r * Math_CosF(rad));
	u.yaw = a + 180.0f;
	u.pitch = 25.0f;
	e->Velocity = Vec3_Create3(0.0f, 0.0f, 0.0f);
	e->VTABLE->SetLocation(e, &u);
}

#ifdef LC_PROF
uint64_t lc_prof[LC_PC_N];
static uint64_t prof_ticks, prof_us;	/* counter ticks / real time, summed per frame (no wrap) */
static uint32_t prof_cc_last;
static uint64_t prof_us_last;
static const char *const prof_names[LC_P_N] = {
	"clear buffers", "vertex conversion", "transform/clip/project", "polygon setup + rows",
	"spans: alpha-tested", "spans: opaque", "spans: blended", "spans: depth-only", "spans: generic",
	"2D (HUD, menus)", "present: RGB565 + legend", "present: cacheflush",
};

static void prof_start(void)
{
	memset(lc_prof, 0, sizeof(lc_prof));
	prof_ticks = prof_us = 0;
	prof_cc_last = lc_cc();
	prof_us_last = lc_now_us();
}

static void prof_frame(void)
{
	uint32_t cc = lc_cc();
	uint64_t us = lc_now_us();

	prof_ticks += (uint32_t)(cc - prof_cc_last);
	prof_us += us - prof_us_last;
	prof_cc_last = cc;
	prof_us_last = us;
}

static void prof_report(unsigned n)
{
	double us = (double)prof_us, ticks = (double)prof_ticks, tick_us = ticks ? us / ticks : 0;
	double sum = 0;
	int i;

	for (i = 0; i < LC_P_N; i++)
		sum += lc_prof[i];
	fprintf(stderr, LC_NAME ": PROF per frame (%u frames, counter %.1f MHz):\n", n, us ? ticks / us : 0);
	for (i = 0; i < LC_P_N; i++)
		fprintf(stderr, LC_NAME ": PROF %-28s %6.2f ms\n", prof_names[i], lc_prof[i] * tick_us / 1000.0 / n);
	fprintf(stderr, LC_NAME ": PROF %-28s %6.2f ms\n", "sum of the above", sum * tick_us / 1000.0 / n);
	fprintf(stderr, LC_NAME ": PROF counts per frame: quads %u (+%u skipped in groups), polygons %u, spans %u, pixels %u\n",
		(unsigned)(lc_prof[LC_C_QUADS] / n), (unsigned)(lc_prof[LC_C_CULLED] / n), (unsigned)(lc_prof[LC_C_POLYS] / n),
		(unsigned)(lc_prof[LC_C_SPANS] / n), (unsigned)(lc_prof[LC_C_PIXELS] / n));
}
#else
static void prof_start(void) { }
static void prof_frame(void) { }
static void prof_report(unsigned n) { (void)n; }
#endif

static void bench_report(void)
{
	unsigned n = frames ? frames : 1;
	uint64_t fps100 = sum_frame ? (uint64_t)frames * 100000000u / sum_frame : 0;

	fprintf(stderr, "\n" LC_NAME ": BENCH %d x %d x %d world, %u frames in %u ms: %u.%02u fps average, "
		"slowest frame %u ms\n", World.Width, World.Height, World.Length, frames, (unsigned)(sum_frame / 1000),
		(unsigned)(fps100 / 100), (unsigned)(fps100 % 100), (unsigned)(max_frame / 1000));
	fprintf(stderr, LC_NAME ": BENCH per frame: world update %.1f ms, render %.1f ms, present %.1f ms "
		"(frame %.1f ms)\n", (double)sum_update / n / 1000.0, (double)sum_render / n / 1000.0,
		(double)sum_present / n / 1000.0, (double)sum_frame / n / 1000.0);
	fprintf(stderr, LC_NAME ": BENCH world generation %u ms\n", gen_ms);
	prof_report(n);
	lc_memory_report("after benchmark");
}

void lc_bench_tick(void)
{
	struct LocalPlayer *p;
	uint32_t now;

	if (phase == B_OFF || phase == B_DONE)
		return;
	now = lc_now_ms();
	switch (phase) {
	case B_WAIT_FIRST:
		if (!World.Loaded || Gui.InputGrab)
			break;
		fprintf(stderr, LC_NAME ": BENCH generating the benchmark world (seed %d)\n", BENCH_SEED);
		Gen_Start(&NotchyGen, BENCH_SEED, 128, 64, 128);
		phase = B_WAIT_GEN;
		phase_ms = now;
		saw_gen_screen = 0;
		break;
	case B_WAIT_GEN:
		saw_gen_screen |= Gui.InputGrab != NULL || !World.Loaded;
		if (!saw_gen_screen || !World.Loaded || Gui.InputGrab || !Gen_IsDone())
			break;
		gen_ms = now - phase_ms;
		p = Entities.CurPlayer;
		p->Hacks.Enabled = true;
		p->Hacks.CanFly = p->Hacks.CanNoclip = true;
		HacksComp_SetFlying(&p->Hacks, true);
		HacksComp_SetNoclip(&p->Hacks, true);
		lc_memory_report("benchmark world loaded");
		Game_SetFpsLimit(FPS_LIMIT_NONE);	/* measure, do not wait */
		fprintf(stderr, LC_NAME ": BENCH flying for %d s\n", BENCH_MS / 1000);
		phase = B_RUN;
		run_ms = now;
		prof_start();
		bench_place(0);
		break;
	case B_RUN:
		if (now - run_ms >= BENCH_MS) {
			phase = B_DONE;
			lc_qmark_end();
			bench_report();
			lc_quit(0);
			break;
		}
		bench_place(now - run_ms);
		break;
	}
}
