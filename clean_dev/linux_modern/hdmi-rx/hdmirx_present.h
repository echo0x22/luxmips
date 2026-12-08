/* Exclusive direct HDMI viewer frame handoff. All addresses are physical. */
#ifndef HDMIRX_PRESENT_H
#define HDMIRX_PRESENT_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define HRX_PRESENT_BASE 0x05800000u
#define HRX_PRESENT_SLOT_BYTES (1920u * 1088u * 2u)
#define HRX_PRESENT_SLOTS 4u
#define HRX_PRESENT_MASK ((1u << HRX_PRESENT_SLOTS) - 1u)

struct hrx_present_frame {
	__u32 token, y, c, width, height;
};

struct hrx_present_done {
	__u32 token, active_y, active_c;
};

/* The exclusive session owner can request one local audio FIFO reset, then
 * must deliver a continuous second of PCM before advancing its recovery epoch. */
#define HRX_AUDIO_RESYNC _IOW('H', 0x7b, __u32)
/* Same epoch sequence as RESYNC. Retry only on a current FIFO fault. */
#define HRX_AUDIO_RETRY _IOW('H', 0x7c, __u32)
#define HRX_PRESENT_ENABLE _IO('H', 0x77)
#define HRX_PRESENT_FRAME _IOR('H', 0x78, struct hrx_present_frame)
#define HRX_PRESENT_DONE _IOW('H', 0x79, struct hrx_present_done)

/* Also used by the host ownership test. Each of the slots can hold
 * either source mode. Address comparison spans the entire slot so a mode
 * transition cannot accidentally reuse the previous mode's chroma plane. */
static inline unsigned int hrx_present_page(__u32 addr)
{
	if (addr < HRX_PRESENT_BASE || addr - HRX_PRESENT_BASE >= HRX_PRESENT_SLOTS * HRX_PRESENT_SLOT_BYTES)
		return 0;
	return 1u << ((addr - HRX_PRESENT_BASE) / HRX_PRESENT_SLOT_BYTES);
}

static inline __u32 hrx_present_target(unsigned int busy, __u32 previous)
{
	unsigned int prev_slot = 0;

	if (previous >= HRX_PRESENT_BASE &&
	    previous - HRX_PRESENT_BASE < HRX_PRESENT_SLOTS * HRX_PRESENT_SLOT_BYTES)
		prev_slot = 1u + (previous - HRX_PRESENT_BASE) / HRX_PRESENT_SLOT_BYTES;
	for (unsigned int step = 0; step < HRX_PRESENT_SLOTS; step++) {
		unsigned int slot = (prev_slot + step) % HRX_PRESENT_SLOTS;
		if (!(busy & (1u << slot)))
			return HRX_PRESENT_BASE + slot * HRX_PRESENT_SLOT_BYTES;
	}
	return 0;
}

#endif
