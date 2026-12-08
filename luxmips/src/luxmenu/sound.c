/* SPDX-License-Identifier: GPL-2.0-only */
/* Sound profile (Settings > Sound): a mode with its bass and treble, or User levels, sent to
 * the snd_vf320 driver's `tone` parameter at once and saved to /var/lib/luxmips/sound-profile
 * by tone_tick() 500 ms after the last change (at once when forced).
 * With Enhanced sound on (the "dsp" key of /etc/luxaud.conf, 1 or 2) the driver's shelves stay
 * flat ("0 0": they lift what the small speaker cannot play) and the levels go to the players'
 * luxsound stage instead, as tone_bass, tone_treble and tone_voice in the same file
 * (luxsound_tone: the 150 Hz band, the harmonics and the shelf); the players see the file
 * change within 0.5 s. Off: the driver's shelves as before, no tone keys in the file. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "settings_file.h"
#include "sound.h"
#include "../luxsound.h"

static uint32_t tone_clock_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)((uint64_t)t.tv_sec * 1000ULL + (uint64_t)(t.tv_nsec / 1000000));
}

static const char params[] = "/sys/module/snd_vf320/parameters/tone";
static const char pref[] = "/var/lib/luxmips/sound-profile";
static const char conf[] = "/etc/luxaud.conf";
enum { STANDARD, MUSIC, MOVIE, SPORTS, VOICE, NIGHT, USER, MODES };
static const char *const names[MODES] = {
	"Standard", "Music", "Movie", "Sports", "Voice", "Night", "User"
};
static const char *const mode_keys[MODES] = {
	"snd.mode.standard", "snd.mode.music", "snd.mode.movie",
	"snd.mode.sports",   "snd.mode.voice", "snd.mode.night",
	"snd.mode.user"
};
/* Golden's final driver settings, plus Voice (clear speech) and Night (soft bass). */
static const int levels[USER][2] = {
	{0, 0}, {5, 5}, {8, 5}, {-3, -3}, {-4, 6}, {-6, -2}
};
struct tone_choice { int mode, bass, treble; };
static struct tone_choice choice, saved_choice;
static int applied, defer_save, tone_dirty;
static int dsp = -1;		/* luxaud.conf "dsp": Enhanced sound off, on, night; -1 = not read yet */
static int conf_unsynced;	/* the file was written without fsync (a key held down) */
static uint32_t changed_at;

static int bass_of(struct tone_choice c) { return c.mode==USER ? c.bass : levels[c.mode][0]; }
static int treble_of(struct tone_choice c) { return c.mode==USER ? c.treble : levels[c.mode][1]; }

int tone_enhance_get(void)
{
	if (dsp < 0) {
		FILE *f = fopen(sys_path(conf), "re");
		char ln[160];
		int v;
		dsp = 1;
		if (f) {
			while (fgets(ln, sizeof(ln), f))
				if (sscanf(ln, " dsp = %d", &v) == 1) dsp = v < 0 ? 0 : v > 2 ? 2 : v;
			fclose(f);
		}
	}
	return dsp;
}

/* /etc/luxaud.conf: its other lines kept, then dsp and, with it on, the tone (only when that
 * changes the file; fsync when sync, else tone_tick's save does it) */
static int conf_write(struct tone_choice c, int sync)
{
	char old[2048], keep[2048], ln[160], key[32], tmp[600];
	size_t n = 0, o = 0;
	int d = tone_enhance_get();
	const char *path = sys_path(conf);
	FILE *f;
	keep[0] = 0;
	if ((f = fopen(path, "re"))) {
		while (fgets(ln, sizeof(ln), f)) {
			size_t l = strlen(ln);
			if (o + l < sizeof(old)) { memcpy(old + o, ln, l); o += l; }
			if ((sscanf(ln, " %31[a-z0-9_] =", key) == 1 &&
			     (!strcmp(key, "dsp") || !strncmp(key, "tone_", 5))) || n + l + 1 >= sizeof(keep))
				continue;
			memcpy(keep + n, ln, l + 1);
			n += l;
		}
		fclose(f);
	}
	old[o] = 0;
	if (n && keep[n - 1] != '\n' && n + 1 < sizeof(keep)) { /* a hand-edited last line without its newline */
		keep[n++] = '\n';
		keep[n] = 0;
	}
	char text[2300];
	if (d)
		snprintf(text, sizeof(text), "%sdsp = %d\ntone_bass = %d\ntone_treble = %d\ntone_voice = %d\n",
			 keep, d, bass_of(c), treble_of(c), c.mode == VOICE);
	else
		snprintf(text, sizeof(text), "%sdsp = 0\n", keep);
	if (!strcmp(text, old)) {
		if (sync && conf_unsynced) {
			int fd = open(path, O_RDONLY | O_CLOEXEC);
			if (fd >= 0) { fsync(fd); close(fd); }
			conf_unsynced = 0;
		}
		return 0;
	}
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "we"))) return -1;
	int ok = fputs(text, f) >= 0 && fflush(f) == 0 && (!sync || fsync(fileno(f)) == 0);
	if (fclose(f) || !ok || rename(tmp, path)) { unlink(tmp); return -1; }
	conf_unsynced = !sync; /* a power cut after the switch must not leave an empty file */
	return 0;
}

/* the driver's shelves: the levels, or flat while luxsound has them */
static int send_driver(struct tone_choice c)
{
	char buf[28];
	int len = snprintf(buf, sizeof(buf), "%d %d\n", tone_enhance_get() ? 0 : bass_of(c),
			   tone_enhance_get() ? 0 : treble_of(c));
	/* sysfs validates both levels in one write. O_TRUNC also permits regular
	 * files in the host simulator to emulate this small attribute exactly. */
	int fd = open(sys_path(params), O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd < 0) return -1;
	ssize_t n;
	do { n = write(fd, buf, len); } while (n < 0 && errno == EINTR);
	int closed = close(fd);
	return n == len && !closed ? 0 : -1;
}

/* both: the driver and luxaud.conf */
static int send_tone(struct tone_choice c, int sync)
{
	int r = send_driver(c);
	return conf_write(c, sync) ? -1 : r;
}

void tone_enhance_set(int on)
{
	dsp = on < 0 ? 0 : on > 2 ? 2 : on;
	conf_write(choice, 1);
	applied = !send_driver(choice);
}

static void flush_tone(void) { tone_tick(0, 1); }

void tone_init(void)
{
	static int registered;
	struct tone_choice c = {0};
	char extra;
	FILE *f = fopen(sys_path(pref), "r");
	if (f) {
		if (fscanf(f, "%d %d %d %c", &c.mode, &c.bass, &c.treble, &extra) != 3 ||
		    c.mode < 0 || c.mode >= MODES || c.bass < -10 || c.bass > 10 ||
		    c.treble < -10 || c.treble > 10)
			c = (struct tone_choice){0};
		fclose(f);
	}
	choice = saved_choice = c;
	tone_dirty = 0;
	conf_write(c, 1);	/* (only when the file does not hold this tone yet) */
	applied = !send_driver(c);
	if (!registered) { atexit(flush_tone); registered = 1; }
}

void tone_set_defer(int on)
{
	defer_save = on;
	if (!on && tone_dirty) tone_tick(0, 1);
}

int tone_tick(uint32_t now, int force)
{
	if (!tone_dirty) return INT_MAX;
	uint32_t cur = now ? now : tone_clock_ms();
	uint32_t age = cur - changed_at;
	if (!force && age < 500) return (int)(500 - age);
	char text[32];
	snprintf(text, sizeof(text), "%d %d %d\n", choice.mode, choice.bass, choice.treble);
	if (settings_save_text(pref, text)) {
		choice = saved_choice;
		conf_write(choice, 1);
		applied = !send_driver(choice);
		tone_dirty = 0;
		return -1;
	}
	if (conf_unsynced) conf_write(choice, 1);
	saved_choice = choice;
	tone_dirty = 0;
	return INT_MAX;
}

int tone_available(void)
{
	if (access(sys_path(params), W_OK)) { applied = 0; return 0; }
	if (!applied) applied = !send_driver(choice);
	return applied;
}

int tone_get(int row)
{
	return row == TONE_MODE ? choice.mode : row == TONE_BASS ? bass_of(choice) : treble_of(choice);
}

int tone_mode_count(void) { return MODES; }
const char *tone_mode_name(void) { return names[choice.mode]; }
const char *tone_mode_key(int mode)
{
	return mode_keys[mode >= 0 && mode < MODES ? mode : 0];
}

int tone_change(int row, int key)
{
	struct tone_choice c = choice;
	int step = key == K_LEFT ? -1 : 1;
	if (!tone_available() || row<0 || row>=TONE_ROWS ||
	    (key!=K_LEFT && key!=K_RIGHT && key!=K_OK)) return -1;
	if (row == TONE_MODE) {
		c.mode = key == K_OK ? STANDARD : (c.mode + step + MODES) % MODES;
	} else {
		if (c.mode != USER) {
			c.bass = bass_of(choice);
			c.treble = treble_of(choice);
			c.mode = USER;
		}
		int *v = row == TONE_BASS ? &c.bass : &c.treble;
		if (key == K_OK)
			*v = 0;
		else if (*v + step >= -10 && *v + step <= 10)
			*v += step;
	}
	if (send_tone(c, 0)) return -1;
	if (defer_save) {
		choice = c;
		changed_at = tone_clock_ms();
		tone_dirty = 1;
		return 0;
	}
	char text[32];
	snprintf(text, sizeof(text), "%d %d %d\n", c.mode, c.bass, c.treble);
	if (settings_save_text(pref, text)) { conf_write(choice, 1); applied = !send_driver(choice); return -1; }
	if (conf_unsynced) conf_write(c, 1);
	choice = saved_choice = c;
	return 0;
}

/* Settings > Sound's curve with Enhanced sound on: what luxsound's stages do with this tone (the
 * EQ, the shelf, the dialogue band; built as the players build them, from luxaud.conf), dB * 16
 * at 33 points from 60 Hz to 12 kHz on a log scale. -1 with it off (the driver's shelves). */
static const uint16_t curve_hz[TONE_CURVE_N] = {
	60, 71, 84, 99, 116, 137, 162, 191, 226, 266, 314,
	371, 438, 516, 609, 719, 849, 1001, 1182, 1394, 1645, 1942,
	2291, 2704, 3191, 3766, 4444, 5244, 6188, 7302, 8617, 10169, 12000
};

int tone_curve(int16_t *db16)
{
	static struct luxsound s;
	static int16_t cache[TONE_CURVE_N];
	static int key = -1;
	int d = tone_enhance_get(), b = bass_of(choice), t = treble_of(choice), v = choice.mode == VOICE;
	int k = (b + 10) << 8 | (t + 10) << 3 | v << 2 | d;
	if (!d) return -1;
	if (k != key) {
		struct luxsound_cfg c;
		luxsound_conf(&c, sys_path(conf), "LUXAUD");
		c.dsp = d;
		c.night = d == 2;
		c.tone_bass = b;
		c.tone_treble = t;
		c.tone_voice = v;
		c.volume = c.conf = NULL;
		luxsound_init(&s, &c);
		for (int i = 0; i < TONE_CURVE_N; i++)
			cache[i] = (int16_t)(luxsound_resp_db(&s, curve_hz[i]) / 16);
		key = k;
	}
	memcpy(db16, cache, sizeof(cache));
	return 0;
}
