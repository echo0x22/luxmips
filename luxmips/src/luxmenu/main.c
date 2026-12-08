/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: the home menu of LuxMIPS (VF320 projector).
 *
 *   luxmenu [-g|--graphics-only] [--assets FILE] [--lang CODE] [--idle MIN] [-v]
 *
 * /etc/luxmenu.conf (optional): mode=plane|graphics, lang=CODE, idle=MINUTES, drift=0|1, drift_ms=N.
 * The host simulation (luxmenu-sim) runs the same code on a RAM framebuffer and video plane:
 *   luxmenu-sim [-g] --root DIR --script FILE --out DIR [--verify]
 * Script lines: "key NAME [HOLD_MS]", "wait MS", "shot NAME", "verify", "set WHAT VALUE", "ctl LINE",
 * "hdmi PLUGGED STREAM" (rewrites the simulated HDMI receiver's status)
 * (a line of the control FIFO), "# ...". */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000	/* (linux/sched.h) */
#endif
#include <sys/resource.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "picture.h"
#include "geometry.h"
#include "sound.h"
#include "power.h"

static volatile sig_atomic_t quit_sig;
static void __attribute__((unused)) on_quit(int s) { (void)s; quit_sig = 1; }

static const char *assets = "/usr/share/luxmips/luxmenu.dat";
static char opt_tz[64];
static int want_plane = 1;

static void __attribute__((unused)) read_conf(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[128], k[32], v[64];

	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, " %31[^=# ] = %63s", k, v) == 2) {
			if (!strcmp(k, "mode")) want_plane = strcmp(v, "graphics") != 0;
			else if (!strcmp(k, "lang")) snprintf(opt_lang, sizeof(opt_lang), "%s", v);
			else if (!strcmp(k, "idle")) opt_idle_ms = atoi(v) * 60000;
			else if (!strcmp(k, "tz")) snprintf(opt_tz, sizeof(opt_tz), "%s", v);
			else if (!strcmp(k, "morph")) opt_morph = atoi(v);
			else if (!strcmp(k, "drift")) opt_drift = atoi(v) != 0;
			else if (!strcmp(k, "drift_ms")) opt_drift_ms = atoi(v);
			else if (!strcmp(k, "lock")) opt_lock = atoi(v) != 0;
		}
	if (f)
		fclose(f);
}

static int __attribute__((unused)) key_by_name(const char *n)
{
	int k;

	for (k = 1; k < K_COUNT; k++)
		if (!strcmp(n, key_name(k)))
			return k;
	return K_NONE;
}

/* the boot timeline (rcS writes /run/lux-boot.log): uptime at a step of the menu's start */
/* the boot intro's frame times: a vsync edge passed with no new frame is a missed frame */
static struct __attribute__((unused)) {
	uint32_t t_first, t_prev, edge, maxgap;	/* ms, ms, us, us */
	int frames, missed, jitter, nrec;
	uint16_t at[16], gap[16], fr[16], pre[16];
} ist;

static void boot_stamp(const char *what)
{
#ifndef LUXMENU_SIM
	FILE *bl, *up = fopen("/proc/uptime", "r");
	char u[32] = "?";

	if (!up || fscanf(up, "%31s", u) != 1 || access("/run/lux-boot.log", W_OK)) {
		if (up) fclose(up);
		return;
	}
	fclose(up);
	if ((bl = fopen("/run/lux-boot.log", "a"))) {
		fprintf(bl, "%s luxmenud %s\n", u, what);
		fclose(bl);
	}
#else
	(void)what;
#endif
}

/* The intro's chime (it follows luxvol, and plays 6 dB under the loader's: intro-boot.wav).
 * Early at boot the sound driver may still be loading (57-luxmenu.sh --early starts it in the
 * background): intro_chime() is asked again every frame of the intro's first 700 ms and plays
 * as soon as the device is there; later it would be out of step with the light, so not at all.
 * Returns 1 when it is done with (played, or never will). */
static int __attribute__((unused)) intro_chime(void)
{
#ifndef LUXMENU_SIM
	static int on = -1;
	const char *wav = !access("/usr/share/luxmips/intro-boot.wav", R_OK) ? "/usr/share/luxmips/intro-boot.wav" :
			  "/usr/share/luxmips/intro.wav";

	if (on < 0) {
		FILE *f = fopen("/etc/lux-audio.conf", "r");
		char line[128];

		on = 1;
		while (f && fgets(line, sizeof(line), f))
			if (!strncmp(line, "intro_sound=", 12))
				on = atoi(line + 12);
		if (f)
			fclose(f);
	}
	if (!on || access("/usr/local/bin/vf-play", X_OK) || access(wav, R_OK))
		return 1;
	if (access("/dev/snd/pcmC0D0p", W_OK) || access("/run/lux-sound.ready", F_OK))
		return 0;			/* not yet (the volume and mute are set after the driver loads) */
	if (sys_play(SOUND_INTRO, wav) > 0)
		boot_stamp("chime");
#endif
	return 1;
}

static void setup(void)
{
	if (assets_load(assets)) {
		fprintf(stderr, "luxmenu: cannot load %s\n", assets);
		exit(1);
	}
	gfx_init();
	soft_init();
	if (opt_intro) {
		static const char *const pre[] = { "intro", "introw", "home3" };
		const uint8_t *y, *u, *v;
		int i;

		for (i = 0; i < 3; i++) {
			const struct still *st = still_get(pre[i]);
			if (st) still_planes(st, &y, &u, &v);
		}
	}
	boot_stamp("assets");
	assets_background();
	if (disp_open(want_plane)) {
		fprintf(stderr, "luxmenu: no display\n");
		exit(1);
	}
	input_open();
	input_grab(1);
	if (opt_intro) {
		if (!getenv("CASE") && !getenv("LUXMENU_LOADER_FRAME") && !getenv("LUXMENU_FAST_INTRO"))
			soft_start_bg("intro");
		else
			soft_start_from("home3");
	}
	ui_init();
	boot_stamp("ready");
	if (opt_intro) {			/* the intro first: the boot's other work runs between its frames */
		struct sched_param sp = { .sched_priority = 1 };

		if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp))	/* (vf-play: not inherited) */
			setpriority(PRIO_PROCESS, 0, -10);
	}
	if (disp_foreground())
		disp_memlock(1);
	fprintf(stderr, "luxmenu: assets %zu KiB in RAM, %d apps\n", assets_ram() / 1024, n_apps);
}

static int console_system_key(const struct key_ev *ev)
{
	return ev->value == 1 && (ev->key == K_SOURCE || ev->key == K_SETTINGS ||
	       (ev->key == K_HOME && ev->remote));
}

static void resume_system_key(int key)
{
	ui_resume_home();
	if (ctl_system_key) {
		ui_console_destination(ctl_system_key, ctl_source_choice);
		ctl_system_key = 0; ctl_source_choice = -1;
		return;
	}
	if (key == K_SOURCE) ui_ctl("source");
	if (key == K_SETTINGS) ui_ctl("settings");
}

#ifndef LUXMENU_SIM
#include <time.h>
/* -v: where the CPU time goes per pass of the main loop (thread CPU time, not wall time: the
 * vsync wait sleeps most of its time, and what it burns polling the display counts here) */
static struct { uint64_t tick, frame, vsync, other; uint32_t loops, vsyncs, sleeps, wall0; uint64_t t0; long plane0, fb0; } cpu;

static uint64_t cpu_ns(void)
{
	struct timespec t;

	if (!opt_verbose)
		return 0;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static uint32_t us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000000 + t.tv_nsec / 1000);
}

/* luxmenu --bench: drive the menu with a fixed key sequence and measure every frame on the
 * device (what the host simulation can only estimate). Prints one line per key. */
static void bench(void)
{
	static const struct { int key; const char *what; } st[] = {
		{ K_DOWN, "home: down" }, { K_UP, "home: up" }, { K_UP, "home: up" }, { K_DOWN, "home: down" },
		{ K_OK, "open Apps" }, { K_RIGHT, "apps: right" }, { K_UP, "apps: up (rail)" }, { K_DOWN, "apps: down (rail)" },
		{ K_BACK, "back to Home" }, { K_DOWN, "home: down" }, { K_OK, "open Settings" }, { K_RIGHT, "settings: into rows" },
		{ K_DOWN, "settings: row down" }, { K_DOWN, "settings: row down" }, { K_BACK, "settings: categories" },
		{ K_DOWN, "settings: category" }, { K_DOWN, "settings: category" }, { K_VOLUP, "volume mark" },
		{ K_VOLDOWN, "volume mark" }, { K_HOME, "Home" }, { K_UP, "home: up" }, { K_OK, "open Media" },
		{ K_HOME, "Home" }, { K_BACK, "Home -> Ambient" }, { K_OK, "Ambient -> Home" },
		{ K_NONE, "home: at rest 8.5 s" }, { K_UP, "home: up" }, { K_UP, "home: up" }, { K_OK, "open Cast" },
		{ K_NONE, "cast: waiting 2.6 s" }, { K_HOME, "Home" }, { K_NONE, "pointer: moves 2 s" },
		{ K_NONE, "about: swarm 10 s" }, { K_HOME, "Home" }, { 0, NULL } };
	int i;

	printf("%-20s %4s %8s %7s | %6s %6s %6s %6s %6s | %8s %8s\n", "step", "fr", "sum ms", "max ms",
	       "soft", "rec", "erase", "draw", "pres", "fb B", "plane B");
	for (i = 0; st[i].what; i++) {
		struct key_ev ev = { st[i].key, 1, 1, now_ms(), 0, 0, 0 };
		uint32_t t0 = now_ms(), win = strstr(st[i].what, "rest") ? 8500 : strstr(st[i].what, "waiting") ? 2600 :
			     strstr(st[i].what, "swarm") ? 10300 : strstr(st[i].what, "pointer") ? 2000 : 700;
		long fb = disp_bytes(), pl = disp_plane_bytes(), fr = stat_frames;
		int k;

		memset(&prof, 0, sizeof(prof));
		if (st[i].key != K_NONE)
			ui_key(&ev);
		else
			ev.value = 0;			/* no key: the screen at rest */
		if (strstr(st[i].what, "swarm"))
			ui_debug_set("egg", 0);
		while (now_ms() - t0 < win) {
			int w;

			if (ev.value && now_ms() - t0 >= 80) {	/* release after 80 ms, like a short press */
				ev.value = 0;
				ev.t = now_ms();
				ui_key(&ev);
			}
			if (strstr(st[i].what, "pointer")) {	/* the air mouse: a move every frame */
				struct key_ev pm = { K_PTR, 1, 3, now_ms(), (int)((now_ms() / 400) % 2) ? 7 : -7, 3, 0 };

				ui_key(&pm);
			}
			w = ui_tick();
			ui_frame();
			if (w <= 16)
				disp_frame_wait(NULL, 0);
			else
				usleep((useconds_t)(w > 16 ? 16 : w) * 1000);
		}
		printf("%-20s %4ld %4u.%u %4u.%u |", st[i].what, stat_frames - fr, prof.sum[5] / 1000, prof.sum[5] % 1000 / 100,
		       prof.max[5] / 1000, prof.max[5] % 1000 / 100);
		for (k = 0; k < 5; k++)
			printf(" %3u.%u", prof.sum[k] / 1000, prof.sum[k] % 1000 / 100);
		printf(" | %8ld %8ld\n", disp_bytes() - fb, disp_plane_bytes() - pl);
	}
	{
		uint32_t a = us();
		int k;

		memset(&prof, 0, sizeof(prof));
		ui_full_redraw();
		ui_frame();
		printf("full redraw phases ms:");
		for (k = 0; k < 5; k++)
			printf(" %u.%u", prof.sum[k] / 1000, prof.sum[k] % 1000 / 100);
		printf("\n");
		a = us() - a;
		printf("full redraw: %u.%u ms\n", a / 1000, a % 1000 / 100);
	}
}

/* the arguments (see the usage line); 2 = not understood */
static int parse_args(int argc, char **argv, int *do_bench)
{
	int i;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-g") || !strcmp(argv[i], "--graphics-only")) want_plane = 0;
		else if (!strcmp(argv[i], "--plane")) want_plane = 1;
		else if (!strcmp(argv[i], "--assets") && i + 1 < argc) assets = argv[++i];
		else if (!strcmp(argv[i], "--lang") && i + 1 < argc) snprintf(opt_lang_cli, sizeof(opt_lang_cli), "%s", argv[++i]);
		else if (!strcmp(argv[i], "--idle") && i + 1 < argc) opt_idle_ms = atoi(argv[++i]) * 60000;
		else if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--bench")) *do_bench = 1;
		else if (!strcmp(argv[i], "--play-test")) *do_bench = 2;
		else if (!strcmp(argv[i], "--intro")) opt_intro = 1;
		else if (!strcmp(argv[i], "--first-run")) opt_firstrun = 1;
		else {
			fprintf(stderr, "usage: luxmenu [-g|--graphics-only] [--assets FILE] [--lang CODE] [--idle MIN] [--bench] [-v]\n");
			return 2;
		}
	}
	return 0;
}

/* The control FIFO (luxmips/src/luxremote, the phone) */
static void read_ctl_fifo(int *back_home)
{
	char cmd[128];

	ctl_fd();
	while (ctl_read(cmd, sizeof(cmd))) {
		if (ui_laser_ctl(cmd))	/* the phone's laser dot (60 a second) and Center: never ui_ctl() */
			continue;
		if (power_wake_for(cmd))	/* asleep: the phone's command wakes it first (power.c) */
			power_menu(PA_WAKE, ui_is_suspended());
		if (ui_is_suspended() && (!strcmp(cmd, "settings") || !strcmp(cmd, "source"))) {
			int key = !strcmp(cmd, "settings") ? K_SETTINGS : K_SOURCE;
			if (app_console_key(key, 1) >= 0) continue;
			*back_home = key;
			if (disp_console(0) > 0) {
				resume_system_key(*back_home);
				*back_home = 0;
			}
			continue;
		}
		if (ui_is_suspended() && (!strcmp(cmd, "home") || !strcmp(cmd, "close") ||
					  !strncmp(cmd, "launch ", 7))) {
			if (disp_console(0) > 0)	/* back from the console first */
				ui_resume_home();
			else
				*back_home = K_HOME;
		}
		ui_ctl(cmd);
	}
}

/* the keys: to the menu, or to the console while it is in front (INPUT or PS
 * there brings the menu back) */
static void read_keys(int *back_home)
{
	struct key_ev ev;

	while (input_read(&ev)) {
		if (power_input(&ev))		/* POWER, and any key while asleep (power.c) */
			continue;
		if (ui_is_suspended()) {
			int handled = app_console_key(ev.key, ev.value);
			if (handled > 0) continue;
			if (!handled) input_app_forward(&ev);
			if (ev.remote == 2 && !handled)	/* the pad works the console (Enter, Esc, arrows) */
				input_pad_keys(ev.key, ev.value, 1);
			/* in the console: INPUT on the remote (or PS on a pad) brings the menu back */
			if (handled < 0 || console_system_key(&ev)) {
				*back_home = ctl_system_key ? ctl_system_key : ev.key;
				if (disp_console(0) > 0)
					resume_system_key(*back_home), *back_home = 0;
			}
			continue;
		}
		ui_key(&ev);			/* all pending keys, then one frame */
	}
}

/* POWER's actions due now, the menu's or the console's (power.c) */
static void run_power_actions(void)
{
	int a;

	while ((a = power_next()) != PA_NONE)
		power_menu(a, ui_is_suspended());
}

/* asleep: no frames; the keys, the FIFO and POWER's timers */
static void sleep_dark(void)
{
	struct pollfd pf[24];
	int fds[24], n, i;

	int w = power_wait();

	n = input_fds(fds, 23);
	if (ctl_fd() >= 0)
		fds[n++] = ctl_fd();
	for (i = 0; i < n; i++) {
		pf[i].fd = fds[i];
		pf[i].events = POLLIN;
	}
	poll(pf, (nfds_t)n, w > 1000 ? 1000 : w);
}

/* the boot intro: its chime, its frame times */
static void intro_after_frame(void)
{
	static int chime_done;
	uint32_t t = now_ms();

	if (!ist.t_first)
		ist.t_first = t;
	if (!chime_done)
		chime_done = !ui_in_intro() || t - ist.t_first > 700 || intro_chime();
	if (ist.t_prev && t - ist.t_prev > 20)	/* (the old measure: frame ends 20 ms apart) */
		ist.jitter++;
	ist.t_prev = t;
	if (!ui_in_intro()) {
		char s[320];
		int j, o;

		snprintf(s, sizeof(s), "intro: %d frames, %d missed vsyncs, longest %u ms between shown frames"
			 " (old measure: %d frame ends > 20 ms apart)", ist.frames, ist.missed,
			 ist.maxgap / 1000, ist.jitter);
		boot_stamp(s);
		for (j = 0, o = 0; j < ist.nrec && o < 300; j++)
			o += snprintf(s + o, sizeof(s) - (size_t)o, "%s%u/%u/%u/%u", j ? " " : "missed at/gap/frame/input ms: ",
				      ist.at[j], ist.gap[j], ist.fr[j], ist.pre[j]);
		if (ist.nrec)
			boot_stamp(s);
		{
			struct sched_param sp = { .sched_priority = 0 };

			sched_setscheduler(0, SCHED_OTHER, &sp);
			setpriority(PRIO_PROCESS, 0, 0);
		}
	}
}

/* the first frame, then Home up (the intro done): what rcS and the boot stamps wait for;
 * 1 = Home just came up (the slower look at the USB stick has run) */
static int boot_progress(int *first)
{
	if (*first == 1) {
		boot_stamp("first frame");
		front_write("menu", NULL, 0);
		*first = 2;
	}
	if (*first == 2 && !ui_in_intro()) {	/* Home is up: now the slower look at the USB stick */
		boot_stamp(opt_intro ? "home (intro done)" : "home");
		close(open("/run/luxmenu.intro-done", O_WRONLY | O_CREAT, 0644));	/* rcS: boot on */
		*first = 0;
		media_scan();
		return 1;
	}
	return 0;
}

static void verbose_report(void)
{
	/* -v: where the frame time goes, every 600 passes or (at rest) 10 s */
	if (opt_verbose && prof.n && (prof.n >= 600 || us() - cpu.wall0 >= 10000000u)) {
		fprintf(stderr, "luxmenu: %u frames, avg/max us: soft %u/%u rec %u/%u erase %u/%u draw %u/%u present %u/%u all %u/%u\n",
			prof.n, prof.sum[0] / prof.n, prof.max[0], prof.sum[1] / prof.n, prof.max[1], prof.sum[2] / prof.n,
			prof.max[2], prof.sum[3] / prof.n, prof.max[3], prof.sum[4] / prof.n, prof.max[4],
			prof.sum[5] / prof.n, prof.max[5]);
		fprintf(stderr, "luxmenu: %u ms, %u passes; CPU ms: frames %u, tick %u, vsync waits %u (%u of them), rest %u (%u sleeps); plane %ld KiB, framebuffer %ld KiB\n",
			(us() - cpu.wall0) / 1000, cpu.loops, (unsigned)(cpu.frame / 1000000), (unsigned)(cpu.tick / 1000000),
			(unsigned)(cpu.vsync / 1000000), cpu.vsyncs, (unsigned)(cpu.other / 1000000), cpu.sleeps,
			(disp_plane_bytes() - cpu.plane0) / 1024, (disp_bytes() - cpu.fb0) / 1024);
		memset(&prof, 0, sizeof(prof));
		memset(&cpu, 0, sizeof(cpu));
		cpu.t0 = cpu_ns();
		cpu.wall0 = us();
		cpu.plane0 = disp_plane_bytes();
		cpu.fb0 = disp_bytes();
	}
}

/* animating: the next frame starts with the display's */
static void wait_vsync(int *fds, int n, uint32_t f0, uint32_t f1, uint32_t *tw1, int first)
{
	uint64_t w0 = cpu_ns();
	int r = disp_frame_wait(fds, n);
	uint32_t pre = f0 - *tw1;

	cpu.other += w0 - cpu.t0;
	cpu.t0 = cpu_ns();
	cpu.vsync += cpu.t0 - w0;
	cpu.vsyncs++;

	if (!r && disp_has_pending_present())
		disp_flush_present();
	*tw1 = now_us();
	if (opt_intro && first) {	/* a frame not ready at the next edge shows one late */
		if (r)
			ist.edge = 0;	/* (woken by input: no edge) */
		else {
			if (ist.edge) {
				uint32_t gap = *tw1 - ist.edge;

				ist.frames++;
				if (gap > ist.maxgap)
					ist.maxgap = gap;
				if (gap > 25000) {
					ist.missed += (int)((gap + 8333) / 16667) - 1;
					if (ist.nrec < 16) {
						ist.at[ist.nrec] = (uint16_t)(*tw1 / 1000 - ist.t_first);
						ist.gap[ist.nrec] = (uint16_t)(gap / 1000);
						ist.fr[ist.nrec] = (uint16_t)((f1 - f0) / 1000);
						ist.pre[ist.nrec] = (uint16_t)(pre / 1000);
						ist.nrec++;
					}
				}
			}
			ist.edge = *tw1;
		}
	}
}

static void rest_sleep(int *fds, int n, int wait)
{
	struct pollfd pf[24];
	int i;

	for (i = 0; i < n; i++) {
		pf[i].fd = fds[i];
		pf[i].events = POLLIN;
	}
	{
		/* at rest: sleep until the next deadline, unless something real arrives. A pad
		 * reports every stick jitter (a DualSense ~250 times a second): those events are
		 * read here and dropped without running a frame (measured 12.5 % -> rest) */
		uint32_t until = now_ms() + (uint32_t)wait;
		int left;

		while ((left = (int)(until - now_ms())) > 0) {
			int r = poll(pf, (nfds_t)n, left), j, other = 0;

			if (r < 0 && errno != EINTR) {
				usleep(10000);
				break;
			}
			if (r <= 0)
				break;
			for (j = 0; j < n; j++)		/* the FIFO, inotify, ...: handle it now */
				if (pf[j].revents && !input_is_dev(pf[j].fd))
					other = 1;
			if (other || input_pending() || disp_poll_vt_pending())
				break;
		}
		cpu.sleeps++;
	}
}

/* only our own: a new instance may have written it already */
static void pidfile_remove(void)
{
	FILE *pf = fopen("/run/luxmenud.pid", "r");
	int p = 0;

	if (pf) {
		if (fscanf(pf, "%d", &p) != 1)
			p = 0;
		fclose(pf);
	}
	if (p == (int)getpid())
		unlink("/run/luxmenud.pid");
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	int first = 1, back_home = 0, do_bench = 0;
	uint32_t f0 = 0, f1 = 0, tw1 = 0;	/* frame start and end, last vsync wait end (intro numbers) */

	boot_stamp("start");
	read_conf("/etc/luxmenu.conf");
	if (parse_args(argc, argv, &do_bench))
		return 2;
	if (opt_idle_ms < 60000)
		opt_idle_ms = 60000;
#ifndef LUXMENU_SIM
	if (!unlink("/run/luxmenu.intro"))	/* 57-luxmenu.sh at boot: the first start plays the intro */
		opt_intro = 1;
#endif
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_quit;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	sys_tz(opt_tz);				/* the board keeps UTC; see sys.c */
	setup();
	disp_fatal_handlers();
	atexit(disp_close);
	if (!do_bench) {
		FILE *pf = fopen("/run/luxmenud.pid", "w");

		if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }
	}
	if (do_bench == 2) {			/* Media -> OK on the first playable file -> back */
		uint32_t a;

		ui_frame();
		a = now_ms();
		ui_debug_set("playtest", 0);
		ui_frame();
		fprintf(stderr, "luxmenu: play test: back in the menu after %u ms, foreground %d\n", now_ms() - a, disp_foreground());
		return 0;
	}
	if (do_bench) {
		sys_volume_dry = 1;			/* never touch the sound (it stays muted) */
		ui_frame();
		media_scan();
		while (stills_prefetch())		/* as after a few idle seconds in normal use */
			;
		bench();
		return 0;
	}
	picture_set_vblank_defer(1);
	geometry_set_vblank_defer(1);
	tone_set_defer(1);
	while (!quit_sig && !ui_quit) {
		int fds[24], n, wait, vt = disp_poll_vt();

		if (vt < 0) {
			ui_suspend(1);
			front_write(ui_on_console() ? "console" : "other", NULL, 0);
		} else if (vt > 0) {
			app_console_close();			/* the framebuffer was cleared: draw everything */
			if (back_home)
				resume_system_key(back_home), back_home = 0;
			else
				ui_suspend(0);
			ui_full_redraw();
			front_write("menu", NULL, 0);
		}
		read_ctl_fifo(&back_home);
		read_keys(&back_home);
		run_power_actions();
		if (power_dark()) {			/* asleep: no frames; the keys, the FIFO and POWER's timers */
			sleep_dark();
			continue;
		}
		uint64_t c0 = cpu_ns(), c1, c2;

		wait = ui_tick();
		c1 = cpu_ns();
		if (ui_is_suspended()) { int ms = app_console_wait(); if (ms < wait) wait = ms; }
		if (ui_cast_playing()) { int ms = app_cast_wait(); if (ms < wait) wait = ms; }
		if (ui_is_suspended()) { int ms = app_console_power(); if (ms < wait) wait = ms; }
		if (input_active() && wait > 16)	/* the right stick moves the pointer */
			wait = 16;
		/* During screen morphs in plane mode, defer fb0 present until the exact line-1
		 * vsync edge so the video plane latch (line 17) and fb0 update land on the same
		 * display refresh without 1-frame phase lag; single-screen focus animations
		 * present immediately to avoid +1 frame input latency. */
		int pace_sync = gfx_plane && !first && !ui_in_intro() && !ui_is_suspended() && ui_in_transition();
		disp_defer_present(pace_sync);
		f0 = now_us();
		ui_frame();
		f1 = now_us();
		if (!pace_sync && disp_has_pending_present())
			disp_flush_present();
		c2 = cpu_ns();
		cpu.other += c0 - cpu.t0;		/* (the VT, the FIFO, input; the sleep's own polls) */
		cpu.tick += c1 - c0;
		cpu.frame += c2 - c1;
		cpu.t0 = c2;
		cpu.loops++;
		if (opt_intro && first)		/* the boot intro: its chime, its frame times */
			intro_after_frame();
		if (boot_progress(&first))
			continue;
		verbose_report();
		if (!disp_has_pending_present() && ui_can_prefetch() && stills_prefetch())	/* no foreground animation needs the decoder */
			continue;
		n = input_fds(fds, 23);
		if (ctl_fd() >= 0)
			fds[n++] = ctl_fd();
		if (wait <= 16) {		/* animating: the next frame starts with the display's */
			wait_vsync(fds, n, f0, f1, &tw1, first);
			continue;
		}
		rest_sleep(fds, n, wait);
	}
	fprintf(stderr, "luxmenu: leaving\n");
	ui_cast_shutdown();
	sys_stop_sound(SOUND_INTRO);
	disp_close();
	pidfile_remove();
	return 0;
}
#else
/* ---------------------------------------------------------------- host simulation */
extern uint32_t sim_time;
extern const uint32_t *sim_fb(void);
int sim_plane_snapshot(uint8_t *out);
void sim_key(int key, uint32_t t, uint32_t hold);
uint32_t sim_next_event(void);

static FILE *stats;
static long k_fb, k_plane, k_frames, k_px, k_touch, k_erase;
static char k_label[64] = "start";
static long frames_before;

static void stat_flush(void)
{
	if (stats && (disp_bytes() != k_fb || disp_plane_bytes() != k_plane)) {
		long fb = disp_bytes() - k_fb, pl = disp_plane_bytes() - k_plane, t = stat_touch - k_touch, e = stat_erase - k_erase;
		/* design planning rates: 4 Mpx/s blended, 10 Mpx/s erased, 45 MB/s uncached framebuffer and plane writes */
		long ms = t / 4000 + e / 10000 + (fb + pl) / 45000;

		fprintf(stats, "%-28s %9ld %9ld %6ld %9ld %9ld %6ld\n", k_label, fb, pl, stat_frames - k_frames, t, e, ms);
	}
	k_touch = stat_touch;
	k_erase = stat_erase;
	k_fb = disp_bytes();
	k_plane = disp_plane_bytes();
	k_frames = stat_frames;
	(void)k_px; (void)frames_before;
}

static void run_until(uint32_t t_end)
{
	for (;;) {
		struct key_ev ev;
		uint32_t next;
		int wait;

		while (input_read(&ev)) {
			if (ev.value == 1) {
				stat_flush();
				snprintf(k_label, sizeof(k_label), "%s", key_name(ev.key));
			}
			if (power_input(&ev))		/* as on the device (power.c) */
				continue;
			if (ui_is_suspended()) {	/* in the console: as on the device */
				if (console_system_key(&ev) && disp_console(0) > 0)
					resume_system_key(ev.key);
				continue;
			}
			ui_key(&ev);
			ui_frame();
		}
		{
			int a;

			while ((a = power_next()) != PA_NONE) {
				fprintf(stderr, "luxmenu-sim: power %s at %u ms\n", (const char *const[]){ "none", "single",
					"sleep", "dark", "wake", "off", "halt" }[a], (unsigned)sim_time);
				power_menu(a, ui_is_suspended());
			}
		}
		if (power_dark()) {		/* asleep: no frames, as on the device */
			wait = power_wait();
			if (wait > 1000)
				wait = 1000;
		} else {
			wait = ui_tick();
			ui_frame();
		}
		if (sim_time >= t_end)
			break;
		next = sim_time + (uint32_t)wait;
		if (sim_next_event() < next) next = sim_next_event();
		if (next > t_end) next = t_end;
		if (next <= sim_time) next = sim_time + 1;
		sim_time = next;
	}
}

static int verify(const char *where)
{
	size_t n = (size_t)SW * SH;
	uint32_t *copy = malloc(n * 4);
	const uint32_t *fb = sim_fb();
	long bad = 0;
	int x0 = SW, y0 = SH, x1 = -1, y1 = -1;
	size_t i;
	long fbb = disp_bytes(), plb = disp_plane_bytes(), fr = stat_frames, t0 = stat_touch, e0 = stat_erase;
	uint8_t *p0 = malloc(PW * PH * 3 / 2), *p1 = malloc(PW * PH * 3 / 2);
	int have_plane;

	memcpy(copy, fb, n * 4);
	ui_crisp_redraw();
	ui_frame();
	/* the plane: what is shown now must equal a complete rewrite of the current soft frame */
	have_plane = !sim_plane_snapshot(p0);
	if (have_plane) {
		soft_rewrite();
		if (!sim_plane_snapshot(p1) && memcmp(p0, p1, PW * PH * 3 / 2)) {
			long pb = 0;

			for (i = 0; i < (size_t)(PW * PH * 3 / 2); i++)
				pb += p0[i] != p1[i];
			printf("verify %-20s plane: %ld stale bytes\n", where, pb);
			bad += pb;
		}
	}
	free(p0);
	free(p1);
	for (i = 0; i < n; i++)
		if (copy[i] != fb[i]) {
			int x = (int)(i % SW), y = SH - 1 - (int)(i / SW);

			bad++;
			if (x < x0) x0 = x;
			if (x > x1) x1 = x;
			if (y < y0) y0 = y;
			if (y > y1) y1 = y;
		}
	if (bad)
		printf("verify %-20s %ld stale pixels in (%d,%d)-(%d,%d)\n", where, bad, x0, y0, x1, y1);
	else
		printf("verify %-20s ok\n", where);
	free(copy);
	/* the full redraw is the check's own cost, not the menu's */
	k_fb += disp_bytes() - fbb;
	k_plane += disp_plane_bytes() - plb;
	k_frames += stat_frames - fr;
	k_touch += stat_touch - t0;
	k_erase += stat_erase - e0;
	return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *script = NULL, *out = ".";
	char line[256], path[600];
	int i, do_verify = 0, failures = 0;
	FILE *f;

	opt_sim = 1;
	assets = "luxmenu.dat";
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-g") || !strcmp(argv[i], "--graphics-only")) want_plane = 0;
		else if (!strcmp(argv[i], "--assets") && i + 1 < argc) assets = argv[++i];
		else if (!strcmp(argv[i], "--root") && i + 1 < argc) setenv("LUXMENU_ROOT", argv[++i], 1);
		else if (!strcmp(argv[i], "--script") && i + 1 < argc) script = argv[++i];
		else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
		else if (!strcmp(argv[i], "--lang") && i + 1 < argc) snprintf(opt_lang_cli, sizeof(opt_lang_cli), "%s", argv[++i]);
		else if (!strcmp(argv[i], "--verify")) do_verify = 1;
		else if (!strcmp(argv[i], "--intro")) opt_intro = 1;
		else if (!strcmp(argv[i], "--first-run")) opt_firstrun = 1;
		else if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else {
			fprintf(stderr, "usage: luxmenu-sim [-g] --root DIR --script FILE --out DIR [--verify]\n");
			return 2;
		}
	}
	if (getenv("LUXMENU_ROOT")) {
		char vb[600];

		snprintf(vb, sizeof(vb), "%s/vfboot", getenv("LUXMENU_ROOT"));
		setenv("VF_BOOT_DIR", vb, 0);
		setenv("VF_BOOT_REBOOT", "true", 0);
	}
	setup();
	snprintf(path, sizeof(path), "%s/stats-%s.txt", out, want_plane ? "plane" : "graphics");
	stats = fopen(path, "w");
	if (stats)
		fprintf(stats, "%-28s %9s %9s %6s %9s %9s %6s\n", "after key (until next key)", "fb bytes", "plane B", "frames",
			"drawn px", "erased px", "est ms");
	if (opt_intro) {
		run_until(sim_time);
	} else {
		run_until(sim_time + 50);
		media_scan();
		run_until(sim_time + 50);
	}
	f = script ? fopen(script, "r") : NULL;
	while (f && fgets(line, sizeof(line), f)) {
		char cmd[32], a[96] = "", b[32] = "";
		int n = sscanf(line, "%31s %95s %31s", cmd, a, b);

		if (n < 1 || cmd[0] == '#')
			continue;
		if (!strcmp(cmd, "key")) {
			int k = key_by_name(a), hold = n > 2 ? atoi(b) : 80;

			if (!k) { fprintf(stderr, "unknown key %s\n", a); continue; }
			sim_key(k, sim_time, (uint32_t)hold);
			run_until(sim_time + (uint32_t)hold + 1);
		} else if (!strcmp(cmd, "down")) {	/* press now, release after HOLD; the script goes on */
			int k = key_by_name(a);

			if (k)
				sim_key(k, sim_time, (uint32_t)(n > 2 ? atoi(b) : 80));
		} else if (!strcmp(cmd, "ptr")) {	/* ptr DX DY: a pointer move now (device units) */
			sim_ptr(atoi(a), atoi(b), sim_time);
			run_until(sim_time + 17);
		} else if (!strcmp(cmd, "ctl")) {	/* ctl LINE: a line of the control FIFO, as main() takes it */
			char *l = strstr(line, "ctl") + 3, *nl = strchr(l, '\n');

			if (nl)
				*nl = 0;
			while (*l == ' ')
				l++;
			if (!ui_laser_ctl(l)) {
				if (power_wake_for(l))
					power_menu(PA_WAKE, ui_is_suspended());
				ui_ctl(l);
			}
			run_until(sim_time);
		} else if (!strcmp(cmd, "hdmi")) {	/* hdmi PLUGGED STREAM: a cable in or out, a source on or off */
			FILE *h = fopen(sys_path("/sys/devices/platform/hc16xx-hdmirx/status"), "w");

			if (h) {
				fprintf(h, "state=%s\nstream=%d\nplugged=%d\n", atoi(b) ? "locked" : "off", atoi(b), atoi(a));
				fclose(h);
			}
			run_until(sim_time);
		} else if (!strcmp(cmd, "wait")) {
			run_until(sim_time + (uint32_t)atoi(a));
		} else if (!strcmp(cmd, "await") && !strcmp(a, "boot")) {
			/* The real vf-boot helper runs on wall time. Sample the ready UI
			 * at the same simulated animation time on both architectures. */
			for (int i = 0; SI.boot.state == BOOT_READING && i < 600; i++) {
				usleep(5000);
				ui_tick();
			}
			if (SI.boot.state != BOOT_READY) {
				fprintf(stderr, "await boot: status unavailable\n");
				failures++;
			}
			ui_frame();
		} else if (!strcmp(cmd, "shot")) {
#ifdef LUXMENU_NO_ZLIB
			snprintf(path, sizeof(path), "%s/%s.ppm", out, a);
#else
			snprintf(path, sizeof(path), "%s/%s.png", out, a);
#endif
			disp_shot(path);
			if (do_verify)
				failures += verify(a);
		} else if (!strcmp(cmd, "verify")) {
			failures += verify(a[0] ? a : "check");
		} else if (!strcmp(cmd, "set")) {
			ui_debug_set(a, atoi(b));
		} else if (!strcmp(cmd, "lang")) {
			if (i18n_set(a, 0) == 0) {
				apps_scan(opt_lang);
				ui_full_redraw();
				ui_frame();
			}
		} else if (!strcmp(cmd, "label")) {
			stat_flush();
			fprintf(stderr, "luxmenu-sim: label %s at %ld scene passes\n", a, stat_scenes);
			snprintf(k_label, sizeof(k_label), "%s", a);
		}
	}
	stat_flush();
	if (f)
		fclose(f);
	if (stats)
		fclose(stats);
	printf("frames %ld, framebuffer bytes %ld, plane bytes %ld, %s\n", stat_frames, disp_bytes(), disp_plane_bytes(),
	       failures ? "VERIFY FAILED" : "verify ok");
	return failures ? 1 : 0;
}
#endif
