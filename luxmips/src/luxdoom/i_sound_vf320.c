/* SPDX-License-Identifier: GPL-2.0-only */
/* luxdoom sound effects for the VF320: a small software mixer (16 channels, 48 kHz stereo S16)
 * feeding vf-play over a pipe; vf-play owns the ALSA device (snd-vf320) and the companion
 * chip's mute/source sequence. Loudness follows the system volume (luxvol); LUXDOOM_VOLUME=0..100
 * forces the ALSA control instead.
 * The pipe is shrunk to 4 KiB so that sounds lag the picture by tens of milliseconds, not by
 * a 64 KiB pipe buffer (~340 ms). Music (MUS -> OPL synthesis) is not implemented yet. */
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
#include "../luxgame.h"	/* luxgame_vf_play */

#define RATE		48000
#define NCH		16
#define CHUNK		256		/* frames per write: 5.3 ms */

struct chan {
	const uint8_t *data;		/* unsigned 8-bit samples */
	uint32_t len;			/* samples */
	uint32_t pos, step;		/* 16.16 */
	int lvol, rvol;			/* 0..254 */
	int active;
};

static struct chan chans[NCH];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* chans[]: game thread vs mixer thread */
static pthread_t mixer;
static int out_fd = -1, running;
static pid_t player;
static boolean use_prefix;
extern boolean paused;			/* g_game.c */
extern int luxdoom_quiet;		/* doomgeneric_vf320.c: system panel open */

static void *mix_loop(void *arg)
{
	int16_t buf[CHUNK * 2];

	(void)arg;
	while (running) {
		int f, c;

		pthread_mutex_lock(&lock);
		if (paused || luxdoom_quiet)	/* LuxMIPS rule: no sound at all while paused */
			for (c = 0; c < NCH; c++)
				chans[c].active = 0;
		for (f = 0; f < CHUNK; f++) {
			int l = 0, r = 0;

			for (c = 0; c < NCH; c++) {
				struct chan *ch = &chans[c];
				int s;

				if (!ch->active)
					continue;
				s = ((int)ch->data[ch->pos >> 16] - 128) << 8;
				l += s * ch->lvol >> 8;
				r += s * ch->rvol >> 8;
				ch->pos += ch->step;
				if ((ch->pos >> 16) >= ch->len)
					ch->active = 0;
			}
			buf[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
			buf[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
		}
		pthread_mutex_unlock(&lock);
		if (write(out_fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf))
			break;			/* vf-play went away: stay silent */
	}
	return NULL;
}

static boolean snd_init(boolean prefix)
{
	const char *vol = getenv("LUXDOOM_VOLUME");	/* unset: follow the system volume (luxvol) */

	use_prefix = prefix;
	out_fd = luxgame_vf_play(vol, &player);
	if (out_fd < 0)
		return false;
	signal(SIGPIPE, SIG_IGN);
	running = 1;
	if (pthread_create(&mixer, NULL, mix_loop, NULL)) {
		running = 0;
		close(out_fd);
		return false;
	}
	fprintf(stderr, "luxdoom: sound effects through vf-play (%s)\n", vol ? vol : "system volume");
	return true;
}

static void snd_shutdown(void)
{
	if (!running)
		return;
	running = 0;
	close(out_fd);			/* vf-play sees EOF and ends */
	pthread_join(mixer, NULL);
	waitpid(player, NULL, 0);
}

static int snd_lumpnum(sfxinfo_t *sfx)
{
	char name[16];

	if (sfx->link)
		sfx = sfx->link;
	snprintf(name, sizeof(name), use_prefix ? "ds%s" : "%s", sfx->name);
	return W_GetNumForName(name);
}

static void snd_params(int c, int vol, int sep)
{
	if (c < 0 || c >= NCH)
		return;
	if (vol < 0) vol = 0;
	if (vol > 127) vol = 127;
	if (sep < 0) sep = 0;
	if (sep > 254) sep = 254;
	pthread_mutex_lock(&lock);
	chans[c].lvol = vol * (254 - sep) / 127;
	chans[c].rvol = vol * sep / 127;
	pthread_mutex_unlock(&lock);
}

static int snd_start(sfxinfo_t *sfx, int c, int vol, int sep)
{
	const uint8_t *d;
	uint32_t rate, len;
	int lump;

	if (c < 0 || c >= NCH)
		return -1;
	lump = sfx->lumpnum >= 0 ? sfx->lumpnum : snd_lumpnum(sfx);
	d = W_CacheLumpNum(lump, PU_STATIC);
	/* DMX sound lump: u16 format (3), u16 rate, u32 length, then 8-bit unsigned samples
	 * with 16 bytes of padding at both ends. */
	if (W_LumpLength(lump) < 8 || (d[0] | d[1] << 8) != 3)
		return -1;
	rate = d[2] | d[3] << 8;
	len = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
	if (len > (uint32_t)W_LumpLength(lump) - 8)
		len = W_LumpLength(lump) - 8;
	d += 8;
	if (len > 48) {
		d += 16;
		len -= 32;
	}
	pthread_mutex_lock(&lock);
	chans[c].data = d;
	chans[c].len = len;
	chans[c].pos = 0;
	chans[c].step = (uint32_t)(((uint64_t)rate << 16) / RATE);
	chans[c].active = 1;
	pthread_mutex_unlock(&lock);
	snd_params(c, vol, sep);
	return c;
}

static void snd_stop(int c)
{
	if (c >= 0 && c < NCH)
		chans[c].active = 0;
}

static boolean snd_playing(int c)
{
	return c >= 0 && c < NCH && chans[c].active;
}

static void snd_update(void) {}
static void snd_cache(sfxinfo_t *s, int n) { (void)s; (void)n; }

static snddevice_t sfx_devices[] = {
	SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32,
};

sound_module_t DG_sound_module = {
	sfx_devices, sizeof(sfx_devices) / sizeof(sfx_devices[0]),
	snd_init, snd_shutdown, snd_lumpnum, snd_update, snd_params, snd_start, snd_stop, snd_playing, snd_cache,
};

/* Music: not yet (needs an OPL2/OPL3 synthesiser for MUS); the module only keeps Doom happy. */
static boolean mus_init(void) { return true; }
static void mus_void(void) {}
static void mus_volume(int v) { (void)v; }
static void *mus_register(void *d, int l) { (void)d; (void)l; return NULL; }
static void mus_unregister(void *h) { (void)h; }
static void mus_play(void *h, boolean loop) { (void)h; (void)loop; }
static boolean mus_playing(void) { return false; }

music_module_t DG_music_module = {
	NULL, 0, mus_init, mus_void, mus_volume, mus_void, mus_void, mus_register, mus_unregister,
	mus_play, mus_void, mus_playing, NULL,
};

/* Config variables that i_sound.c binds; owned by the SDL module in upstream doomgeneric. */
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
