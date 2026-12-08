/* SPDX-License-Identifier: GPL-2.0-only */
/* lxscreen: the projector's screen for luxcastd — a VT of our own and the 1280x720 ARGB graphics
 * layer (/dev/fb0, cached mapping, rows bottom-up because the panel is mounted upside down).
 *
 * Taking the screen switches to a free VT in KD_GRAPHICS + VT_PROCESS mode, as LuxMenu and
 * luxtermd do: whoever had it (LuxMenu on any of its screens, luxterm's wall, the text console)
 * gets its release signal and stops drawing; giving it back switches to that VT, which redraws
 * itself. Host builds (LXRX_SIM) draw into memory and can dump the picture as a PPM. */
#ifndef LXSCREEN_H
#define LXSCREEN_H
#include <stddef.h>
#include <stdint.h>

#define LXS_W 1280
#define LXS_H 720

extern char lxs_err[160];
int lxs_take(void);			/* 0 = ours (or already ours), -1 = lxs_err */
void lxs_release(void);			/* back to the VT that had the screen */
int lxs_held(void);
int lxs_foreground(void);		/* held and not switched away by someone else */
/* VT signals arrive as SIGUSR1 (release) / SIGUSR2 (acquire); call often. Returns -1 when the
 * screen was just taken away from us, +1 when it came back (redraw), 0 otherwise. */
int lxs_poll(void);
uint32_t *lxs_row(int y);		/* screen row y (0 = top) in the framebuffer */
void lxs_flush(int y0, int y1);		/* write back rows [y0, y1) of the cached mapping */
void lxs_fill(uint32_t argb);		/* whole layer (0 = transparent: the video plane shows) */
/* the framebuffer memory itself (the MJPEG path keeps its YCbCr frames there) */
int lxs_fbmem(uint32_t *phys, uint32_t *len, uint8_t **virt);
void lxs_fatal_handlers(void);
int lxs_dump_ppm(const char *path);	/* host builds: the picture as seen (alpha over black) */
#endif
