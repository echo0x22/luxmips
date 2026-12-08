/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMIPS system volume, shared by the luxvol daemon and every app that shows its own volume
 * control (games grab the remote and offer it in their "hold MENU" panel).
 *
 * 31 levels: 0 = silent; 1..25 = -66 dB .. 0 dB in 2.75 dB steps; 26..30 = up to +12 dB, which
 * the snd-vf320 driver reaches with a soft limiter instead of clipping (peak > 32768).
 * The gain is split over the driver's two knobs: the "peak" module parameter (linear, 32768 =
 * unity) and the ALSA "PCM Playback Volume" control (0..100, squared by the driver), so that
 * even the quiet end keeps resolution. State: /var/lib/luxmips/volume = "<level> <muted>".
 * No floating point here (the 74Kc has no FPU): the table was computed on the laptop. */
#ifndef LUXVOL_H
#define LUXVOL_H
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sound/asound.h>

#define LUXVOL_MAX	30
#define LUXVOL_UNITY	25
#define LUXVOL_DEFAULT	16
#define LUXVOL_STATE	"/var/lib/luxmips/volume"

static const struct { int peak, alsa, ddb; } luxvol_table[LUXVOL_MAX + 1] = {
	{      1,   0, -9990 },	/*  0: -inf dB */
	{   2063,   9,  -660 },	/*  1: -66.0 dB */
	{   2063,  10,  -632 },	/*  2: -63.2 dB */
	{   2063,  12,  -605 },	/*  3: -60.5 dB */
	{   2063,  14,  -578 },	/*  4: -57.8 dB */
	{   2063,  17,  -550 },	/*  5: -55.0 dB */
	{   2063,  20,  -522 },	/*  6: -52.2 dB */
	{   2063,  23,  -495 },	/*  7: -49.5 dB */
	{   2063,  27,  -468 },	/*  8: -46.8 dB */
	{   2063,  32,  -440 },	/*  9: -44.0 dB */
	{   2063,  37,  -412 },	/* 10: -41.2 dB */
	{   2063,  43,  -385 },	/* 11: -38.5 dB */
	{   2063,  51,  -358 },	/* 12: -35.8 dB */
	{   2063,  60,  -330 },	/* 13: -33.0 dB */
	{   2063,  70,  -302 },	/* 14: -30.2 dB */
	{   2063,  82,  -275 },	/* 15: -27.5 dB */
	{   2063,  96,  -248 },	/* 16: -24.8 dB */
	{   2603, 100,  -220 },	/* 17: -22.0 dB */
	{   3572, 100,  -192 },	/* 18: -19.2 dB */
	{   4903, 100,  -165 },	/* 19: -16.5 dB */
	{   6729, 100,  -138 },	/* 20: -13.8 dB */
	{   9235, 100,  -110 },	/* 21: -11.0 dB */
	{  12675, 100,   -82 },	/* 22: -8.2 dB */
	{  17396, 100,   -55 },	/* 23: -5.5 dB */
	{  23875, 100,   -28 },	/* 24: -2.8 dB */
	{  32768, 100,     0 },	/* 25: +0.0 dB */
	{  43197, 100,    24 },	/* 26: +2.4 dB */
	{  56944, 100,    48 },	/* 27: +4.8 dB */
	{  75067, 100,    72 },	/* 28: +7.2 dB */
	{  98958, 100,    96 },	/* 29: +9.6 dB */
	{ 130452, 100,   120 },	/* 30: +12.0 dB */
};

static int luxvol_ctl(const char *name, long value)
{
	struct snd_ctl_elem_value e;
	int fd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC), rc;

	if (fd < 0)
		return -1;
	memset(&e, 0, sizeof(e));
	e.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
	snprintf((char *)e.id.name, sizeof(e.id.name), "%s", name);
	e.value.integer.value[0] = value;
	rc = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &e);
	close(fd);
	return rc;
}

static void luxvol_load(int *level, int *muted)
{
	FILE *f = fopen(LUXVOL_STATE, "r");

	*level = LUXVOL_DEFAULT;
	*muted = 0;
	if (f) {
		if (fscanf(f, "%d %d", level, muted) < 1)
			*level = LUXVOL_DEFAULT;
		fclose(f);
	}
	if (*level < 0) *level = 0;
	if (*level > LUXVOL_MAX) *level = LUXVOL_MAX;
	*muted = !!*muted;
}

/* Apply and remember. Returns 0 when the driver took it. */
static int luxvol_set(int level, int muted)
{
	FILE *f;
	int rc = 0;

	if (level < 0) level = 0;
	if (level > LUXVOL_MAX) level = LUXVOL_MAX;
	f = fopen("/sys/module/snd_vf320/parameters/peak", "w");
	if (f) {
		fprintf(f, "%d\n", luxvol_table[level].peak);
		rc |= fclose(f);
	} else {
		rc = -1;
	}
	rc |= luxvol_ctl("PCM Playback Volume", muted ? 0 : luxvol_table[level].alsa);
	mkdir("/var/lib/luxmips", 0755);
	f = fopen(LUXVOL_STATE ".tmp", "w");
	if (f) {
		fprintf(f, "%d %d\n", level, muted);
		if (!fclose(f))
			rename(LUXVOL_STATE ".tmp", LUXVOL_STATE);
	}
	return rc;
}
#endif
