/* SPDX-License-Identifier: GPL-2.0-only */
/* Preference files of the settings drivers (lamp, keystone, picture, sound, language). */
#ifndef LUXMENU_SETTINGS_FILE_H
#define LUXMENU_SETTINGS_FILE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lm.h"

/* An atomic rename keeps the previous preference on a failed or interrupted save. */
static inline int settings_save_text(const char *path, const char *data)
{
	char tmp[600];
	size_t len = strlen(data);
	path = sys_path(path);
	if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= (int)sizeof(tmp)) return -1;
	int fd = mkstemp(tmp);
	if (fd < 0) return -1;
	int ok = write(fd, data, len) == (ssize_t)len && fsync(fd) == 0;
	if (close(fd) < 0) ok = 0;
	if (ok && rename(tmp, path) == 0) return 0;
	unlink(tmp);
	return -1;
}

#endif
