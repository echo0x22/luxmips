// SPDX-License-Identifier: GPL-2.0-only
/* Fixed 48 kHz stereo PCM capture on the factory HDMI SPIN path.
 * Factory 0x802fb81c configures the ring and format, 0x802fc2c4 starts DMA,
 * 0x802fc074 consumes 16-byte write indices. Poll instead of enabling IRQs.
 * No output, amplifier, or companion controls are involved.
 */
#ifdef __KERNEL__
#include <linux/delay.h>
#include <linux/ioport.h>
#include <linux/ktime.h>
#endif
#include "vf320_spin.h"

#define SPIN_BASE 0x1880a400
#define SPIN_ENABLE 0x00080808
#define SPIN_DMA BIT(19)
#define SPIN_IRQ0 (BIT(14) | BIT(12))
#define SPIN_IRQ1 BIT(0)
#define SPIN_FORMAT 0x00010b07
#define SPIN_DIVIDER 0x000083ff

static void vf_spin_free(void *data)
{
	struct vf_spin *s = data;

	if (s->active) {
		dev_err(s->dev, "SPIN failed to stop, retaining its 64 KiB DMA ring\n");
		return;
	}
	dma_free_coherent(s->dev, VF_SPIN_BYTES, s->ring, s->dma);
}

int vf_spin_init(struct device *dev, struct vf_spin *s)
{
	struct resource resource = DEFINE_RES_MEM_NAMED(SPIN_BASE, 0x20, "HDMI SPIN");
	int rc;

	s->reg = devm_ioremap_resource(dev, &resource);
	if (IS_ERR(s->reg))
		return PTR_ERR(s->reg);
	s->dev = dev;
	s->ring = dma_alloc_coherent(dev, VF_SPIN_BYTES, &s->dma, GFP_KERNEL);
	if (!s->ring)
		return -ENOMEM;
	rc = devm_add_action_or_reset(dev, vf_spin_free, s);
	if (rc)
		return rc;
	if (!s->dma || s->dma > 0x20000000 - VF_SPIN_BYTES || s->dma % 32)
		return -ERANGE;
	s->result = -ENODATA;
	return 0;
}

static void replace(void __iomem *reg, u32 mask, u32 value)
{
	writel((readl(reg) & ~mask) | (value & mask), reg);
}

/* Called with the playback register lock when playback is open. IRQ enable
 * halfwords share words with W1C status. Restore only events raised by SPIN. */
int vf_spin_end(struct vf_spin *s, void __iomem *audio)
{
	void __iomem *r = s->reg;
	u32 irq0, irq1, fresh0, fresh1;
	int rc = 0;

	if (s->active) {
		s->stopped_reader = readw(r + 8);
		s->stopped_writer = readw(r + 0x0a);
		s->stopped_control = readl(audio + 4);
		s->stopped_irq0 = readl(audio + 8);
		s->stopped_irq1 = readl(audio + 0x10);
		/* Factory STOP drops receiver clock, then interface, then DMA.
		 * Keep the shared word and the original clock setting intact. */
		replace(audio + 4, BIT(11), 0);
		replace(audio + 4, BIT(3), 0);
		replace(audio + 4, SPIN_DMA, 0);
		writew(0, r + 8);
		replace(audio + 4, BIT(11), s->control);
		if ((readl(audio + 4) ^ s->control) & SPIN_ENABLE) {
			s->poisoned = true;
			return -EIO; /* keep the coherent ring mapped while DMA could be active */
		}
		s->active = false;
	}
	if (s->registers_saved) {
		writew(s->reader, r + 8);
		writew(s->period, r + 0x10);
		writew(s->length, r + 4);
		writel(s->base, r);
		replace(r + 0x18, SPIN_FORMAT, s->format);
		replace(r + 0x1c, SPIN_DIVIDER, s->divider);
		if (readl(r) != s->base || readw(r + 4) != s->length ||
		    readw(r + 8) != s->reader || readw(r + 0x10) != s->period ||
		    ((readl(r + 0x18) ^ s->format) & SPIN_FORMAT) ||
		    ((readl(r + 0x1c) ^ s->divider) & SPIN_DIVIDER))
			rc = -EIO;
		s->registers_saved = false;
	}
	irq0 = readl(audio + 8);
	irq1 = readl(audio + 0x10);
	fresh0 = (irq0 & ~s->irq0) & (SPIN_IRQ0 << 16);
	fresh1 = (irq1 & ~s->irq1) & (SPIN_IRQ1 << 16);
	writel((irq0 & 0xffff & ~SPIN_IRQ0) | (s->irq0 & SPIN_IRQ0) | fresh0, audio + 8);
	writel((irq1 & 0xffff & ~SPIN_IRQ1) | (s->irq1 & SPIN_IRQ1) | fresh1, audio + 0x10);
	if (((readl(audio + 8) ^ s->irq0) & SPIN_IRQ0) ||
	    ((readl(audio + 0x10) ^ s->irq1) & SPIN_IRQ1))
		rc = -EIO;
	if (rc)
		s->poisoned = true;
	return rc;
}

int vf_spin_begin(struct vf_spin *s, void __iomem *audio, u32 divider_select)
{
	void __iomem *r = s->reg;

	if (s->poisoned)
		return -EIO;
	if (s->active)
		return -EBUSY;
	s->bytes = s->changes = s->peak[0] = s->peak[1] = 0;
	s->initial = s->final = 0;
	s->produced = s->consumed = 0;
	s->control = readl(audio + 4);
	s->irq0 = readl(audio + 8);
	s->irq1 = readl(audio + 0x10);
	if (s->control & (SPIN_DMA | BIT(3)))
		return -EBUSY;
	writew(s->irq0 & ~SPIN_IRQ0, audio + 8);
	writew(s->irq1 & ~SPIN_IRQ1, audio + 0x10);
	if ((readw(audio + 8) & SPIN_IRQ0) || (readw(audio + 0x10) & SPIN_IRQ1))
		goto fail;
	s->base = readl(r);
	s->length = readw(r + 4);
	s->reader = readw(r + 8);
	s->period = readw(r + 0x10);
	s->format = readl(r + 0x18);
	s->divider = readl(r + 0x1c);
	s->registers_saved = true;
	replace(r + 0x18, SPIN_FORMAT, BIT(2));
	writel((u32)s->dma, r);
	writew(VF_SPIN_BYTES / 16, r + 4);
	writew(0x2000 / 16, r + 0x10);
	replace(r + 0x1c, SPIN_DIVIDER, BIT(15) |
		((divider_select & BIT(31) ? 198000000u : 108000000u) / (48000 * 128)));
	s->before_trigger = readw(r + 0x0a);
	if (s->before_trigger >= VF_SPIN_BYTES / 16 || readl(r) != s->dma || readw(r + 4) != VF_SPIN_BYTES / 16)
		goto fail;
	/* Factory spin_platform_trigger (+0x118) zeroes RD immediately before
	 * START. WR can still report an offset from the previous clip while
	 * the next generation's DMA is parked at zero. Realign RD to live WR
	 * only after observing movement in vf_spin_progress(). */
	writew(0, r + 8);
	dma_wmb();
	/* Match the vendor's ordered interface, DMA and receiver-clock enables. */
	s->active = true;
	replace(audio + 4, BIT(3), BIT(3));
	replace(audio + 4, SPIN_DMA, SPIN_DMA);
	replace(audio + 4, BIT(11), BIT(11));
	if ((readl(audio + 4) & SPIN_ENABLE) != SPIN_ENABLE)
		goto fail;
	s->initial = s->final = s->after_trigger = readw(r + 0x0a);
	if (s->initial >= VF_SPIN_BYTES / 16)
		goto fail;
	s->last_poll = s->last_progress = ktime_get_ns();
	s->generation++;
	s->result = 0;
	return 0;
fail:
	vf_spin_end(s, audio);
	return -EIO;
}

static int vf_spin_progress(struct vf_spin *s)
{
	u64 now = ktime_get_ns();
	u32 units = VF_SPIN_BYTES / 16;
	u16 pos = readw(s->reg + 0x0a);

	/* Stereo S16 fills the entire ring in 341 ms. Even an identical pointer
	 * is ambiguous after such a delay; discard this capture generation. */
	if (now - s->last_poll >= 300000000ull || pos >= units)
		return -EOVERFLOW;
	s->last_poll = now;
	if (pos != s->final) {
		u32 delta = (pos - s->final) & (units - 1);
		/* At 48 kHz stereo S16, a 16-byte unit takes 83.3 us. Allow
		 * a 32-unit DMA burst and rate tolerance. A previous run's
		 * cursor can reset to zero after trigger; it is not a wrap. */
		bool plausible = delta * 80000ull <= now - s->last_progress + 2560000;
		if (!s->changes) {
			/* Discard this first interval. Only a subsequent genuine
			 * advance from the new baseline can publish bytes. */
			s->initial = pos;
			writew(pos, s->reg + 8);
			if (plausible)
				s->changes = 1;
		} else if (!plausible) {
			return -EOVERFLOW;
		} else {
			s->produced += delta * 16;
			s->changes++;
		}
		s->final = pos;
		if (plausible)
			s->last_progress = now;
	}
	if (s->produced - s->consumed >= VF_SPIN_BYTES - 16)
		return -EOVERFLOW;
	return now - s->last_progress >= 200000000ull ? -ETIMEDOUT : 0;
}

int vf_spin_read(struct vf_spin *s, void *buf, unsigned int count)
{
	u32 start, head;
	int rc;

	if (!s->active || s->poisoned)
		return -EPIPE;
	if (!count || count % 16)
		return -EINVAL;
	rc = vf_spin_progress(s);
	if (rc)
		return rc;
	if (count > s->produced - s->consumed)
		count = s->produced - s->consumed;
	if (!count)
		return -EAGAIN;
	start = (s->initial * 16 + s->consumed) & (VF_SPIN_BYTES - 1);
	head = count < VF_SPIN_BYTES - start ? count : VF_SPIN_BYTES - start;
	dma_rmb();
	memcpy(buf, s->ring + start, head);
	memcpy((u8 *)buf + head, s->ring, count - head);
	for (u32 i = 0; i < count / 2; i += 2) {
		const __le16 *samples = buf;
		/* Reject an IEC61937 Pa/Pb at the beginning of an IEC60958 frame. */
		if (le16_to_cpu(samples[i]) == 0xf872 && le16_to_cpu(samples[i+1]) == 0x4e1f)
			return -EPROTO;
	}
	s->consumed += count;
	writew((s->initial + s->consumed / 16) & (VF_SPIN_BYTES / 16 - 1), s->reg + 8);
	return count;
}

int vf_spin_capture(struct vf_spin *s, void __iomem *audio, u32 divider_select)
{
	int rc = vf_spin_begin(s, audio, divider_select);
	u64 began;

	if (rc)
		return rc;
	began = ktime_get_ns();
	while (ktime_get_ns() - began < 200000000ull && s->produced < 24576) {
		usleep_range(900, 1600);
		rc = vf_spin_progress(s);
		if (rc)
			break;
	}
	if (!rc && !s->produced)
		rc = -ETIMEDOUT;
	if (vf_spin_end(s, audio))
		rc = -EIO;
	if (!rc) {
		dma_rmb();
		s->bytes = s->produced;
		for (u32 i = 0; i < s->bytes / 2; i++) {
			u32 at = (s->initial * 8 + i) & (VF_SPIN_BYTES / 2 - 1);
			s16 sample = le16_to_cpu(((__le16 *)s->ring)[at]);
			s->peak[i & 1] = max(s->peak[i & 1], (u32)abs((int)sample));
		}
	}
	return rc;
}
