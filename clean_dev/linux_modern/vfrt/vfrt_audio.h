/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt audio kernels (ops 0x100-0x1FF): AAC (faad2, fixed point) and Opus (fixed point) decoded on
 * the second CPU into 48 kHz stereo s16. Shared between the firmware (kernels_audio.c) and the Linux
 * client (vfrt_audio_client.h). One decoder instance at a time (a new OPEN replaces the old one).
 *
 * Audio app area, physical 0x05300000-0x0537FFFF (the menu's area follows at 0x05380000):
 *   +0x00000  input slot (16 KiB): Linux writes the access unit / the codec config here
 *   +0x10000  output slot (24 KiB = 6144 frames of 48 kHz stereo s16), the SCPU writes it back
 *   +0x28000  the audio kernels' own stack (64 KiB; the firmware's stack is 16 KiB)
 *   +0x38000  decoder arena (288 KiB) */
#ifndef VFRT_AUDIO_H
#define VFRT_AUDIO_H

#define VFRT_AUDIO_PHYS		0x05300000u
#define VFRT_AUDIO_SIZE		0x00080000u
#define VFRT_AUDIO_IN		(VFRT_AUDIO_PHYS + 0x00000u)
#define VFRT_AUDIO_IN_MAX	0x4000u
#define VFRT_AUDIO_OUT		(VFRT_AUDIO_PHYS + 0x10000u)
#define VFRT_AUDIO_OUT_FRAMES	6144u
#define VFRT_AUDIO_STACK_TOP	(VFRT_AUDIO_PHYS + 0x38000u)
#define VFRT_AUDIO_ARENA	(VFRT_AUDIO_PHYS + 0x38000u)
#define VFRT_AUDIO_ARENA_SIZE	0x48000u

#define VFRT_AUDIO_MAGIC	0x31445541u	/* "AUD1" */

enum {
	VFRT_OP_AUDIO_HELLO = 0x100,	/* -> VFRT_AUDIO_MAGIC */
	VFRT_OP_AUDIO_OPEN,		/* a: codec, rate, channels, config bytes (in the input slot) -> handle | err */
	VFRT_OP_AUDIO_DECODE,		/* a: handle, input bytes -> frames written to the output slot | err */
	VFRT_OP_AUDIO_CLOSE,		/* a: handle */
	VFRT_OP_AUDIO_INFO,		/* -> arena bytes in use (low 20 bits) | channels << 20 | 1 << 31 if open */
};
enum { VFRT_AUDIO_AAC = 2, VFRT_AUDIO_OPUS = 3 };	/* = LXRX_AAC / LXRX_OPUS */
#define VFRT_AUDIO_ERR		0xffffffffu	/* any error: the caller decodes on the main CPU */
#endif
