/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LUX_DMA_WINDOW_H
#define LUX_DMA_WINDOW_H
/* Video DMA uses fixed physical addresses above Linux's RAM. A boot profile that gives Linux
 * more RAM (mem=...@...) may own part of the window: refuse to start then, instead of letting
 * the decoder write into Linux pages. Returns 1 only when /proc/iomem lists System RAM and
 * none of it overlaps [start, end). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static int lux_dma_window_free(uint32_t start, uint32_t end)
{
	char line[256], name[80];
	unsigned long long lo, hi;
	int saw_ram = 0, ok = 1;
	FILE *map = fopen("/proc/iomem", "r");

	if (!map)
		return 0;
	while (fgets(line, sizeof(line), map)) {
		if (sscanf(line, " %llx-%llx : %79[^\n]", &lo, &hi, name) != 3 ||
		    strcmp(name, "System RAM"))
			continue;
		if (hi > lo)
			saw_ram = 1;
		if (lo < end && hi >= start)
			ok = 0;
	}
	ok = ok && saw_ram && !ferror(map);
	fclose(map);
	return ok;
}
#endif
