/* SPDX-License-Identifier: GPL-2.0-only */
/* HDMI sharpness setting shared by luxmenu and luxhdmi: the menu stores a grade 0..10 in
 * HDMI_SHARPNESS_PATH and sends HDMI_RELOAD_SHARPNESS to a running luxhdmi over
 * HDMI_CONTROL_PATH, which applies it (hdmi_sharpness_hw.h). */
#ifndef LUX_HDMI_SHARPNESS_H
#define LUX_HDMI_SHARPNESS_H
#include <stdio.h>

#define HDMI_CONTROL_PATH "/run/luxhdmi.sock"
#define HDMI_RELOAD_SHARPNESS 'p'
#define HDMI_SHARPNESS_PATH "/var/lib/luxmips/hdmi-sharpness"

/* One decimal grade, optionally followed by LF or CRLF. */
static inline int hdmi_sharpness_grade(FILE *f)
{
	char buf[5];
	if (!f) return -1;
	size_t n = fread(buf, 1, sizeof(buf), f);
	if (!n || n == sizeof(buf) || ferror(f)) return -1;
	if (buf[n - 1] == '\n') {
		n--;
		if (n && buf[n - 1] == '\r') n--;
	}
	if (n == 1 && buf[0] >= '0' && buf[0] <= '9') return buf[0] - '0';
	if (n == 2 && buf[0] == '1' && buf[1] == '0') return 10;
	return -1;
}
#endif
