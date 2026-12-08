/* SPDX-License-Identifier: GPL-2.0-only */
/* Cast latency presets shared by the menu's Settings (luxmenu writes the chosen label to
 * LX_LATENCY_FILE) and luxcastd (reads it at start). Index 0 keeps luxcastd.conf's latency=;
 * lx_latency_ms uses lxrx's convention: -1 = adaptive, else a fixed buffer in ms. */
#ifndef LXLATENCY_H
#define LXLATENCY_H
#include <stdio.h>
#include <string.h>

#define LX_LATENCY_FILE "/var/lib/luxmips/cast-latency"
static const char *const lx_latency_labels[] = { "Configured", "Auto", "30 ms", "60 ms", "100 ms" };
static const int lx_latency_ms[] = { 0, -1, 30, 60, 100 };
#define LX_LATENCY_COUNT (sizeof(lx_latency_ms) / sizeof(lx_latency_ms[0]))

/* The preset index stored in path; 0 (also for a missing or unknown file) leaves the daemon's
 * latency= configuration in charge. */
static inline unsigned lx_latency_read(const char *path)
{
	char value[16];
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	int ok = fgets(value, sizeof(value), f) != NULL;
	fclose(f);
	if (ok) {
		value[strcspn(value, "\r\n")] = 0;
		for (unsigned i = 1; i < LX_LATENCY_COUNT; i++)
			if (!strcmp(value, lx_latency_labels[i]))
				return i;
	}
	return 0;
}
#endif
