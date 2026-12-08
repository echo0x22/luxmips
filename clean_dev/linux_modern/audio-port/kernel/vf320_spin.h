// SPDX-License-Identifier: GPL-2.0-only
/* HDMI stereo PCM capture on the SPIN path (vf320_spin.c). The playback driver owns the
 * shared control block. */
#ifndef VF320_SPIN_H
#define VF320_SPIN_H
#ifdef __KERNEL__
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/mutex.h>
#endif

#define VF_SPIN_BYTES 65536

struct vf_spin {
	struct mutex mutex;
	struct device *dev;
	void __iomem *reg;
	void *ring;
	dma_addr_t dma;
	u32 bytes, peak[2], changes, control, irq0, irq1;
	u32 generation, stopped_control, stopped_irq0, stopped_irq1;
	u16 before_trigger, after_trigger, stopped_reader, stopped_writer;
	u16 initial, final, length, reader, period;
	u32 base, format, divider;
	u64 produced, consumed, last_poll, last_progress;
	bool active, registers_saved, poisoned;
	int result;
};

int vf_spin_init(struct device *dev, struct vf_spin *s);
int vf_spin_begin(struct vf_spin *s, void __iomem *audio, u32 divider_select);
int vf_spin_read(struct vf_spin *s, void *buf, unsigned int count);
int vf_spin_end(struct vf_spin *s, void __iomem *audio);
int vf_spin_capture(struct vf_spin *s, void __iomem *audio, u32 divider_select);
#endif
