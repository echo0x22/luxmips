/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include "../hdmirx_reoffer.h"

static void session(unsigned long start)
{
	struct hrx_reoffer r = {};
	const unsigned long delay = 300;

	assert(!hrx_reoffer_due(&r, start, delay, 0));
	assert(!hrx_reoffer_due(&r, start + 900, delay, 0));
	assert(r.state == HRX_NEVER_LOCKED);
	start += 1000;
	assert(!hrx_reoffer_due(&r, start, delay, 160));
	assert(!hrx_reoffer_due(&r, start + 150, delay, 0));
	assert(!hrx_reoffer_due(&r, start + 297, delay, 12));
	assert(!hrx_reoffer_due(&r, start + 596, delay, 0));
	assert(hrx_reoffer_due(&r, start + 597, delay, 0));
	assert(!hrx_reoffer_due(&r, start + 1000, delay, 0));
	assert(!hrx_reoffer_due(&r, start + 2000, delay, 240));
	assert(!hrx_reoffer_due(&r, start + 4000, delay, 0));
	assert(r.state == HRX_REOFFERED);
}

static void cold(unsigned long start)
{
	struct hrx_reoffer r = {}, mode_seen = {}, late = {};
	unsigned long due = start + 200, latest = start + 400;
	assert(!hrx_cold_reoffer_due(&r, start, due, latest, 0, 1));
	assert(!hrx_cold_reoffer_due(&r, due, due, latest, 0, 0));
	assert(hrx_cold_reoffer_due(&r, due + 1, due, latest, 0, 1));
	assert(!hrx_cold_reoffer_due(&r, due + 2, due, latest, 0, 1));
	assert(!hrx_cold_reoffer_due(&mode_seen, due - 1, due, latest, 1, 1));
	assert(!hrx_cold_reoffer_due(&mode_seen, due, due, latest, 0, 1));
	assert(!hrx_cold_reoffer_due(&late, latest, due, latest, 0, 1));
	assert(!hrx_reoffer_due(&late, start, 300, 1));
	assert(!hrx_cold_reoffer_due(&late, due, due, latest, 0, 1));
	/* The post-lock one-shot remains available after a successful cold retry. */
	assert(!hrx_reoffer_due(&r, start + 600, 300, 130));
	assert(hrx_reoffer_due(&r, start + 900, 300, 0));
	assert(!hrx_reoffer_due(&r, start + 1200, 300, 0));
}

static void training(unsigned long initial)
{
	struct hrx_cold_training t = { .initial = initial };
	assert(hrx_training_until(&t) == initial);
	assert(hrx_training_rate(160, 161, 0) && hrx_training_rate(81, 81, 1));
	assert(!hrx_training_rate(81, 81, 0) && !hrx_training_rate(81, 87, 1));
	assert(!hrx_training_rate(62000, 62000, 1) && !hrx_training_rate(0, 0, 1));
	hrx_training_clock(&t, 1, 600);
	unsigned long fixed = hrx_training_until(&t);
	assert(fixed == ((initial + 600) ?: 1));
	/* Even a valid clock first observed just after timeout grants only the
	 * original fixed endpoint. Clock loss immediately reinstates no-signal. */
	assert((long)((initial + 1) - fixed) < 0);
	for (unsigned int i = 0; i < 3; i++) {
		hrx_training_clock(&t, 0, 600);
		assert(hrx_training_until(&t) == initial);
		hrx_training_clock(&t, 1, 600);
		assert(hrx_training_until(&t) == fixed);
	}
}

int main(void)
{
	assert(hrx_cold_phy20_settled(1, 0, 0x68686868));
	assert(!hrx_cold_phy20_settled(0, 0, 0x68686868));
	assert(!hrx_cold_phy20_settled(1, 0x28282828, 0x68686868));
	assert(!hrx_cold_phy20_settled(1, 0, 0x68686828));
	session(0);
	session(ULONG_MAX - 1400);
	cold(0);
	cold(ULONG_MAX - 300);
	struct hrx_reoffer late = {}, post = { .state = HRX_WAIT_REOFFER };
	struct hrx_cold_training t = { .initial = ULONG_MAX - 20 };
	assert(!hrx_training_reoffer(&post, &t, 100));
	assert(hrx_training_reoffer(&late, &t, 100));
	assert(t.initial == 79 && t.extended == 79 && late.cold_done);
	hrx_training_clock(&t, 1, 100);
	assert(hrx_training_until(&t) == 79);
	assert(!hrx_training_reoffer(&late, &t, 100));
	struct hrx_reoffer fresh = {};
	assert(!hrx_training_reoffer(&fresh, &t, 100));
	training(200);
	training(ULONG_MAX - 299);
	training(ULONG_MAX - 599);
	puts("HDMI cold retry, qualified clock deadline, lost/repeated clock, post-lock retry and timer wrap passed");
}
