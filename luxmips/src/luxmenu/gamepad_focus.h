/* SPDX-License-Identifier: GPL-2.0-only */
/* Gamepad hand-over between LuxMenu and the games it launches. The launcher and its
 * game share only this foreground interval. Each reads its own evdev client. The game
 * still uses its native mapping and analog reports. */
#ifndef LUXMENU_GAMEPAD_FOCUS_H
#define LUXMENU_GAMEPAD_FOCUS_H

#include <stdint.h>
struct luxmenu_focus {
	uint32_t modal, resumed_sec, resumed_usec;
};
#define LUXMENU_FOCUS_ENV "LUXMENU_GAME_FOCUS_FD"

/* Launched games and standalone games have different IR button assignments. */
#include <stdlib.h>
static inline int luxmenu_game_managed(void)
{
	static int managed = -1;
	if (managed < 0)
		managed = getenv(LUXMENU_FOCUS_ENV) != NULL;
	return managed;
}

#ifdef LUXMENU_GAME_INPUT
#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include "../luxpadmap.h"

struct luxmenu_pad_focus {
	const struct luxmenu_focus *focus;
	unsigned char down[KEY_CNT];
	int ps, neutral[ABS_CNT];
	unsigned char displaced[ABS_CNT];
	uint32_t last_sec, last_usec;
	int resetting, next_release, dropped;
};

static inline void luxmenu_pad_open(struct luxmenu_pad_focus *p, int fd)
{
	static const struct luxmenu_focus *shared;
	const char *value = getenv(LUXMENU_FOCUS_ENV);
	int clock_id = CLOCK_MONOTONIC;
	memset(p, 0, sizeof(*p));
	if (value && !shared) {
		char *end;
		long n = strtol(value, &end, 10);
		struct stat st;
		if (*value && !*end && n >= 3 && n <= INT32_MAX &&
		    !fstat((int)n, &st) && S_ISREG(st.st_mode) && st.st_size == sizeof(*shared)) {
			void *map = mmap(NULL, sizeof(*shared), PROT_READ, MAP_SHARED, (int)n, 0);
			if (map != MAP_FAILED) shared = (const struct luxmenu_focus *)map;
		}
	}
	if (!shared || ioctl(fd, EVIOCSCLOCKID, &clock_id)) {
		ioctl(fd, EVIOCGRAB, 1);
		return;
	}
	struct luxpad_map m;
	luxpad_map_load(fd, &m);
	p->ps = m.btn[LUXPAD_PS];
	for (int i = 0; i < ABS_CNT; ++i) {
		struct input_absinfo a;
		if (!ioctl(fd, EVIOCGABS(i), &a)) {
			int stick = i == m.lx || i == m.ly || i == m.rx || i == m.ry;
			p->neutral[i] = stick ? (int)(((int64_t)a.minimum + a.maximum + 1) / 2) :
				a.minimum < 0 && a.maximum >= 0 ? 0 : a.minimum;
		}
	}
	p->last_sec = __atomic_load_n(&shared->resumed_sec, __ATOMIC_RELAXED);
	p->last_usec = __atomic_load_n(&shared->resumed_usec, __ATOMIC_RELAXED);
	p->focus = shared;
}

/* Neutralize exactly the controls delivered to gameplay. This also handles a
 * lost release when the paused client's evdev ring reports SYN_DROPPED. */
static inline void luxmenu_pad_release_event(struct luxmenu_pad_focus *p, struct input_event *e)
{
	memset(e, 0, sizeof(*e));
	while (p->next_release < KEY_CNT + ABS_CNT) {
		int i = p->next_release++;
		if (i < KEY_CNT) {
			if (!p->down[i]) continue;
			p->down[i] = 0;
			e->type = EV_KEY; e->code = i;
		} else {
			i -= KEY_CNT;
			if (!p->displaced[i]) continue;
			p->displaced[i] = 0;
			e->type = EV_ABS; e->code = i; e->value = p->neutral[i];
		}
		return;
	}
	p->resetting = 0;
	e->type = EV_SYN; e->code = SYN_REPORT;
}

/* Same nonblocking contract as reading one evdev event. Drawer navigation
 * never reaches gameplay, including the PS that opened it and a Back release
 * arriving after resume. A report boundary commits any synthetic hat reset. */
static inline ssize_t luxmenu_pad_read(struct luxmenu_pad_focus *p, int fd, struct input_event *e)
{
	if (!p || !p->focus) return read(fd, e, sizeof(*e));
	for (;;) {
		int modal = __atomic_load_n(&p->focus->modal, __ATOMIC_ACQUIRE);
		uint32_t sec = __atomic_load_n(&p->focus->resumed_sec, __ATOMIC_RELAXED);
		uint32_t usec = __atomic_load_n(&p->focus->resumed_usec, __ATOMIC_RELAXED);
		if (sec != p->last_sec || usec != p->last_usec) {
			p->last_sec = sec; p->last_usec = usec;
			p->resetting = 1; p->next_release = 0;
		}
		if (p->resetting) {
			luxmenu_pad_release_event(p, e);
			return sizeof(*e);
		}
		ssize_t n = read(fd, e, sizeof(*e));
		if (n != sizeof(*e)) return n;
		if (e->type == EV_SYN && e->code == SYN_DROPPED) {
			p->dropped = p->resetting = 1; p->next_release = 0;
			continue;
		}
		if (p->dropped) {
			if (e->type == EV_SYN && e->code == SYN_REPORT) p->dropped = 0;
			continue;
		}
		uint32_t event_sec = (uint32_t)e->input_event_sec;
		if (modal || event_sec < sec || (event_sec == sec && (uint32_t)e->input_event_usec <= usec))
			continue;
		if (e->type == EV_KEY && e->code < KEY_CNT) {
			if (e->code == p->ps) continue;
			if (e->value == 1) p->down[e->code] = 1;
			if (!p->down[e->code]) continue;
			if (!e->value) p->down[e->code] = 0;
		} else if (e->type == EV_ABS && e->code < ABS_CNT)
			p->displaced[e->code] = e->value != p->neutral[e->code];
		return n;
	}
}
#endif
#endif
