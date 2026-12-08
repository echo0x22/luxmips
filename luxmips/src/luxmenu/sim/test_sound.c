/* SPDX-License-Identifier: GPL-2.0-only */
/* sound.c against files in a temporary root: presets, User levels and their limits,
 * the saved profile, and the rollback when the save fails (Enhanced sound off: the driver's
 * shelves); then Enhanced sound on: the driver flat, the tone in luxaud.conf (its other lines
 * kept), the curve. */
#include "../sound.c"
#include <assert.h>
#include <sys/stat.h>

static char root[] = "/tmp/lux-sound.XXXXXX";
const char *sys_path(const char *path)
{
	static char name[160];
	snprintf(name, sizeof(name), "%s/%s", root, strrchr(path, '/') + 1);
	return name;
}

static void expect_file(const char *path, const char *line)
{
	char buf[40];
	FILE *f = fopen(sys_path(path), "r");
	assert(f && fgets(buf, sizeof(buf), f));
	assert(!strcmp(buf, line) && fgetc(f) == EOF);
	fclose(f);
}

static void expect_text(const char *path, const char *text)
{
	char buf[512];
	FILE *f = fopen(sys_path(path), "r");
	assert(f);
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = 0;
	fclose(f);
	if (strcmp(buf, text)) fprintf(stderr, "%s:\n%s\nwant:\n%s\n", path, buf, text);
	assert(!strcmp(buf, text));
}

int main(void)
{
	assert(mkdtemp(root));
	assert(!settings_save_text(conf, "dsp = 0\n"));
	tone_init();
	assert(!tone_available());
	assert(!settings_save_text(params, "0 0\n"));
	assert(tone_available());
	assert(!strcmp(tone_mode_name(), "Standard"));

	assert(!tone_change(TONE_MODE, K_RIGHT));
	expect_file(params, "5 5\n");
	assert(!tone_change(TONE_BASS, K_LEFT));
	assert(!strcmp(tone_mode_name(), "User"));
	expect_file(params, "4 5\n");
	assert(!tone_change(TONE_TREBLE, K_OK));
	expect_file(pref, "6 4 0\n");
	assert(!tone_change(TONE_MODE, K_OK));
	assert(!tone_change(TONE_MODE, K_LEFT));
	expect_file(params, "4 0\n");
	tone_init();
	assert(tone_get(TONE_BASS) == 4);
	assert(tone_get(TONE_TREBLE) == 0);

	for (int i = 0; i < 24; i++) {
		assert(!tone_change(TONE_BASS, K_RIGHT));
		assert(!tone_change(TONE_TREBLE, K_LEFT));
	}
	expect_file(params, "10 -10\n");
	assert(tone_change(TONE_TREBLE, K_BACK) < 0);
	assert(unlink(sys_path(pref)) == 0);
	assert(mkdir(sys_path(pref), 0700) == 0);
	assert(tone_change(TONE_BASS, K_OK) < 0);
	expect_file(params, "10 -10\n");
	assert(rmdir(sys_path(pref)) == 0);
	assert(!settings_save_text(pref, "1 99 8\n"));
	tone_init();
	expect_file(params, "0 0\n");
	assert(!strcmp(tone_mode_name(), "Standard"));

	/* Enhanced sound on: the driver flat, the levels in luxaud.conf, the user's lines kept */
	int16_t curve[TONE_CURVE_N], flat[TONE_CURVE_N];
	assert(tone_curve(curve) < 0);
	assert(!settings_save_text(conf, "# mine\nbass = 120\ndsp = 0\n"));
	tone_enhance_set(1);
	expect_file(params, "0 0\n");
	expect_text(conf, "# mine\nbass = 120\ndsp = 1\ntone_bass = 0\ntone_treble = 0\ntone_voice = 0\n");
	assert(!tone_curve(flat));
	assert(!tone_change(TONE_MODE, K_LEFT));	/* Custom */
	assert(!tone_change(TONE_MODE, K_LEFT));	/* Night */
	assert(!tone_change(TONE_MODE, K_LEFT));	/* Voice: -4 6 */
	expect_file(params, "0 0\n");
	expect_text(conf, "# mine\nbass = 120\ndsp = 1\ntone_bass = -4\ntone_treble = 6\ntone_voice = 1\n");
	assert(!tone_curve(curve));
	/* 150 Hz (point 6) down, 2.5 kHz (point 23) and 12 kHz up: dB * 16 */
	assert(curve[6] < flat[6] - 16 && curve[23] > flat[23] + 32 && curve[32] > flat[32] + 64);
	assert(!tone_change(TONE_BASS, K_RIGHT));	/* Custom -3 6, no Voice */
	expect_text(conf, "# mine\nbass = 120\ndsp = 1\ntone_bass = -3\ntone_treble = 6\ntone_voice = 0\n");
	tone_enhance_set(2);
	expect_text(conf, "# mine\nbass = 120\ndsp = 2\ntone_bass = -3\ntone_treble = 6\ntone_voice = 0\n");
	assert(tone_enhance_get() == 2);
	tone_enhance_set(0);
	expect_file(params, "-3 6\n");
	expect_text(conf, "# mine\nbass = 120\ndsp = 0\n");
	assert(tone_curve(curve) < 0);
	dsp = -1;					/* read again from the file */
	assert(tone_enhance_get() == 0);

	assert(unlink(sys_path(pref)) == 0);
	assert(unlink(sys_path(params)) == 0);
	assert(unlink(sys_path(conf)) == 0);
	assert(rmdir(root) == 0);
	puts("Sound controls passed preset, persistence, limits, failed-save rollback and Enhanced sound checks");
	return 0;
}
