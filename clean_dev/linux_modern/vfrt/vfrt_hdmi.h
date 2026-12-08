/* SPDX-License-Identifier: GPL-2.0-only */
/* HDMI VIN and display slots. One frame is two consecutive 1280x720 tile0 planes. */
#ifndef VFRT_HDMI_H
#define VFRT_HDMI_H
#include <stdint.h>
#define VFRT_HDMI_HELLO   0x400u
#define VFRT_HDMI_FLIP    0x401u
#define VFRT_HDMI_ABI     0x48440001u
#define VFRT_HDMI_SRC0    0x05800000u
#define VFRT_HDMI_PLANE   (1280u * 720u)
#define VFRT_HDMI_FRAME   (2u * VFRT_HDMI_PLANE)
#define VFRT_HDMI_SRC1    (VFRT_HDMI_SRC0 + VFRT_HDMI_FRAME)
#define VFRT_HDMI_DST0    (VFRT_HDMI_SRC1 + VFRT_HDMI_FRAME)
#define VFRT_HDMI_DST1    (VFRT_HDMI_DST0 + VFRT_HDMI_FRAME)

static inline int vfrt_hdmi_valid(uint32_t src, uint32_t dst, unsigned width, unsigned height)
{
	return (src == VFRT_HDMI_SRC0 || src == VFRT_HDMI_SRC1) &&
	       (dst == VFRT_HDMI_DST0 || dst == VFRT_HDMI_DST1) &&
	       width == 1280 && height == 720;
}
#endif
