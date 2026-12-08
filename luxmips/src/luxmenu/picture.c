/* SPDX-License-Identifier: GPL-2.0-only */
/* Picture (Settings > Display): brightness, colour balance, saturation and contrast in the
 * display engine's picture-quality (PQ) block, saved to /var/lib/luxmips/picture by
 * picture_tick() once the preview has settled. The D3100 PQ gain is after the mixer. Fbdev's ENHANCE only changes graphics.
 * See docs/linux/reverse/DE_PQ.md. The loader owns the clock, route and profile. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "lm.h"
#include "picture.h"
#include "settings_file.h"

#define PREF "/var/lib/luxmips/picture"
#define BOOT_BASE "/run/luxmenu-picture-base"
#define SETTLE_MS 500
#define GAIN (0x34 / 4)

static volatile uint32_t *sys, *pq;
static uint32_t base, last_gain, changed_at;
static int active, bright = 50, balance, saved_bright = 50, saved_balance;
static int vblank_defer, gain_dirty, sat_dirty, contrast_dirty;
static uint32_t gain_pending, sat_pending[5];
static int contrast_pending;

#ifdef LUXMENU_SIM
static uint32_t sim_sys[1024] = { [0x448 / 4] = 0x005ff003 };
static uint32_t sim_pq[1024] = { [0] = 0x3f, [4] = 0x800015e4, [16] = 0xc004081d,
	[28] = 0x41000000, [29] = 0x41000000, [30] = 0x41000000, [8] = 0x001e040e, [9] = 0x1fff0000, [10] = 0x000003f2, [11] = 0x00030001, [12] = 0x00000420, [GAIN] = 0x00808080 };
static void map_registers(void) { sys = sim_sys; pq = sim_pq; }
uint32_t picture_sim_gain(void) { return sim_pq[GAIN]; }
#else
static void map_registers(void)
{
	const char compat[] = "hichip,hc16xx-d3100";
	char first[sizeof(compat)];
	int fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	ssize_t n = read(fd, first, sizeof(first));
	close(fd);
	if (n != sizeof(first) || memcmp(first, compat, sizeof(first))) return;

	fd = open("/dev/mem", O_RDWR | O_CLOEXEC | O_SYNC);
	if (fd < 0) return;
	sys = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x18800000);
	pq = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18836000);
	close(fd);
	if (sys == MAP_FAILED) sys = NULL;
	if (pq == MAP_FAILED) pq = NULL;
}
#endif

static int routed(void)
{
	return sys && pq && !(sys[0x8c / 4] & (1u << 14)) &&
	       (sys[0x448 / 4] & 0xf030) == 0xf000 && (pq[0] & 9) == 9;
}

/* 50 preserves the calibrated gain. Endpoints scale it to 25% and 175%.
 * PQ packs R, G, B starting at the least significant byte; keep bits 31:24. */
static uint32_t gain_for(int b, int w)
{
	static const int scales[PIC_BALANCES][3] = {{128,128,128},{128,120,104},{104,120,128}};
	uint32_t result = base & 0xff000000u;
	for (int ch = 0; ch < 3; ch++) {
		int g = (base >> (ch * 8)) & 255;
		g = (g * (50 + 3 * b) * scales[w][ch] + 12800) / 25600;
		result |= (uint32_t)(g > 255 ? 255 : g) << (ch * 8);
	}
	return result;
}

static int write_gain_now(uint32_t target)
{
	if (!routed() || pq[GAIN] != last_gain) return -1;
	if (target == last_gain) return 0;
	pq[GAIN] = target;
	if (pq[GAIN] != target) return -1;
	last_gain = target;
	return 0;
}

static int set_gain(uint32_t target)
{
	if (!routed() || pq[GAIN] != last_gain) return -1;
	if (vblank_defer) {
		gain_pending = target;
		gain_dirty = (target != last_gain);
		return 0;
	}
	if (target == last_gain) return 0;
	disp_frame_wait(NULL, 0);
	return write_gain_now(target);
}

static int valid(int b, int w)
{
	return b >= 0 && b <= 100 && b % 5 == 0 && w >= 0 && w < PIC_BALANCES;
}

static int known_gain(uint32_t word)
{
	for (int w = 0; w < PIC_BALANCES; w++)
		for (int b = 0; b <= 100; b += 5)
			if (gain_for(b, w) == word) return 1;
	return 0;
}

/* Saturation acts on the loader's calibrated RGB matrix after mixing. Q10
 * coefficients occupy 13 bits per halfword. Keep the other register bits. */
#define MATRIX_BASE "/run/luxmenu-matrix-base"
#define SAT_PREF "/var/lib/luxmips/saturation"
static uint32_t matrix_base[5], matrix_last[5], saturation_changed;
static int matrix_active, saturation = 50, saved_saturation = 50;

static int matrix_matches(const uint32_t words[5])
{
	if (!routed() || !(pq[0] & 4)) return 0;
	for (int i = 0; i < 5; i++) if (pq[8+i] != words[i]) return 0;
	return 1;
}

static int coeff(int i)
{
	int v = (matrix_base[i / 2] >> ((i % 2) * 16)) & 0x1fff;
	return v >= 4096 ? v - 8192 : v;
}

static void matrix_for(int value, uint32_t words[5])
{
	memcpy(words, matrix_base, sizeof(matrix_base));
	for (int col = 0; col < 3; col++) {
		/* Rec. 709 luma with weights summing to 256. Mix in linear RGB. */
		int luma = 54 * coeff(col) + 183 * coeff(3+col) + 19 * coeff(6+col);
		for (int row = 0; row < 3; row++) {
			int i = row * 3 + col, shift = (i % 2) * 16;
			int sum = coeff(i) * value * 256 + luma * (50-value);
			int v = (sum + (sum >= 0 ? 6400 : -6400)) / 12800;
			if (v < -4096) v = -4096;
			if (v > 4095) v = 4095;
			words[i/2] &= ~(0x1fffu << shift);
			words[i/2] |= ((uint32_t)v & 0x1fff) << shift;
		}
	}
}

static int write_saturation_now(const uint32_t target[5])
{
	if (!matrix_matches(matrix_last)) return -1;
	if (!memcmp(target, matrix_last, sizeof(uint32_t) * 5)) return 0;
	for (int i = 0; i < 5; i++) pq[8+i] = target[i];
	if (!matrix_matches(target)) return -1;
	memcpy(matrix_last, target, sizeof(matrix_last));
	return 0;
}

static int apply_saturation(int value)
{
	uint32_t target[5];
	matrix_for(value, target);
	if (!matrix_matches(matrix_last)) return -1;
	if (vblank_defer) {
		memcpy(sat_pending, target, sizeof(sat_pending));
		sat_dirty = memcmp(target, matrix_last, sizeof(target)) != 0;
		return 0;
	}
	if (!memcmp(target, matrix_last, sizeof(target))) return 0;
	disp_frame_wait(NULL, 0);
	return write_saturation_now(target);
}

static int valid_sat(int v) { return v >= 0 && v <= 100 && !(v % 5); }

static void init_saturation(void)
{
	char text[80], extra;
	matrix_active = 0;
	if (!routed() || !(pq[0] & 4)) return;
	for (int i = 0; i < 5; i++) matrix_last[i] = pq[8+i];
	FILE *f = fopen(sys_path(MATRIX_BASE), "r");
	if (f) {
		int ok = fgets(text, sizeof(text), f) && sscanf(text, "%8x %8x %8x %8x %8x %c",
			&matrix_base[0], &matrix_base[1], &matrix_base[2], &matrix_base[3], &matrix_base[4], &extra) == 5;
		fclose(f);
		if (!ok) return;
		int found = 0;
		for (int v = 0; v <= 100 && !found; v += 5) {
			uint32_t candidate[5];
			matrix_for(v, candidate);
			found = !memcmp(candidate, matrix_last, sizeof(candidate));
		}
		if (!found) return;
	} else {
		if (errno != ENOENT) return;
		memcpy(matrix_base, matrix_last, sizeof(matrix_base));
		snprintf(text, sizeof(text), "%08x %08x %08x %08x %08x\n",
			matrix_base[0], matrix_base[1], matrix_base[2], matrix_base[3], matrix_base[4]);
		if (settings_save_text(MATRIX_BASE, text)) return;
	}
	saved_saturation = 50;
	f = fopen(sys_path(SAT_PREF), "r");
	if (f) {
		int v, ok = fgets(text, sizeof(text), f) && sscanf(text, "%d %c", &v, &extra) == 1 && valid_sat(v);
		fclose(f);
		if (!ok) return;
		saved_saturation = v;
	} else if (errno != ENOENT) return;
	if (apply_saturation(saved_saturation)) return;
	saturation = saved_saturation;
	matrix_active = 1;
}

int picture_saturation_available(void) { return matrix_active; }
int picture_saturation(void) { return saturation; }
int picture_set_saturation(int v)
{
	if (!matrix_active || !valid_sat(v)) return -1;
	if (apply_saturation(v)) { matrix_active = 0; return -1; }
	if (v != saturation) { saturation = v; saturation_changed = now_ms(); }
	return 0;
}

static int saturation_tick(uint32_t now, int force)
{
	if (!matrix_active || saved_saturation == saturation) return INT_MAX;
	uint32_t age = now - saturation_changed;
	if (!force && age < SETTLE_MS) return SETTLE_MS - age;
	char text[16];
	snprintf(text, sizeof(text), "%d\n", saturation);
	if (!matrix_matches(matrix_last)) { matrix_active = 0; return -1; }
	if (settings_save_text(SAT_PREF, text)) {
		if (apply_saturation(saved_saturation)) matrix_active = 0;
		saturation = saved_saturation;
		return -1;
	}
	saved_saturation = saturation;
	return INT_MAX;
}

/* The final RGB gamma LUT is after gain and matrix. Adjust its output code
 * around grey 128, preserving their calibration and the user's white balance.
 * The hardware's LUT ports return the selected address, not all table entries.
 * The neutral curve below is the standard profile in the installed loader and
 * SDK setup/setting/color_temp.c. Only use it with its identified profile. */
#define CONTRAST_PREF "/var/lib/luxmips/contrast"
#define CONTRAST_OWNER "/run/luxmenu-contrast-owned"
static const int16_t standard_gamma[131] = {
	-23, 0, 23, 32, 40, 46, 51, 56, 60, 65, 68, 72, 76, 79, 82, 85,
	88, 91, 94, 96, 99, 102, 104, 107, 109, 111, 114, 116, 118, 120, 122, 124,
	126, 128, 130, 132, 134, 136, 138, 140, 142, 143, 145, 147, 149, 150, 152, 154,
	155, 157, 158, 160, 162, 163, 165, 166, 168, 169, 171, 172, 174, 175, 177, 178,
	180, 181, 182, 184, 185, 186, 188, 189, 190, 192, 193, 194, 196, 197, 198, 200,
	201, 202, 203, 205, 206, 207, 208, 209, 211, 212, 213, 214, 215, 217, 218, 219,
	220, 221, 222, 223, 225, 226, 227, 228, 229, 230, 231, 232, 233, 235, 236, 237,
	238, 239, 240, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253,
	254, 255, 256,
};
static int contrast_ready, contrast_grade = 50, saved_contrast = 50;
static uint32_t contrast_changed;
#ifdef LUXMENU_SIM
static uint32_t sim_gamma[3][66];
#endif

static int gamma_routed(void)
{
	return routed() && (pq[0] & 0x3f) == 0x3f && pq[4] == 0x800015e4 && pq[16] == 0xc004081d;
}

/* /etc/luxmips/loader is the loader's VFBOOT:/vf320.loader, "OmniBoot <stamp> · DDR3-<MHz>".
 * The stamp is the package version, YYMMDDhhmm, and only grows; OmniBoot has set up the
 * standard profile since 2611171204, so any later stamp is accepted (the register checks in
 * known_gamma_profile() still decide). Earlier loaders and other text are not. */
#define FIRST_PROFILE_LOADER 2611171204ull
static int loader_sets_standard_profile(const char *line)
{
	unsigned long long stamp = 0;
	int digits = 0;
	if (strncmp(line, "OmniBoot ", 9)) return 0;
	for (line += 9; *line >= '0' && *line <= '9' && digits < 10; line++, digits++)
		stamp = stamp * 10 + (unsigned)(*line - '0');
	return digits == 10 && *line == ' ' && stamp >= FIRST_PROFILE_LOADER;
}

static int known_gamma_profile(void)
{
	static const uint32_t calibration[5] = { 0x001e040e, 0x1fff0000, 0x000003f2, 0x00030001, 0x00000420 };
	if (!matrix_active || !gamma_routed()) return 0;
	for (unsigned i = 0; i < 5; i++)
		if ((matrix_base[i] & (i == 4 ? 0x1fffu : 0x1fff1fffu)) != calibration[i]) return 0;
	for (unsigned ch = 0; ch < 3; ch++) if ((pq[28+ch] & 0x7f000000u) != 0x41000000u) return 0;
	FILE *f = fopen(sys_path("/etc/luxmips/loader"), "r");
	if (!f) return 0;
	char line[128];
	int ok = fgets(line, sizeof(line), f) && loader_sets_standard_profile(line);
	fclose(f);
	return ok;
}

static int gamma_code(unsigned index, int grade)
{
	int delta = (standard_gamma[index] - 128) * (grade + 50);
	int result = 128 + (delta + (delta < 0 ? -50 : 50)) / 100;
	/* The two guard knots lie outside the legal 8-bit output interval. */
	if (index > 0 && index < 130) return result < 0 ? 0 : result > 255 ? 255 : result;
	return result;
}

static uint32_t gamma_word(unsigned addr, int grade)
{
	unsigned i = addr * 2;
	uint32_t lo = (uint32_t)gamma_code(i, grade) & 0xfff;
	uint32_t hi = i + 1 < 131 ? (uint32_t)gamma_code(i + 1, grade) & 0xfff : 0;
	return (1u << 31) | addr << 24 | hi << 12 | lo;
}

static int write_contrast_now(int grade)
{
	uint32_t words[66];
	for (unsigned i = 0; i < 66; i++) words[i] = gamma_word(i, grade);
	if (!gamma_routed()) return -1;
	/* The vendor programs the LUT in blanking with gamma bypassed and puts
	 * the original stage-enable bits back. Source mux, offsets and gain stay put. */
	uint32_t ctrl = pq[0];
	pq[0] = ctrl & ~(1u << 5);
	for (unsigned ch = 0; ch < 3; ch++)
		for (unsigned i = 0; i < 66; i++) {
			pq[28+ch] = words[i];
#ifdef LUXMENU_SIM
			sim_gamma[ch][i] = words[i];
#endif
		}
	__sync_synchronize();
	pq[0] = ctrl;
	if (pq[0] != ctrl) return -1;
	for (unsigned ch = 0; ch < 3; ch++) if ((pq[28+ch] & 0x7f000000u) != 0x41000000u) return -1;
	return 0;
}

static int apply_contrast(int grade)
{
	if (vblank_defer) {
		if (!gamma_routed()) return -1;
		contrast_pending = grade;
		contrast_dirty = 1;
		return 0;
	}
	disp_frame_wait(NULL, 0);
	return write_contrast_now(grade);
}

void picture_flush_vblank(void)
{
	if (gain_dirty) {
		gain_dirty = 0;
		if (write_gain_now(gain_pending) < 0) active = 0;
	}
	if (sat_dirty) {
		sat_dirty = 0;
		if (write_saturation_now(sat_pending) < 0) matrix_active = 0;
	}
	if (contrast_dirty) {
		contrast_dirty = 0;
		if (write_contrast_now(contrast_pending) < 0) contrast_ready = 0;
	}
}

void picture_set_vblank_defer(int on)
{
	vblank_defer = on;
	if (!on && (gain_dirty || sat_dirty || contrast_dirty)) {
		disp_frame_wait(NULL, 0);
		picture_flush_vblank();
	}
}

static void init_contrast(void)
{
	contrast_ready = 0;
	if (!known_gamma_profile()) return;
	FILE *f = fopen(sys_path(CONTRAST_PREF), "r");
	char text[8], *end;
	saved_contrast = 50;
	if (f) {
		if (fgets(text, sizeof(text), f) && fgetc(f) == EOF) {
			long v = strtol(text, &end, 10);
			if (end != text && (*end == '\0' || !strcmp(end, "\n")) && v >= 0 && v <= 100 && valid_sat(v))
				saved_contrast = v;
		}
		fclose(f);
	} else if (errno != ENOENT) return;
	int owned = !access(sys_path(CONTRAST_OWNER), F_OK);
	if ((saved_contrast != 50 || owned) && apply_contrast(saved_contrast)) return;
	contrast_grade = saved_contrast;
	contrast_ready = 1;
}

int picture_contrast_available(void) { return contrast_ready; }
int picture_contrast(void) { return contrast_grade; }

int picture_set_contrast(int value)
{
	if (!contrast_ready || !valid_sat(value)) return -1;
	if (value == contrast_grade) return 0;
	if (access(sys_path(CONTRAST_OWNER), F_OK) && settings_save_text(CONTRAST_OWNER, "1\n")) return -1;
	if (apply_contrast(value)) { contrast_ready = 0; return -1; }
	contrast_grade = value;
	contrast_changed = now_ms();
	return 0;
}

static int contrast_tick(uint32_t now, int force)
{
	if (!contrast_ready || saved_contrast == contrast_grade) return INT_MAX;
	uint32_t age = now - contrast_changed;
	if (!force && age < SETTLE_MS) return SETTLE_MS - age;
	char text[8];
	snprintf(text, sizeof(text), "%d\n", contrast_grade);
	if (settings_save_text(CONTRAST_PREF, text)) {
		if (apply_contrast(saved_contrast)) contrast_ready = 0;
		contrast_grade = saved_contrast;
		return -1;
	}
	saved_contrast = contrast_grade;
	return INT_MAX;
}

/* ---------------------------------------------------------------- through black
 * App changes go through black: the post-mixer gain (it scales the video plane and both
 * graphics layers alike) goes down before an app ends and up again over the menu's first
 * frame. The gain to come back to is written to FADE_MARK before the first step down, so a
 * menu that dies while dark is bright again at its next start (picture_init). */
#define FADE_MARK "/run/luxmenu-fade"
static int fade_level = 256;

static uint32_t gain_scaled(uint32_t g, int level)
{
	uint32_t out = g & 0xff000000u;
	for (int ch = 0; ch < 3; ch++)
		out |= (uint32_t)((((g >> (ch * 8)) & 255) * (unsigned)level) >> 8) << (ch * 8);
	return out;
}

void picture_dim(int level)
{
	if (!routed())
		return;
	if (level >= 256) {
		if (fade_level < 256) {
			pq[GAIN] = last_gain;
			unlink(sys_path(FADE_MARK));
		}
		fade_level = 256;
		return;
	}
	if (fade_level >= 256) {
		char line[16];
		if (pq[GAIN] != last_gain) /* a gain that is not ours: leave it */
			return;
		snprintf(line, sizeof(line), "%08x\n", last_gain);
		if (settings_save_text(FADE_MARK, line) < 0)
			return;
	}
	pq[GAIN] = gain_scaled(last_gain, level < 0 ? 0 : level);
	fade_level = level < 0 ? 0 : level;
}

int picture_dimmed(void) { return fade_level < 256; }

void picture_fade(int from, int to, int ms)
{
#ifdef LUXMENU_SIM
	(void)from;
	(void)ms;
	picture_dim(to);
#else
	int steps = ms / 16 < 1 ? 1 : ms / 16;
	for (int i = 1; i <= steps; i++) {
		int t = i * 256 / steps;
		t = t * t * (768 - 2 * t) >> 16; /* smoothstep */
		picture_dim(from + (to - from) * t / 256);
		if (i < steps)
			usleep(16000);
	}
#endif
}

static void flush_on_exit(void) { picture_dim(256); picture_tick(now_ms(), 1); }

void picture_init(void)
{
	char line[64], extra;
	unsigned int boot_gain;
	static int cleanup_registered;
	map_registers();
	active = 0;
	matrix_active = 0;
	contrast_ready = 0;
	if (!routed()) return;
	FILE *f = fopen(sys_path(FADE_MARK), "r"); /* the last menu ended dark: its gain back first */
	if (f) {
		if (fgets(line, sizeof(line), f) && sscanf(line, "%8x %c", &boot_gain, &extra) == 1)
			pq[GAIN] = boot_gain;
		fclose(f);
		unlink(sys_path(FADE_MARK));
	}
	fade_level = 256;
	last_gain = pq[GAIN];
	f = fopen(sys_path(BOOT_BASE), "r");
	if (f) {
		int ok = fgets(line, sizeof(line), f) && sscanf(line, "%8x %c", &boot_gain, &extra) == 1;
		fclose(f);
		if (!ok) return;
		base = boot_gain;
		if (!known_gain(last_gain)) return;
	} else {
		if (errno != ENOENT) return;
		base = last_gain;
		snprintf(line, sizeof(line), "%08x\n", base);
		if (settings_save_text(BOOT_BASE, line) < 0) return;
	}
	if (!(base & 255) || !(base & 0xff00) || !(base & 0xff0000)) return;
	saved_bright = 50;
	saved_balance = PIC_NEUTRAL;
	f = fopen(sys_path(PREF), "r");
	if (f) {
		int b, w;
		if (fgets(line, sizeof(line), f) && sscanf(line, "%d %d %c", &b, &w, &extra) == 2 && valid(b,w)) {
			saved_bright = b;
			saved_balance = w;
		}
		fclose(f);
	} else if (errno != ENOENT) return;
	if (set_gain(gain_for(saved_bright, saved_balance)) < 0) return;
	bright = saved_bright;
	balance = saved_balance;
	active = 1;
	init_saturation();
	init_contrast();
	if (!cleanup_registered) {
		atexit(flush_on_exit);
		cleanup_registered = 1;
	}
}

int picture_available(void) { return active; }
int picture_brightness(void) { return bright; }
int picture_balance(void) { return balance; }

int picture_set(int b, int w)
{
	if (!active || !valid(b, w)) return -1;
	if (set_gain(gain_for(b, w)) < 0) { active = 0; return -1; }
	bright = b;
	balance = w;
	changed_at = now_ms();
	return 0;
}

static int gain_tick(uint32_t now, int force)
{
	if (!active || (bright == saved_bright && balance == saved_balance)) return INT_MAX;
	uint32_t age = now - changed_at;
	if (!force && age < SETTLE_MS) return SETTLE_MS - age;
	char line[40];
	snprintf(line, sizeof(line), "%d %d\n", bright, balance);
	if (settings_save_text(PREF, line) < 0) {
		if (set_gain(gain_for(saved_bright, saved_balance)) < 0) active = 0;
		bright = saved_bright;
		balance = saved_balance;
		return -1;
	}
	saved_bright = bright;
	saved_balance = balance;
	return INT_MAX;
}

int picture_tick(uint32_t now, int force)
{
	if (force && (gain_dirty || sat_dirty || contrast_dirty)) {
		disp_frame_wait(NULL, 0);
		picture_flush_vblank();
	}
	int gain = gain_tick(now, force);
	int sat = saturation_tick(now, force);
	int contrast = contrast_tick(now, force);
	int earliest = gain < sat ? gain : sat;
	return contrast < earliest ? contrast : earliest;
}
