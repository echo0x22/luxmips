/* SPDX-License-Identifier: GPL-2.0-only */
/* lxss44: the WebSocket PIN exchange of ScreenStream 4.4. lxsess.c tries it first when the
 * phone page gives a PIN; a 4.5+ server reports it unsupported and gets HTTP POST /pin instead. */
#ifndef LXSCREENSTREAM44_H
#define LXSCREENSTREAM44_H

#include <stddef.h>

struct lxss44;
/* ScreenStream 4.4 Local. Keep the control connection until the media request ends. */
struct lxss44 *lxss44_authorize(const char *ip, int port, const char *pin, char *path, size_t size,
                               int (*stopped)(void *), void *arg, int *unsupported);
int lxss44_closed(struct lxss44 *ws);
void lxss44_close(struct lxss44 *ws);

#endif
