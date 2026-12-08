/* SPDX-License-Identifier: GPL-2.0-only */
/* Applies a sharpness grade through the display engine's enhancement port (entry 3 behind
 * register 0x14c) and restores the previous value when luxhdmi stops showing the picture.
 * The includer defines VP_RD/VP_WR (vplane.h on the device, a simulation in test_sharpness.c). */
#ifndef LUX_HDMI_SHARPNESS_HW_H
#define LUX_HDMI_SHARPNESS_HW_H
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

struct hdmi_sharpness {
	int grade;
	int saved;  /* -1 unless this session changed the port. */
};

static inline int hdmi_sharpness_raw(void)
{
	/* Vendor FCkTuyLW/ZfChXdIz: bit 4 strobes a write. Selecting without
	 * the strobe reads bits 25:16. Leave the previous index selected. */
	uint32_t selected = VP_RD(0x14c) & 15;
	VP_WR(0x14c, 3);
	int raw = (VP_RD(0x14c) >> 16) & 0x3ff;
	if (selected != 3) VP_WR(0x14c, selected);
	return raw;
}

static inline int hdmi_sharpness_write(int raw)
{
	uint32_t ctrl = VP_RD(0x190);
	if (ctrl & 1) return -1;
	uint32_t selected = VP_RD(0x14c) & 15;
	VP_WR(0x190, ctrl | 1);
	VP_WR(0x14c, ((uint32_t)raw << 16) | 0x13);
	VP_WR(0x190, ctrl);
	/* The DE latches at vblank. Poll only during enable/restore, never
	 * per frame. Preserve the other enhancement entries and selector. */
	int result = -1;
	for (int i = 0; i < 40; i++) {
		if (hdmi_sharpness_raw() == raw) { result = 0; break; }
		usleep(1000);
	}
	if (selected != 3) VP_WR(0x14c, selected);
	return result;
}

static inline int hdmi_sharpness_restore(struct hdmi_sharpness *s)
{
	if (s->saved < 0) return 0;
	if (hdmi_sharpness_write(s->saved)) {
		fprintf(stderr, "HDMI sharpness: restore readback failed (raw %d)\n", s->saved);
		return -1;
	}
	fprintf(stderr, "HDMI sharpness: restored raw %d\n", s->saved);
	s->saved = -1;
	return 0;
}

static inline void hdmi_sharpness_apply(struct hdmi_sharpness *s)
{
	if (s->grade < 0 || s->grade > 10) return;
	if (VP_RD(0x190) & 1) return;
	int prior = hdmi_sharpness_raw();
	int desired = s->grade >= 5 ? s->grade - 5 : 8 + 5 - s->grade;
	if (prior == desired) return;
	if (prior > 5 && (prior < 9 || prior > 13)) {
		fprintf(stderr, "HDMI sharpness: unknown starting raw value %d\n", prior);
		return;
	}
	if (s->saved < 0) s->saved = prior; /* retain the first value across live grade changes */
	if (hdmi_sharpness_write(desired)) {
		fprintf(stderr, "HDMI sharpness: grade %d failed readback\n", s->grade);
		hdmi_sharpness_restore(s);
		return;
	}
	fprintf(stderr, "HDMI sharpness: grade %d (raw %d, was %d)\n", s->grade, desired, prior);
}
#endif
