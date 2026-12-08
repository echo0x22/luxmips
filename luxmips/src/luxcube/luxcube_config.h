/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube build configuration for ClassiCube, force-included (gcc -include) into every source
 * file, upstream and ours. No upstream file is edited: CC_BUILD_MANUAL skips Core.h's platform
 * detection, the platform is described here, Core.h is pulled in once, and the features the
 * projector does not want are switched off again after it has defined them.
 *
 * Backends: window/input, graphics and audio are ours (lc_window.c + lc_input.c, lc_gfx.c,
 * lc_audio.c). Their CC_*_BACKEND numbers are not used by any upstream file, so all upstream
 * Window_*.c, Graphics_*.c and Audio_*.c compile to nothing. LC_GFX_UPSTREAM=<n> builds one of
 * ClassiCube's own software renderers instead (comparison runs on the laptop). */
#ifndef LUXCUBE_CONFIG_H
#define LUXCUBE_CONFIG_H

#define CC_BUILD_MANUAL
#define CC_BUILD_LINUX
#define CC_BUILD_POSIX
#define CC_BUILD_LUXMIPS
#define CC_BUILD_NOMUSIC	/* the music is Ogg Vorbis: float-heavy to decode, and not ours to ship */

#define LC_BACKEND		100
#define CC_WIN_BACKEND		LC_BACKEND
#define CC_AUD_BACKEND		LC_BACKEND
#ifdef LC_GFX_UPSTREAM
#define CC_GFX_BACKEND		LC_GFX_UPSTREAM
#else
#define CC_GFX_BACKEND		LC_BACKEND
#endif
/* integer sin/cos, no generated water/lava animations (both are float-heavy) */
#define CC_BUILD_FPU_MODE	CC_FPU_MODE_REDUCED
/* Http_Worker.c does not build without a socket backend; nothing in singleplayer uses it and
 * without CC_SSL_BACKEND there is no TLS. */
#define CC_NET_BACKEND		CC_NET_BACKEND_BUILTIN

#include "Core.h"

/* Singleplayer, offline, static: no TLS (CC_SSL/CRT_BACKEND stay undefined, so SSL.c and
 * Certs.c build their stubs), no resource downloader, no dlopen'ed
 * plugins, no system fonts (the texture pack's bitmap font is used). CC_BUILD_NETWORKING itself
 * stays: Platform_Posix.c's socket helpers need the IPv4 code _PlatformBase.h only has with it;
 * singleplayer never opens a socket. */
#undef CC_BUILD_RESOURCES
#undef CC_BUILD_PLUGINS
#undef CC_BUILD_FREETYPE

#endif
