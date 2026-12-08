/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LUXGAME_H
#define LUXGAME_H
/* What the native game ports share, header-only like luxpadmap.h and usable from C and C++:
 *   - the projector remote's keys (RK_*) and the evdev codes that produce them (luxcube,
 *     luxspd, luxanti),
 *   - the HiChip framebuffer driver's scaler and cache ioctls, with a cacheflush() stand-in
 *     for laptop builds (all six games),
 *   - the system panel's volume step, when ../luxvol/luxvol.h is included first (luxcube,
 *     luxspd, luxanti, luxdoom),
 *   - starting `vf-play -` for the sound (luxcube, luxspd, luxanti, luxdoom). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <linux/input.h>

/* ---- remote keys ---- */
/* luxspd's Java side (LuxRemote.java) uses the same numbers: keep the order. */
enum { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT, RK_OK, RK_BACK, RK_MENU, RK_INPUT, RK_PLAY, RK_VOLDN, RK_VOLUP, RK_MUTE, RK_N };

/* key names as test scripts write them (LUXCUBE_SCRIPT, LUXANTI_SCRIPT) */
static const char *const luxgame_rk_names[RK_N] = {
	"UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "MENU", "INPUT", "PLAY", "VOLDN", "VOLUP", "MUTE"
};

/* evdev key code from a remote-class device -> RK_*, or -1 */
static inline int luxgame_remote_code(unsigned code)
{
	switch (code) {
	case KEY_UP: return RK_UP;
	case KEY_DOWN: return RK_DOWN;
	case KEY_LEFT: return RK_LEFT;
	case KEY_RIGHT: return RK_RIGHT;
	case KEY_OK: case KEY_SELECT: return RK_OK;
	case KEY_EXIT: case KEY_BACK: return RK_BACK;
	case KEY_MENU: return RK_MENU;
	case KEY_HOME: return RK_INPUT;
	case KEY_PLAY: case KEY_PLAYPAUSE: return RK_PLAY;
	case KEY_VOLUMEDOWN: return RK_VOLDN;
	case KEY_VOLUMEUP: return RK_VOLUP;
	case KEY_MUTE: return RK_MUTE;
	}
	return -1;			/* KEY_POWER and anything else: unused */
}

/* ---- framebuffer ---- */
#ifdef __mips__
#include <sys/cachectl.h>
#else
/* laptop builds draw into memory (stand-in display): nothing to write back */
#define DCACHE 0
static inline int cacheflush(void *addr, int len, int cache) { (void)addr; (void)len; (void)cache; return 0; }
#endif

/* hcfb driver extensions (HCFB_IOCBASE 13, hcuapi/fb.h). The scaler stretches the
 * h_div x v_div framebuffer mode to h_mul x v_mul panel pixels. */
struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE		_IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE	_IO(13, 4)	/* 1 = cached mmap, 0 = uncached (device-wide flag) */

/* ---- system panel volume ---- */
#ifdef LUXVOL_H
/* One volume step from a game's system panel: step +1/-1 changes the level and unmutes,
 * 0 toggles mute. The shared state is read again first because LuxMenu may change it while
 * the panel is open. A stand-in (laptop) build only logs the result under `name`: it never
 * touches the host's sound or /var/lib. */
static inline void luxgame_vol_change(int *level, int *muted, int step, int standin, const char *name)
{
	if (!standin)
		luxvol_load(level, muted);
	if (step) {
		*level += step;
		*level = *level < 0 ? 0 : *level > LUXVOL_MAX ? LUXVOL_MAX : *level;
		*muted = 0;
	} else {
		*muted = !*muted;
	}
	if (standin)
		fprintf(stderr, "%s: volume %d%s (not applied: stand-in)\n", name, *level, *muted ? " muted" : "");
	else
		luxvol_set(*level, *muted);
}
#endif

/* ---- sound output ---- */
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif
/* Start `vf-play -` reading S16LE 48 kHz stereo from a pipe (vol given: `vf-play -v VOL -`, a
 * fixed ALSA level instead of the system volume); vf-play owns the ALSA device and the companion
 * chip's mute/source sequence, its own output goes to /dev/null. Returns the pipe's write end
 * (close-on-exec, shrunk to 4 KiB so that sounds lag the picture by tens of milliseconds, not by
 * a 64 KiB pipe's ~340 ms) with the child in *pid for waitpid() once the pipe is closed; -1 when
 * vf-play or the sound card is missing, or on error. */
static inline int luxgame_vf_play(const char *vol, pid_t *pid)
{
	int p[2];

	if (access("/usr/local/bin/vf-play", X_OK) || access("/dev/snd/pcmC0D0p", F_OK) || pipe(p))
		return -1;
	*pid = fork();
	if (*pid < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (!*pid) {
		int null = open("/dev/null", O_WRONLY);

		dup2(p[0], 0);
		if (null >= 0) {
			dup2(null, 1);
			dup2(null, 2);
		}
		close(p[0]);
		close(p[1]);
		if (vol)
			execl("/usr/local/bin/vf-play", "vf-play", "-v", vol, "-", (char *)NULL);
		else
			execl("/usr/local/bin/vf-play", "vf-play", "-", (char *)NULL);
		_exit(127);
	}
	close(p[0]);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETPIPE_SZ, 4096);
	return p[1];
}
#endif
