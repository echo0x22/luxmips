/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu host simulation input: key events queued by the script (main.c) with simulated
 * timestamps, delivered when the simulated clock reaches them. A held key behaves like the
 * remote under rc-core: down, repeats every 110 ms after 500 ms, up when released. */
#include <string.h>
#include "lm.h"

#define QN 512
static struct key_ev q[QN];
static unsigned qr, qw;

void sim_key(int key, uint32_t t, uint32_t hold)
{
	uint32_t r;

	if (qw - qr + 64 >= QN)
		return;
	q[qw % QN] = (struct key_ev){ key, 1, 1, t, 0, 0, 0 }; qw++;
	for (r = 500; r < hold && qw - qr < QN - 1; r += 110) {
		q[qw % QN] = (struct key_ev){ key, 2, 1, t + r, 0, 0, 0 }; qw++;
	}
	q[qw % QN] = (struct key_ev){ key, 0, 1, t + hold, 0, 0, 0 }; qw++;
}

void sim_ptr(int dx, int dy, uint32_t t)
{
	if (qw - qr < QN)
		q[qw++ % QN] = (struct key_ev){ K_PTR, 1, 3, t, dx, dy, 0 };
}

uint32_t sim_next_event(void) { return qr == qw ? 0xffffffffu : q[qr % QN].t; }

int input_open(void) { return 1; }
void input_grab(int on) { (void)on; }
int input_fds(int *fds, int max) { (void)fds; (void)max; return 0; }
void input_rescan(void) {}

int input_read(struct key_ev *e)
{
	if (qr == qw || (int32_t)(q[qr % QN].t - now_ms()) > 0)
		return 0;
	*e = q[qr++ % QN];
	return 1;
}

void input_flush(void) {}
int input_active(void) { return 0; }
int input_is_dev(int fd) { (void)fd; return 0; }
int input_pending(void) { return 0; }
void input_pad_remote(int key, int value) { (void)key; (void)value; }
void input_pad_keys(int key, int value, int console) { (void)key; (void)value; (void)console; }

const char *key_name(int k)
{
	static const char *const n[K_COUNT] = { "none", "up", "down", "left", "right", "ok", "back", "menu", "home",
						 "play", "volup", "voldown", "mute", "power", "pointer", "source", "settings" };

	return k >= 0 && k < K_COUNT ? n[k] : "?";
}
