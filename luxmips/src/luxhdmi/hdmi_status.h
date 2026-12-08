/* SPDX-License-Identifier: GPL-2.0-only */
/* Parser for the HDMI receiver driver's sysfs status (key=value lines), shared by luxhdmi,
 * luxmenu's HDMI screen and the safe-mode UI. */
#ifndef LUX_HDMI_STATUS_H
#define LUX_HDMI_STATUS_H
#include <stdio.h>
#include <string.h>
#define HDMI_STATUS "/sys/devices/platform/hc16xx-hdmirx/status"

struct hdmi_status {
	char state[32], format[24];
	unsigned plugged, stream, vin, w, h, y, c, plane, frame, audio_pcm48;
};

static inline int hdmi_read_status(const char *path, struct hdmi_status *s)
{
	char line[160];
	FILE *f = fopen(path, "r");

	memset(s, 0, sizeof(*s));
	s->plugged = 2;
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "audio_pcm48=", 12)) {
			s->audio_pcm48 = !strcmp(line, "audio_pcm48=1\n");
			continue;
		}
		if (sscanf(line, "state=%31s", s->state) == 1 ||
		    sscanf(line, "plugged=%u", &s->plugged) == 1 ||
		    sscanf(line, "stream=%u", &s->stream) == 1 ||
		    sscanf(line, "vin=%u", &s->vin) == 1 ||
		    sscanf(line, "vin_count=%x", &s->frame) == 1 ||
		    sscanf(line, "vin_width=%u", &s->w) == 1 ||
		    sscanf(line, "vin_height=%u", &s->h) == 1 ||
		    sscanf(line, "vin_y=%x", &s->y) == 1 ||
		    sscanf(line, "vin_c=%x", &s->c) == 1 ||
		    sscanf(line, "vin_plane=%u", &s->plane) == 1)
			continue;
		(void)sscanf(line, "vin_format=%23s", s->format);
	}
	int valid = !ferror(f) && s->state[0] && s->plugged <= 1;
	fclose(f);
	return valid ? 0 : -1;
}

static inline int hdmi_has_audio(const struct hdmi_status *s)
{
	return s->plugged == 1 && s->vin == 1 && !strcmp(s->state, "locked") && s->audio_pcm48;
}
#endif
