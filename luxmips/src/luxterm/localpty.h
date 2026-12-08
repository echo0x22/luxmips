/* SPDX-License-Identifier: GPL-2.0-only */
/* The local shell (localpty.c): a root login on a pty of luxtermd's own, shown as a wall
 * session and typed into from the projector's keyboard. At most one exists at a time. */
#ifndef LUX_LOCALPTY_H
#define LUX_LOCALPTY_H
#include <stddef.h>
int local_fd(void);
int local_session(void);
int local_start(void);
int local_private(void);
int local_line(const char *text);
int local_write(const void *buf, size_t n);
void local_resize(int cols, int rows);
void local_read(void);
void local_close(void);
#endif
