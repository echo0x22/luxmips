/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HDMIRX_REOFFER_H
#define HDMIRX_REOFFER_H

/* Schedule one new EDID announcement per receiver session. A completed
 * frame moves the deadline so a source already recovering keeps its image. */
struct hrx_reoffer {
	enum { HRX_NEVER_LOCKED, HRX_WAIT_REOFFER, HRX_REOFFERED } state;
	unsigned long due;
	int cold_done, late_done;
};

/* On VF320 the idle PHY's 0x20 reads zero before its first activation.
 * After the reset and restore it reads 0x68686868, even after a second
 * write of the saved zero. Keep the capture result for this transition. */
static inline int hrx_cold_phy20_settled(int idle, unsigned int before, unsigned int after)
{
	return idle && before == 0 && after == 0x68686868;
}

struct hrx_cold_training {
	unsigned long initial, extended;
	int clock;
};

static inline int hrx_training_rate(unsigned int low, unsigned int high, int allow1080)
{
	return high >= low && high - low < 6 &&
	       ((low > 155 && low < 165) || (allow1080 && low > 75 && low < 85));
}

static inline unsigned long hrx_training_until(const struct hrx_cold_training *t)
{
	return t->clock && t->extended ? t->extended : t->initial;
}

static inline void hrx_training_clock(struct hrx_cold_training *t, int clock, unsigned long extra)
{
	t->clock = clock;
	if (clock && !t->extended) {
		t->extended = t->initial + extra;
		if (!t->extended) t->extended = 1;
	}
}

/* A second cold HPD edge is useful only while +5V is present, the EDID
 * remains leased, the previous probe restored cleanly and no qualified
 * mode has ever appeared. Leave enough time for training after the edge. */
static inline int hrx_cold_reoffer_due(struct hrx_reoffer *r, unsigned long now,
				       unsigned long due, unsigned long latest,
				       int valid_mode, int restored_no_link)
{
	if (valid_mode) r->cold_done = 1;
	if (r->cold_done || r->state != HRX_NEVER_LOCKED || !restored_no_link ||
	    (long)(now - due) < 0 || (long)(now - latest) >= 0)
		return 0;
	r->cold_done = 1;
	return 1;
}

/* Some sources read the EDID header but leave their transmitter off until
 * they detect the sink again. Give that source one more edge and a bounded
 * window. A measured clock already uses the extension for EQ instead. */
static inline int hrx_training_reoffer(struct hrx_reoffer *r, struct hrx_cold_training *t,
				       unsigned long extra)
{
	if (r->state != HRX_NEVER_LOCKED || r->late_done || t->extended)
		return 0;
	r->cold_done = r->late_done = 1;
	t->initial = (t->initial + extra) ?: 1;
	/* EQ following the late edge shares the same absolute deadline. */
	t->extended = t->initial;
	return 1;
}

static inline int hrx_reoffer_due(struct hrx_reoffer *r, unsigned long now,
				  unsigned long delay, unsigned int frames)
{
	if (r->state == HRX_REOFFERED)
		return 0;
	if (frames) {
		r->state = HRX_WAIT_REOFFER;
		r->due = now + delay;
		return 0;
	}
	if (r->state != HRX_WAIT_REOFFER || (long)(now - r->due) < 0)
		return 0;
	r->state = HRX_REOFFERED;
	return 1;
}
#endif
