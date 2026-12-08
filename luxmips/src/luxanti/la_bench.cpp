/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti benchmark mode and memory accounting.
 *
 * LUXANTI_BENCH=<seconds> (with a world, e.g. `luanti-vf --bench`): after the first frame in
 * the game, the camera turns steadily (la_input.cpp) for that many seconds; then frames per
 * second, the slowest frame and the time split are printed to stderr and the game quits.
 * Luanti's client renders in the main thread; its server, map generator and mesh generator
 * run in other threads, so "update" here is the client side only: the per-thread CPU time is
 * printed as well (from /proc/self/task).
 *
 * Heap: malloc/calloc/realloc/free are wrapped (-Wl,--wrap) and counted with
 * malloc_usable_size(). LuaJIT allocates its own heap with mmap (not counted there; Luanti's
 * Lua states report theirs). Under qemu-user /proc/self/status is QEMU's, so RSS is only
 * meaningful on the projector. */
#include "luxanti.h"
#include "la_irr.h"
#include <dirent.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <new>
#include <sys/mman.h>

static int env_on(const char *name)	/* NAME=1 */
{
	const char *s = getenv(name);

	return s && *s == '1';
}

/*########################################################################################################################*
*------------------------------------------------------Heap accounting----------------------------------------------------*
*#########################################################################################################################*/
extern "C" {
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
void *__wrap_malloc(size_t n);
void *__wrap_calloc(size_t n, size_t m);
void *__wrap_realloc(void *p, size_t n);
void __wrap_free(void *p);
}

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

/* LUXANTI_HEAPPROF=1 (measurement only): live bytes per allocation site (the caller of malloc,
 * or of operator new, which is replaced below), printed with la_memory_report(); the addresses
 * are symbolised with addr2line on the laptop (tools/heapprof.py). */
static int hp_on = -1;
static volatile int hp_lock;
#define HP_SLOTS	(1u << 21)
#define HP_SITES	(1u << 15)
static struct hp_ent { uintptr_t p; uint32_t size, site; } *hp_tab;
static struct hp_site { uintptr_t ra; size_t live, count; } *hp_sites;

static int hp_enabled(void)
{
	if (hp_on < 0) {
		hp_on = 0;
		if (env_on("LUXANTI_HEAPPROF")) {
			hp_tab = (struct hp_ent *)mmap(NULL, HP_SLOTS * sizeof(*hp_tab), PROT_READ | PROT_WRITE,
						       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			hp_sites = (struct hp_site *)mmap(NULL, HP_SITES * sizeof(*hp_sites), PROT_READ | PROT_WRITE,
							  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			hp_on = hp_tab != MAP_FAILED && hp_sites != MAP_FAILED;
		}
	}
	return hp_on;
}

static void hp_take(void) { while (__atomic_exchange_n(&hp_lock, 1, __ATOMIC_ACQUIRE)) ; }
static void hp_give(void) { __atomic_store_n(&hp_lock, 0, __ATOMIC_RELEASE); }

static void hp_add(void *p, size_t n, uintptr_t ra)
{
	uint32_t h, s;

	hp_take();
	for (s = (uint32_t)(ra >> 2) & (HP_SITES - 1); hp_sites[s].ra && hp_sites[s].ra != ra; s = (s + 1) & (HP_SITES - 1))
		;
	hp_sites[s].ra = ra;
	hp_sites[s].live += n;
	hp_sites[s].count++;
	for (h = (uint32_t)((uintptr_t)p >> 3) & (HP_SLOTS - 1); hp_tab[h].p > 1; h = (h + 1) & (HP_SLOTS - 1))
		;
	hp_tab[h].p = (uintptr_t)p;
	hp_tab[h].size = (uint32_t)n;
	hp_tab[h].site = s;
	hp_give();
}

static void hp_del(void *p)
{
	uint32_t h;

	hp_take();
	for (h = (uint32_t)((uintptr_t)p >> 3) & (HP_SLOTS - 1); hp_tab[h].p; h = (h + 1) & (HP_SLOTS - 1))
		if (hp_tab[h].p == (uintptr_t)p) {
			hp_sites[hp_tab[h].site].live -= hp_tab[h].size;
			hp_sites[hp_tab[h].site].count--;
			hp_tab[h].p = 1;	/* tombstone */
			break;
		}
	hp_give();
}

static void hp_report(void)
{
	static struct hp_site top[80];
	unsigned n = 0;

	if (hp_on <= 0)
		return;
	hp_take();
	for (unsigned s = 0; s < HP_SITES; s++) {
		unsigned i;

		if (!hp_sites[s].ra || !hp_sites[s].live)
			continue;
		if (n < 80)
			top[n++] = hp_sites[s];
		else if (hp_sites[s].live > top[79].live)
			top[79] = hp_sites[s];
		else
			continue;
		for (i = n - 1; i > 0 && top[i].live > top[i - 1].live; i--) {
			struct hp_site t = top[i];
			top[i] = top[i - 1];
			top[i - 1] = t;
		}
	}
	hp_give();
	for (unsigned i = 0; i < n; i++)
		fprintf(stderr, LA_NAME ": HEAP %8zu KiB %7zu blocks site 0x%lx\n", top[i].live >> 10, top[i].count,
			(unsigned long)top[i].ra);
}

static void *track(void *p, uintptr_t ra)
{
	if (p) {
		size_t n = malloc_usable_size(p);

		heap_add(n);
		if (hp_enabled())
			hp_add(p, n, ra);
	}
	return p;
}

static void untrack(void *p)
{
	if (p) {
		heap_sub(malloc_usable_size(p));
		if (hp_enabled())
			hp_del(p);
	}
}

#define RA() ((uintptr_t)__builtin_return_address(0))


void *__wrap_malloc(size_t n)
{
	return track(__real_malloc(n), RA());
}

/* musl's calloc() and realloc() call malloc()/free() themselves, which the link wraps too:
 * implemented here on top of the real malloc so that every block is counted once */
void *__wrap_calloc(size_t n, size_t m)
{
	void *p;

	if (m && n > (size_t)-1 / m)
		return NULL;
	p = __real_malloc(n * m);
	if (p)
		memset(p, 0, n * m);
	return track(p, RA());
}

void *__wrap_realloc(void *p, size_t n)
{
	void *q;
	size_t old;

	if (!p)
		return track(__real_malloc(n), RA());
	if (!n) {
		__wrap_free(p);
		return NULL;
	}
	old = malloc_usable_size(p);
	if (n <= old && n >= old / 2)
		return p;		/* fits, and not worth shrinking */
	q = __real_malloc(n);
	if (!q)
		return NULL;
	memcpy(q, p, n < old ? n : old);
	__wrap_free(p);
	return track(q, RA());
}

void __wrap_free(void *p)
{
	untrack(p);
	__real_free(p);
}

/* operator new/delete with the caller as the allocation site */
__attribute__((noinline)) static void *new_at(size_t n, uintptr_t ra)
{
	void *p = track(__real_malloc(n ? n : 1), ra);

	if (!p)
		throw std::bad_alloc();
	return p;
}
void *operator new(size_t n) { return new_at(n, RA()); }
void *operator new[](size_t n) { return new_at(n, RA()); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return track(__real_malloc(n ? n : 1), RA()); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return track(__real_malloc(n ? n : 1), RA()); }
void operator delete(void *p) noexcept { __wrap_free(p); }
void operator delete[](void *p) noexcept { __wrap_free(p); }
void operator delete(void *p, size_t) noexcept { __wrap_free(p); }
void operator delete[](void *p, size_t) noexcept { __wrap_free(p); }

/* "<field> <n> kB" from /proc/self/status or /proc/meminfo; -1 if missing */
static long proc_kb(const char *path, const char *field)
{
	char line[128];
	long kb = -1;
	size_t n = strlen(field);
	FILE *f = fopen(path, "r");

	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, field, n)) {
			kb = atol(line + n);
			break;
		}
	if (f)
		fclose(f);
	return kb;
}

/* anonymous mappings by size class (works under qemu-user, which emulates /proc/self/maps) */
static void maps_report(void)
{
	FILE *f = fopen("/proc/self/maps", "r");
	char line[512];
	unsigned long anon = 0, big = 0, file_rw = 0;
	int nbig = 0;

	while (f && fgets(line, sizeof(line), f)) {
		unsigned long a, b;
		char perm[8], path[256] = "";

		if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %255s", &a, &b, perm, path) < 3)
			continue;
		if (perm[0] != 'r' || perm[1] != 'w')
			continue;
		if (!path[0] || path[0] == '[') {
			anon += b - a;
			if (b - a >= 256 * 1024) {
				big += b - a;
				nbig++;
				if (getenv("LUXANTI_MAPS"))
					fprintf(stderr, LA_NAME ": map %08lx %6lu KiB %s %s\n", a, (b - a) >> 10, perm, path);
			}
		} else {
			file_rw += b - a;
		}
	}
	if (f)
		fclose(f);
	fprintf(stderr, LA_NAME ": maps: %lu KiB writable anonymous (%d mappings >= 256 KiB: %lu KiB), %lu KiB writable file\n",
		anon >> 10, nbig, big >> 10, file_rw >> 10);
}

void la_memory_report(const char *when)
{
	fprintf(stderr, LA_NAME ": memory %s: malloc heap %zu KiB now, %zu KiB peak; RSS %ld KiB, peak %ld KiB\n",
		when, heap_now >> 10, heap_peak >> 10, proc_kb("/proc/self/status", "VmRSS:"),
		proc_kb("/proc/self/status", "VmHWM:"));
	maps_report();
	hp_report();
}

/* per-thread CPU time (utime + stime, clock ticks) */
static void thread_report(void)
{
	DIR *d = opendir("/proc/self/task");
	struct dirent *e;
	long hz = sysconf(_SC_CLK_TCK);

	while (d && (e = readdir(d))) {
		char path[300], buf[512], *p;
		FILE *f;
		unsigned long ut = 0, st = 0;

		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/proc/self/task/%s/stat", e->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (fgets(buf, sizeof(buf), f) && (p = strrchr(buf, ')'))) {
			char *name = strchr(buf, '(');

			*p = '\0';
			/* fields after ')': state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime */
			sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st);
			fprintf(stderr, LA_NAME ": BENCH thread %-16s cpu %6.2f s\n", name ? name + 1 : "?",
				(double)(ut + st) / (double)hz);
		}
		fclose(f);
	}
	if (d)
		closedir(d);
}

/*########################################################################################################################*
*-----------------------------------------------------Leaving, memory guard-----------------------------------------------*
*#########################################################################################################################*/
/* terminal, input devices and display back, then gone at once (no destructors, no atexit) */
[[noreturn]] static void leave_now(int code)
{
	la_input_close();
	la_display_restore();
	fflush(stderr);
	_exit(code);
}

/* Called by Luanti (patch 0003, Game::shutdown) once the world is saved: nothing else is freed. */
[[noreturn]] void luxanti_exit_now(int code)
{
	fprintf(stderr, LA_NAME ": world saved, leaving\n");
	leave_now(code);
}

static volatile uint32_t saving_since;	/* la_now_ms() when Game::shutdown began saving, or 0 */

/* Patch 0003 shows "SAVING" right before the server saves the world and stops. */
void luxanti_status(const char *text)
{
	if (!strcmp(text, "SAVING"))
		saving_since = la_now_ms() | 1;
	la_status(text);
}

/* The game must never take the projector down. A thread watches the free memory; when the
 * system is about to run out (MemAvailable below 2.5 MB and little swap left, or below 1.5 MB
 * at all) for 3 s in a row, the game is asked to save and quit; if it is still there 20 s later
 * it ends at once (without saving). Saving the world on exit gets 15 s as well: a save stuck
 * in the kernel (f2fs under memory pressure was seen hanging) must not leave the screen frozen
 * on "SAVING". The launcher also sets oom_score_adj = 500, so that the kernel picks the game
 * first if it comes to that. */
static volatile int guard_quit;
int la_guard_quit(void) { return guard_quit; }

static void *guard_loop(void *)
{
	int low = 0;
	uint32_t asked = 0;

	for (;;) {
		long avail = proc_kb("/proc/meminfo", "MemAvailable:"), swap = proc_kb("/proc/meminfo", "SwapFree:");

		sleep(1);
		if (avail < 0)
			continue;
		if (avail < 1536 || (avail < 2560 && swap >= 0 && swap < 65536))
			low++;
		else
			low = 0;
		if (low >= 3 && !guard_quit) {
			fprintf(stderr, LA_NAME ": memory guard: only %ld KiB available, saving and leaving\n", avail);
			guard_quit = 1;
			asked = la_now_ms();
		}
		if (guard_quit && la_now_ms() - asked > 20000) {
			fprintf(stderr, LA_NAME ": memory guard: still running after 20 s, leaving at once\n");
			leave_now(3);
		}
		if (saving_since && la_now_ms() - saving_since > 15000) {
			fprintf(stderr, LA_NAME ": saving the world takes longer than 15 s, leaving without waiting\n");
			leave_now(4);
		}
	}
	return NULL;
}

void la_guard_start(void)
{
	pthread_t t;
	pthread_attr_t a;

	if (la_standin)
		return;
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, 32768);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	pthread_create(&t, &a, guard_loop, NULL);
	pthread_attr_destroy(&a);
}

/*########################################################################################################################*
*-------------------------------------------------------Benchmark---------------------------------------------------------*
*#########################################################################################################################*/
/* empty markers for the QEMU instruction counter (tools/la_icount.c finds them with nm) */
extern "C" {
void la_qmark_frame(void), la_qmark_render(void), la_qmark_present(void), la_qmark_presented(void), la_qmark_end(void);
__attribute__((noipa)) void la_qmark_frame(void)     { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void la_qmark_render(void)    { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void la_qmark_present(void)   { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void la_qmark_presented(void) { __asm__ volatile("" ::: "memory"); }
__attribute__((noipa)) void la_qmark_end(void)       { __asm__ volatile("" ::: "memory"); }
}

static int bench_ms = -1;		/* -1: not parsed yet, 0: off */
static int bench_state;			/* 0 waiting for the game, 1 running, 2 done */
static uint64_t t_start, t_frame, t_render, t_present, sum_update, sum_render, sum_present, worst;
static uint32_t frames, warm;

int la_bench_norender(void)
{
	static int v = -1;

	if (v < 0)
		v = env_on("LUXANTI_NORENDER");
	return v;
}

int la_bench_nocompact(void)
{
	static int v = -1;

	if (v < 0)
		v = env_on("LUXANTI_NOCOMPACT");
	return v;
}

int la_bench_active(void)
{
	if (bench_ms < 0) {
		const char *s = getenv("LUXANTI_BENCH");

		bench_ms = s && atoi(s) > 0 ? atoi(s) * 1000 : 0;
	}
	return bench_ms > 0 && bench_state == 1;
}

void la_mark(int what)
{
	uint64_t now;

	if (bench_state != 1)
		return;
	now = la_now_us();
	switch (what) {
	case LA_MARK_RENDER:
		la_qmark_render();
		t_render = now;
		sum_update += now - t_frame;
		break;
	case LA_MARK_PRESENT:
		la_qmark_present();
		t_present = now;
		if (t_render > t_frame)
			sum_render += now - t_render;
		break;
	case LA_MARK_PRESENTED:
		la_qmark_presented();
		sum_present += now - t_present;
		break;
	}
}

/* called at the start of every frame (device->run()) */
void la_bench_frame(void)
{
	uint64_t now;

	la_bench_active();
	if (bench_ms <= 0 || bench_state == 2)
		return;
	now = la_now_us();
	if (bench_state == 0) {
		/* loading screens also run frames: start 3 s after the game took the mouse (relative
		 * mode = in the game, no menu open) */
		if (!la_cursor_relative()) {
			t_start = 0;
			return;
		}
		if (!t_start)
			t_start = now;
		if (now - t_start < 3000000 || ++warm < 10)
			return;
		bench_state = 1;
		t_start = now;
		t_frame = now;
		frames = 0;
		la_memory_report("at benchmark start");
		la_driver_stats(0);
		la_qmark_frame();
		return;
	}
	if (now - t_frame > worst)
		worst = now - t_frame;
	frames++;
	{
		static int every = -1;

		if (every < 0) {
			const char *s = getenv("LUXANTI_SHOT_EVERY");
			every = s ? atoi(s) : 0;
		}
		if (every > 0 && frames % (uint32_t)every == 0) {
			char name[32];

			snprintf(name, sizeof(name), "bench%05u", frames);
			la_shot(name);
		}
	}
	t_frame = now;
	if (now - t_start >= (uint64_t)bench_ms * 1000) {
		double secs = (double)(now - t_start) / 1e6;
		uint32_t n = frames ? frames : 1;

		la_qmark_end();
		bench_state = 2;
		fprintf(stderr, LA_NAME ": BENCH %u frames in %.1f s: %.2f fps average, slowest frame %.1f ms\n",
			frames, secs, frames / secs, worst / 1000.0);
		fprintf(stderr, LA_NAME ": BENCH per frame (main thread): update %.1f ms, render %.1f ms, present %.1f ms\n",
			sum_update / 1000.0 / n, sum_render / 1000.0 / n, sum_present / 1000.0 / n);
		la_driver_stats(frames);
		thread_report();
		la_memory_report("after benchmark");
		/* no clean shutdown: Luanti's threads are still running and the world is not saved */
		leave_now(0);
	}
	la_qmark_frame();
}
