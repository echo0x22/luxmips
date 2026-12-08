/* SPDX-License-Identifier: GPL-2.0-only */
/* luxterm-sim: the wall on the host. Recreates the design's terminal mockups from real byte
 * streams (sim/streams.py) through the same emulator, layout and painter as luxtermd, and
 * writes PNG screenshots:
 *   01-waiting  02-one  03-two  04-grid  05-many  (+ 06-flood: a dmesg-like flood, timed)
 * Usage: luxterm-sim [-d luxterm.dat] [-s sim/streams] [-o OUTDIR] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "lt.h"

static const char *streams = "sim/streams", *outdir = ".";

void host_send_size(int id, int cols, int rows) { wall_sess_resized(id, cols, rows); }

void facts_refresh(struct facts *f)
{
	snprintf(f->ip, sizeof(f->ip), "192.0.2.227");
	snprintf(f->ssid, sizeof(f->ssid), "Example-WiFi");
	snprintf(f->host, sizeof(f->host), "luxmips");
	snprintf(f->fp, sizeof(f->fp), "SHA256:Qm3fJ8vfOIForJXE0TugtOwTSzsrijTZbxf21dGfiT1Zw");
	snprintf(f->clock, sizeof(f->clock), "21:47");
}

static void feed(int id, const char *name)
{
	char path[512], buf[65536];
	FILE *f;
	size_t n;

	snprintf(path, sizeof(path), "%s/%s.bin", streams, name);
	f = fopen(path, "rb");
	if (!f) { perror(path); exit(1); }
	n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	wall_sess_output(id, (const uint8_t *)buf, n);
}

static int sess(const char *from, int lc, int lr)
{
	int c, r, id = wall_sess_new(from, "root", lc, lr, &c, &r);

	if (id < 0) { fprintf(stderr, "sim: session refused\n"); exit(1); }
	return id;
}

static void settle(void)		/* sizes are sent after 1 s, the highlight may move */
{
	sim_clock_advance(1100);
	wall_tick(now_ms());
	wall_tick(now_ms());
}

static void shot(const char *name)
{
	char path[512];
	uint32_t t0;

	sim_clock_advance(300);		/* morphs and the growing light path have finished */
	wall_tick(now_ms());
	wall_tick(now_ms());
	t0 = now_us();

	wall_paint(1);
	printf("%-10s full paint %5u us\n", name, now_us() - t0);
	snprintf(path, sizeof(path), "%s/%s.png", outdir, name);
	if (disp_shot(path)) { perror(path); exit(1); }
}

/* nothing is due on an idle wall: wall_tick must not keep asking to be called again at once */
static void idle_check(const char *name)
{
	int i, zeros = 0, r = 0;

	for (i = 0; i < 12; i++) {
		sim_clock_advance(i ? 1 : 70000);
		r = wall_tick(now_ms());
		zeros += r == 0;
	}
	{
		int j, small = 0;

		for (j = 0; j < 20; j++) {	/* then 2 s more in 100 ms steps: nothing may keep waking it */
			sim_clock_advance(100);
			r = wall_tick(now_ms());
			small += r >= 0 && r < 50;
		}
		if (small > 2 && strcmp(name, "waiting"))
			zeros = 99;
	}
	printf("%-10s idle: next deadline %d ms%s\n", name, r, zeros > 3 ? "  BUSY LOOP" : "");
	if (zeros > 3)
		exit(1);
}

static void mkdir_anim(void)
{
	char path[512];

	snprintf(path, sizeof(path), "%s/anim", outdir);
	mkdir(path, 0755);
}

/* the frames of a morph that has just started, at 60 Hz */
static void morph_frames(const char *name)
{
	char path[512];
	int f;

	mkdir_anim();
	for (f = 0; f < 20; f++) {
		sim_clock_advance(16);
		wall_tick(now_ms());
		snprintf(path, sizeof(path), "%s/anim/%s-%02d.png", outdir, name, f);
		disp_shot(path);
	}
}

static void end_all(void)
{
	int i;

	for (i = 0; i < MAXS; i++)
		wall_sess_end(i);
	sim_clock_advance(1100);
	wall_tick(now_ms());
}

int main(int argc, char **argv)
{
	const char *dat = "luxterm.dat";
	char seen[512];
	int o, a, b, c, d, e;

	const char *replay = NULL;

	while ((o = getopt(argc, argv, "d:s:o:r:")) != -1) {
		if (o == 'd') dat = optarg;
		else if (o == 's') streams = optarg;
		else if (o == 'o') outdir = optarg;
		else if (o == 'r') replay = optarg;	/* NAME: streams/NAME.bin into one 88x23 pane */
	}
	if (assets_load(dat))
		return 1;
	if (replay) {
		disp_sim_open();
		wall_init();
		a = sess("192.0.2.31", 88, 23);
		wall_show();
		settle();
		feed(a, replay);
		wall_debug(a, 1, 100, 100);
		wall_tick(now_ms());
		shot(replay);
		return 0;
	}
	snprintf(seen, sizeof(seen), "%s/.hint-seen", outdir);
	unlink(seen);
	setenv("LUXTERM_HINT_SEEN", seen, 1);
	disp_sim_open();
	wall_init();

	/* 1: waiting, the photon at 0.35 of its run (as mocked) */
	sim_clock_advance(2000 - now_ms() % 2000 + 700);
	wall_show();
	shot("01-waiting");

	/* 1b: the waiting screen's light over 3.2 s (every 4th frame of 60 Hz kept) */
	{
		char path[512];
		int f;
		long af0 = stat_anim_frames, au0 = stat_anim_us;

		mkdir_anim();
		for (f = 0; f < 192; f++) {
			sim_clock_advance(16);
			wall_tick(now_ms());
			if (f % 4 == 0) {
				snprintf(path, sizeof(path), "%s/anim/wait-%03d.png", outdir, f / 4);
				disp_shot(path);
			}
		}
		printf("waiting light: %ld frames, %ld us CPU each (host)\n", stat_anim_frames - af0,
			stat_anim_frames > af0 ? (stat_anim_us - au0) / (stat_anim_frames - af0) : 0);
	}

	/* 2: one session, luxfetch; the first-launch hint */
	a = sess("192.0.2.31", 120, 40);
	feed(a, "one");
	wall_debug(a, 12, -1, -1);
	wall_hide();
	wall_show();
	settle();
	shot("02-one");
	idle_check("one");
	end_all();
	idle_check("waiting");

	/* 3: two side by side: busybox top (activity) and a shell (typing: highlighted); the first
	 * comes out of the QR card, the second grows out of its slot (frames kept) */
	a = sess("192.0.2.31", 120, 40);
	morph_frames("join1");
	b = sess("192.0.2.42", 120, 40);
	morph_frames("join2");
	settle();
	feed(a, "top26");
	feed(b, "shell50");
	wall_debug(a, 34, -1, 300);
	wall_debug(b, 12, 100, 100);
	settle();
	wall_debug(a, 34, -1, 300);
	wall_debug(b, 12, 100, 100);
	wall_tick(now_ms());
	shot("03-two");
	wall_key(K_LEFT, 1, now_ms());		/* a pin, released 15 s later */
	idle_check("two");
	end_all();

	/* 4: three in 2 x 2, the fourth slot invites */
	a = sess("192.0.2.31", 120, 40);
	b = sess("192.0.2.42", 120, 40);
	c = sess("192.0.2.57", 120, 40);
	settle();
	feed(a, "top11");
	feed(b, "shell50");
	feed(c, "meminfo");
	wall_debug(a, 34, -1, 300);
	wall_debug(b, 12, -1, 5000);
	wall_debug(c, 3, 100, 100);
	wall_key(K_MENU, 1, now_ms());		/* a key: the card is not dimmed (60 s rule) */
	wall_tick(now_ms());
	shot("04-grid");
	end_all();

	/* 5: five: the main pane and a strip of four (cropped, not resized) */
	a = sess("192.0.2.31", 120, 40);
	b = sess("192.0.2.42", 120, 40);
	c = sess("192.0.2.57", 120, 40);
	e = sess("192.0.2.73", 120, 40);
	settle();
	feed(a, "top11");
	feed(b, "shell50");
	feed(c, "meminfo");
	feed(e, "ping");
	d = sess("192.0.2.64", 120, 40);
	wall_debug_focus(d);
	settle();
	feed(d, "fetch14");
	wall_debug(a, 34, -1, 300);
	wall_debug(b, 12, -1, 9000);
	wall_debug(c, 3, -1, 9000);
	wall_debug(e, 2, -1, 300);
	wall_debug(d, 1, 100, 100);
	wall_debug_focus(d);
	wall_tick(now_ms());
	shot("05-many");
	end_all();

	/* keys: OK zooms, a short BACK unzooms, PLAY holds, holding BACK shows the bar and leaves */
	{
		uint32_t t;

		a = sess("192.0.2.31", 120, 40);
		b = sess("192.0.2.42", 120, 40);
		settle();
		feed(a, "top26");
		feed(b, "shell50");
		wall_debug(b, 12, 100, 100);
		wall_tick(now_ms());
		wall_key(K_OK, 1, now_ms()); wall_key(K_OK, 0, now_ms());
		settle();
		feed(b, "fetch14");
		shot("07-zoom");
		t = now_ms();
		wall_key(K_BACK, 1, t);
		sim_clock_advance(150);
		wall_key(K_BACK, 0, now_ms());
		settle();
		printf("short BACK: %s\n", wall_leave_requested() ? "LEFT (wrong)" : "unzoomed, still shown");
		wall_key(K_PLAY, 1, now_ms());
		wall_tick(now_ms());
		feed(b, "meminfo");
		wall_tick(now_ms());
		shot("08-held");
		wall_key(K_PLAY, 1, now_ms());
		t = now_ms();
		wall_key(K_BACK, 1, t);
		sim_clock_advance(600);
		wall_tick(now_ms());
		shot("09-leave-bar");
		sim_clock_advance(450);
		wall_tick(now_ms());
		printf("BACK held 1 s: %s\n", wall_leave_requested() ? "leave requested" : "NOT LEFT (wrong)");
		wall_key(K_BACK, 0, now_ms());
		end_all();
	}

	/* 6b: four sessions flood at once after a typed command each (the device measurement) */
	{
		char line[160];
		int ss[4], i, j;
		long p0, c0, us0, f0, d0;

		for (i = 0; i < 4; i++) ss[i] = sess("192.0.2.31", 132, 43);
		settle();
		wall_paint(1);
		p0 = stat_paints; c0 = stat_chrome_us; us0 = stat_paint_us; f0 = stat_full; d0 = stat_dmg;
		for (i = 0; i < 4; i++) wall_sess_key(ss[i]);
		for (j = 0; j < 600; j++) {
			for (i = 0; i < 4; i++) {
				int k = snprintf(line, sizeof(line), "[%5d.%06d] usb 1-1: new high-speed USB device %d\r\n", j / 10, j * 7919 % 1000000, i);

				wall_sess_output(ss[i], (const uint8_t *)line, (size_t)k);
			}
			if (j % 20 == 19) {
				sim_clock_advance(70);
				wall_tick(now_ms());
			}
		}
		printf("4-flood: %ld paints, %ld us total, chrome %ld us, full %ld, damage rects %ld\n", stat_paints - p0, stat_paint_us - us0,
			stat_chrome_us - c0, stat_full - f0, stat_dmg - d0);
		end_all();
	}

	/* 6: a flood into one session (dmesg-like lines), painted with the 12 ms budget */
	{
		char line[160];
		int i, n = 0;
		uint32_t t0;
		long paints0;

		a = sess("192.0.2.31", 120, 40);
		settle();
		wall_paint(1);
		paints0 = stat_paints;
		t0 = now_us();
		for (i = 0; i < 2000; i++) {
			int k = snprintf(line, sizeof(line), "[%5d.%06d] usb 1-1: new high-speed USB device number %d using musb-hdrc\r\n", i / 10, i * 7919 % 1000000, i % 128);

			wall_sess_output(a, (const uint8_t *)line, (size_t)k);
			n += k;
			if (i % 50 == 49) {
				sim_clock_advance(70);
				wall_tick(now_ms());
			}
		}
		printf("flood: %d bytes, %ld paints, %u us total (parse + paint), max paint %u us\n", n, stat_paints - paints0, now_us() - t0, stat_max_paint_us);
		sim_clock_advance(200);
		wall_tick(now_ms());
		shot("06-flood");
	}
	printf("cells painted %ld, framebuffer rows flushed %ld MB\n", stat_cells, sim_flush_bytes >> 20);
	return 0;
}
