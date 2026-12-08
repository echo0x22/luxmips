// SPDX-License-Identifier: GPL-2.0-only
/* snd-vf320: ALSA playback on the HiChip D3100 I2SO -> SPO audio path of the VF320.
 * 48 kHz S16 stereo only. The DMA ring is coherent memory with real hardware cursors,
 * polled by an hrtimer because the audio IRQ is not mapped. There is no mmap, so every
 * sample passes the software volume, tone and limiter in vf_copy(). The AC6955F companion
 * (amplifier, mute) is driven from userspace by vf-play. The HDMI stereo capture device
 * (vf320_spin.c) borrows this block's clocks and shared reset.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/control.h>
#include <sound/core.h>
#include <sound/info.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include "vfaudio_hw.h"
#include "vf_tone.h"
#include "vf320_spin.h"

static bool spindiag;
module_param(spindiag, bool, 0444);
MODULE_PARM_DESC(spindiag, "Enable a bounded HDMI audio input capture diagnostic");
static bool hdmipcm = true;
module_param(hdmipcm, bool, 0444);
MODULE_PARM_DESC(hdmipcm, "Enable the optional HDMI stereo capture device");

struct vf_region { const char *name; u32 base, bytes; void __iomem *io; };
enum vf_xrun_reason { VF_XRUN_NONE, VF_XRUN_INDEX, VF_XRUN_LATE, VF_XRUN_PAST,
	VF_XRUN_STALL, VF_XRUN_EMPTY, VF_XRUN_ALSA_EMPTY_STOP, VF_XRUN_START,
	VF_XRUN_ACK, VF_XRUN_COPY, VF_XRUN_REASONS };
static const char *const xrun_name[] = {
	"none", "invalid-index", "late-tick", "past-published", "dma-stall",
	"empty-ring", "alsa-empty-stop", "empty-start", "invalid-ack", "copy-cursor"
};
struct vf_xrun_stats {
	u32 counts[VF_XRUN_REASONS], last, total, last_pos, last_queued;
	u64 last_gap_ns, max_tick_gap_ns;
};
struct vf320 {
	struct snd_card *card;
	struct snd_pcm_substream *stream;
	struct vf_audio_io hw;
	struct vf_region region[6];
	struct clk_bulk_data *clocks;
	int nclocks;
	void *dma;
	dma_addr_t dma_addr;
	spinlock_t lock;
	struct hrtimer timer;
	u64 consumed, produced, published, last_tick_ns, last_progress_ns;
	snd_pcm_uframes_t appl;
	u32 read_frame, notified, provided, ring_frames, capacity;
	struct vf_tone tone;
	struct vf_xrun_stats xruns;
	struct vf_spin spin;
	struct miscdevice capture_device;
	bool capture_registered, capture_open, prepared;
	unsigned volume;
	bool enabled, running, opened;
	u8 old_pad;
};

static void __iomem *vf_addr(struct vf320 *v, u32 addr)
{
	unsigned int i;
	for (i = 0; i < ARRAY_SIZE(v->region); ++i)
		if (addr >= v->region[i].base &&
		    addr < v->region[i].base + v->region[i].bytes)
			return v->region[i].io + addr - v->region[i].base;
	/* All addresses come from the fixed, differential-tested recipe. */
	BUG();
}
static u32 vf_read(void *p, u32 a) { return readl(vf_addr(p, a)); }
static void vf_write(void *p, u32 a, u32 val) { writel(val, vf_addr(p, a)); }
static void vf_half(void *p, u32 a, unsigned val) { writew(val, vf_addr(p, a)); }
static void vf_byte(void *p, u32 a, unsigned val) { writeb(val, vf_addr(p, a)); }

/* Caller holds v->lock. Leave 32 bytes free so equal read/write means empty.
 * Any final 32 bytes of a full ALSA ring are published by the next timer tick. */
static void vf_publish(struct vf320 *v)
{
	u64 available = min(v->produced, v->consumed + v->ring_frames - 8);
	u32 pos = (u32)(available & (v->ring_frames - 1)) & ~7u;
	v->published = available & ~7ull;
	dma_wmb();
	writew(pos / 4, vf_addr(v, VF_AUDIO_SND + 0x38));
}

static void vf_stop_locked(struct vf320 *v)
{
	v->running = false;
	vf_audio_stop(&v->hw);
	vf_audio_gain(&v->hw, false);
}

/* Called under the register lock. Retain the last event across DROP/PREPARE. */
static void vf_record_xrun(struct vf320 *v, enum vf_xrun_reason reason, u32 pos, u64 gap)
{
	v->xruns.last = reason;
	v->xruns.counts[reason]++;
	v->xruns.total++;
	v->xruns.last_gap_ns = gap;
	v->xruns.last_pos = pos;
	v->xruns.last_queued = v->published - v->consumed;
}

static enum hrtimer_restart vf_tick(struct hrtimer *timer)
{
	struct vf320 *v = container_of(timer, struct vf320, timer);
	struct snd_pcm_substream *s;
	u64 now = ktime_get_ns();
	unsigned long flags;
	u32 pos, delta, periods = 0;
	enum vf_xrun_reason failed = VF_XRUN_NONE;
	u64 gap;

	spin_lock_irqsave(&v->lock, flags);
	if (!v->running) {
		spin_unlock_irqrestore(&v->lock, flags);
		return HRTIMER_NORESTART;
	}
	s = v->stream;
	pos = readw(vf_addr(v, VF_AUDIO_SND + 0x3a)) * 4u;
	gap = now - v->last_tick_ns;
	v->xruns.max_tick_gap_ns = max(v->xruns.max_tick_gap_ns, gap);
	/* Both ring sizes retain an unambiguous cursor window. Stationary DMA
	 * has its own 10 ms deadline even when a larger ring is negotiated. */
	if (pos >= v->ring_frames) {
		failed = VF_XRUN_INDEX;
	} else if (vf_audio_poll_late(v->ring_frames, gap)) {
		failed = VF_XRUN_LATE;
	} else {
		delta = (pos - v->read_frame) & (v->ring_frames - 1);
		if (v->consumed + delta > v->published) {
			failed = VF_XRUN_PAST;
		} else {
			v->consumed += delta;
			v->read_frame = pos;
			if (delta)
				v->last_progress_ns = now;
			if (now - v->last_progress_ns >= 10000000ull)
				failed = v->consumed == v->published ? VF_XRUN_EMPTY : VF_XRUN_STALL;
			periods = (u32)(v->consumed / VF_AUDIO_PERIOD) - v->notified;
			v->notified += periods;
			vf_publish(v);
		}
	}
	v->last_tick_ns = now;
	if (failed) {
		vf_record_xrun(v, failed, pos, gap);
		vf_stop_locked(v);
	}
	spin_unlock_irqrestore(&v->lock, flags);
	if (failed) {
		snd_pcm_stop_xrun(s);
		return HRTIMER_NORESTART;
	}
	while (periods--)
		snd_pcm_period_elapsed(s);
	hrtimer_forward_now(timer, ns_to_ktime(1000000));
	return HRTIMER_RESTART;
}

static const struct snd_pcm_hardware vf_caps = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_NO_REWINDS,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000, .rate_max = 48000,
	.channels_min = 2, .channels_max = 2,
	.buffer_bytes_max = VF_HDMI_AUDIO_FRAMES * 4,
	.period_bytes_min = VF_AUDIO_PERIOD * 4,
	.period_bytes_max = VF_AUDIO_PERIOD * 4,
	.periods_min = 4, .periods_max = 16,
};
static const unsigned int vf_periods[] = { 4, 16 };
static const struct snd_pcm_hw_constraint_list vf_period_list = {
	.count = ARRAY_SIZE(vf_periods), .list = vf_periods,
};

/* On this single-CPU SoC USB0 reset shares SYS80. Re-read for each edge:
 * the USB driver can change its bit during the audio reset pulse. */
static void vf_reset_audio(struct vf320 *v)
{
	void __iomem *reset = vf_addr(v, VF_AUDIO_SYS + 0x80);
	unsigned long flags;

	local_irq_save(flags);
	writel(readl(reset) | BIT(5), reset);
	local_irq_restore(flags);
	usleep_range(1000, 1500);
	local_irq_save(flags);
	writel(readl(reset) & ~BIT(5), reset);
	local_irq_restore(flags);
}

static int vf_playback_open(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags;
	int ret;

	s->runtime->hw = vf_caps;
	s->runtime->hw.buffer_bytes_max = v->capacity * 4u;
	s->runtime->hw.periods_max = v->capacity / VF_AUDIO_PERIOD;
	ret = snd_pcm_hw_constraint_list(s->runtime, 0, SNDRV_PCM_HW_PARAM_PERIODS,
		&vf_period_list);
	if (ret)
		return ret;
	ret = snd_pcm_hw_constraint_step(s->runtime, 0, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 8);
	if (ret)
		return ret;
	ret = clk_bulk_prepare_enable(v->nclocks, v->clocks);
	if (ret)
		return ret;
	/* apll_dai_init toggles only audio reset SYS80.bit5, for 1 ms. */
	vf_reset_audio(v);
	vf_audio_stop(&v->hw);
	vf_audio_gain(&v->hw, false);
	v->old_pad = readb(vf_addr(v, VF_AUDIO_SYS + 0x505));
	writeb(3, vf_addr(v, VF_AUDIO_SYS + 0x505)); /* golden L05 -> SPO */
	spin_lock_irqsave(&v->lock, flags);
	v->stream = s;
	v->opened = true;
	spin_unlock_irqrestore(&v->lock, flags);
	return 0;
}

/* A capture trial and a playback open must never race the shared reset. */
static int vf_open(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	int rc;

	if (!mutex_trylock(&v->spin.mutex))
		return -EBUSY;
	rc = vf_playback_open(s);
	mutex_unlock(&v->spin.mutex);
	return rc;
}

static int vf_sync_stop(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	hrtimer_cancel(&v->timer);
	return 0;
}

/* The capture fd borrows the already-prepared playback session's clocks.
 * Stop writing its ring before playback disables clocks or pulses shared reset. */
static void vf_end_capture(struct vf320 *v)
{
	unsigned long flags;

	if (!v->spin.active)
		return;
	spin_lock_irqsave(&v->lock, flags);
	vf_spin_end(&v->spin, v->region[0].io);
	spin_unlock_irqrestore(&v->lock, flags);
}

static int vf_close(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags;
	mutex_lock(&v->spin.mutex);
	vf_end_capture(v);
	v->prepared = false;
	spin_lock_irqsave(&v->lock, flags);
	vf_stop_locked(v);
	spin_unlock_irqrestore(&v->lock, flags);
	hrtimer_cancel(&v->timer);
	writeb(v->old_pad, vf_addr(v, VF_AUDIO_SYS + 0x505));
	spin_lock_irqsave(&v->lock, flags);
	v->stream = NULL;
	v->opened = false;
	spin_unlock_irqrestore(&v->lock, flags);
	clk_bulk_disable_unprepare(v->nclocks, v->clocks);
	mutex_unlock(&v->spin.mutex);
	return 0;
}

static int vf_hw_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned int frames = params_buffer_size(p);

	if (params_format(p) != SNDRV_PCM_FORMAT_S16_LE || params_rate(p) != 48000 ||
	    params_channels(p) != 2 || frames > v->capacity ||
	    (frames != VF_AUDIO_FRAMES && frames != VF_HDMI_AUDIO_FRAMES) ||
	    params_period_size(p) != VF_AUDIO_PERIOD)
		return -EINVAL;
	return 0;
}

static int vf_setup_playback(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags;
	int ret;
	hrtimer_cancel(&v->timer);
	spin_lock_irqsave(&v->lock, flags);
	vf_stop_locked(v);
	spin_unlock_irqrestore(&v->lock, flags);
	/* No assumption that disabling DMA resets its read index. Reapply the
	 * exact vendor audio reset and refuse prepare if the index is nonzero. */
	vf_reset_audio(v);
	spin_lock_irqsave(&v->lock, flags);
	vf_audio_gain(&v->hw, false);
	if (readw(vf_addr(v, VF_AUDIO_SND + 0x3a))) {
		spin_unlock_irqrestore(&v->lock, flags);
		return -EIO;
	}
	v->ring_frames = s->runtime->buffer_size;
	memset(v->dma, 0, v->ring_frames * 4u);
	memset(&v->tone, 0, sizeof(v->tone));
	ret = vf_audio_configure_ring(&v->hw, (u32)v->dma_addr, v->ring_frames);
	v->produced = v->consumed = v->published = 0;
	v->notified = v->read_frame = 0;
	v->provided = 0;
	/* Core resets appl_ptr to 0 AFTER .prepare via IOCTL1_RESET. */
	v->appl = 0;
	spin_unlock_irqrestore(&v->lock, flags);
	return ret;
}

static int vf_prepare(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	int rc;

	mutex_lock(&v->spin.mutex);
	vf_end_capture(v);
	rc = vf_setup_playback(s);
	v->prepared = !rc;
	mutex_unlock(&v->spin.mutex);
	return rc;
}

static int vf_trigger(struct snd_pcm_substream *s, int cmd)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags;
	int ret = 0;
	spin_lock_irqsave(&v->lock, flags);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		if (v->produced < 8) {
			vf_record_xrun(v, VF_XRUN_START, v->read_frame, 0);
			ret = -EPIPE;
			break;
		}
		vf_publish(v);
		vf_audio_gain(&v->hw, v->enabled);
		vf_audio_start(&v->hw);
		v->last_tick_ns = v->last_progress_ns = ktime_get_ns();
		v->running = true;
		hrtimer_start(&v->timer, ns_to_ktime(1000000), HRTIMER_MODE_REL);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
		/* ALSA sets its final state after the STOP callback. Record an
		 * observed stop-threshold underrun separately from timer errors. */
		if (v->running && s->runtime->state == SNDRV_PCM_STATE_RUNNING &&
		    snd_pcm_playback_avail(s->runtime) >= s->runtime->stop_threshold)
			vf_record_xrun(v, VF_XRUN_ALSA_EMPTY_STOP, v->read_frame,
				ktime_get_ns() - v->last_tick_ns);
		fallthrough;
	case SNDRV_PCM_TRIGGER_SUSPEND:
		vf_stop_locked(v);
		break;
	default:
		ret = -EINVAL;
	}
	spin_unlock_irqrestore(&v->lock, flags);
	return ret;
}

static snd_pcm_uframes_t vf_pointer(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	u32 pos = readw(vf_addr(v, VF_AUDIO_SND + 0x3a)) * 4u;
	return pos < v->ring_frames ? pos : SNDRV_PCM_POS_XRUN;
}

static int vf_ack(struct snd_pcm_substream *s)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	struct snd_pcm_runtime *r = s->runtime;
	snd_pcm_uframes_t appl = READ_ONCE(r->control->appl_ptr), delta;
	unsigned long flags;
	int ret = 0;
	spin_lock_irqsave(&v->lock, flags);
	delta = appl >= v->appl ? appl - v->appl : r->boundary - v->appl + appl;
	/* Rewind/forward of unprovided audio is not supported. */
	if (delta > v->ring_frames || delta > v->provided || (delta & 7)) {
		vf_record_xrun(v, VF_XRUN_ACK, v->read_frame, 0);
		ret = -EPIPE;
	} else {
		v->appl = appl;
		v->produced += delta;
		v->provided -= delta;
		vf_publish(v);
	}
	spin_unlock_irqrestore(&v->lock, flags);
	return ret;
}

/* Full-scale ceiling of the software limiter, 32768 = unity. The module default
 * VF_AUDIO_PCM_PEAK (128, -48 dBFS) is safe on an unknown setup because the amplifier is
 * loud at full scale; the boot scripts pass the working value (peak= in lux-audio.conf). */
static unsigned int peak = VF_AUDIO_PCM_PEAK;
module_param(peak, uint, 0644);
MODULE_PARM_DESC(peak, "gain ceiling, 32768 = unity, up to 131072 (+12 dB, soft-limited)");

/* One snapshot per PCM copy, so a stereo block always uses one complete
 * bass/treble selection. Neutral is also the standalone module default. */
static unsigned int tone_pair = (10 << 5) | 10;

static int vf_tone_param_set(const char *val, const struct kernel_param *kp)
{
	int bass, treble;
	char extra;
	if (!val || sscanf(val, "%d %d %c", &bass, &treble, &extra) != 2 ||
	    bass < -10 || bass > 10 || treble < -10 || treble > 10)
		return -EINVAL;
	WRITE_ONCE(tone_pair, ((bass + 10) << 5) | (treble + 10));
	return 0;
}

static int vf_tone_param_get(char *buf, const struct kernel_param *kp)
{
	unsigned int pair = READ_ONCE(tone_pair);
	return sprintf(buf, "%d %d\n", (int)(pair >> 5) - 10, (int)(pair & 31) - 10);
}

static const struct kernel_param_ops vf_tone_ops = {
	.set = vf_tone_param_set, .get = vf_tone_param_get,
};
module_param_cb(tone, &vf_tone_ops, NULL, 0644);
MODULE_PARM_DESC(tone, "PCM bass and treble (-10..10 each, 1.2 dB/step)");

static int vf_copy(struct snd_pcm_substream *s, int channel, unsigned long pos,
		   struct iov_iter *iter, unsigned long bytes)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	__le16 tmp[64];
	struct vf_tone tone;
	unsigned pair = READ_ONCE(tone_pair);
	unsigned volume = READ_ONCE(v->volume);
	unsigned cap = clamp_t(unsigned, READ_ONCE(peak), 1, VF_AUDIO_PEAK_MAX);
	bool enabled = READ_ONCE(v->enabled);
	unsigned long n, i;
	unsigned long flags, frames = bytes / 4;
	unsigned long original_pos = pos;
	/* Hardware contract: 32-byte transfer units, like vendor XFER.
	 * Reject a partial unit explicitly instead of silently dropping its tail. */
	if (channel != 0 || ((pos | bytes) & 31) || pos > v->ring_frames * 4u ||
	    bytes > v->ring_frames * 4u - pos)
		return -EINVAL;
	spin_lock_irqsave(&v->lock, flags);
	if (v->provided + frames > v->ring_frames ||
	    pos != ((v->produced + v->provided) & (v->ring_frames - 1)) * 4) {
		vf_record_xrun(v, VF_XRUN_COPY, v->read_frame, 0);
		spin_unlock_irqrestore(&v->lock, flags);
		return -EPIPE;
	}
	tone = v->tone;
	spin_unlock_irqrestore(&v->lock, flags);
	vf_tone_set(&tone, (int)(pair >> 5) - 10, (int)(pair & 31) - 10);
	while (bytes) {
		n = min_t(unsigned long, bytes, sizeof(tmp));
		if (!copy_from_iter_full(tmp, n, iter))
			return -EFAULT;
		if (tone.active_band.bass || tone.active_band.treble || tone.fade)
			for (i = 0; i < n / 2; i++)
				tmp[i] = cpu_to_le16(vf_tone_channel(&tone, i & 1, (s16)le16_to_cpu(tmp[i])));
		for (i = 0; i < n / 2; i++)
			tmp[i] = cpu_to_le16(vf_audio_scale((s16)le16_to_cpu(tmp[i]), volume, enabled, cap));
		memcpy(v->dma + pos, tmp, n);
		pos += n;
		bytes -= n;
	}
	spin_lock_irqsave(&v->lock, flags);
	if (original_pos != ((v->produced + v->provided) & (v->ring_frames - 1)) * 4) {
		vf_record_xrun(v, VF_XRUN_COPY, v->read_frame, 0);
		spin_unlock_irqrestore(&v->lock, flags);
		return -EPIPE;
	}
	v->tone = tone;
	v->provided += frames;
	spin_unlock_irqrestore(&v->lock, flags);
	return 0;
}

static int vf_silence(struct snd_pcm_substream *s, int channel,
		      unsigned long pos, unsigned long bytes)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags, frames = bytes / 4;
	if (channel != 0 || ((pos | bytes) & 31) || pos > v->ring_frames * 4u ||
	    bytes > v->ring_frames * 4u - pos)
		return -EINVAL;
	spin_lock_irqsave(&v->lock, flags);
	/* Automatic background silence outside the application cursor is not
	 * supported; never count it as provided user frames. */
	if (v->provided + frames > v->ring_frames ||
	    pos != ((v->produced + v->provided) & (v->ring_frames - 1)) * 4) {
		spin_unlock_irqrestore(&v->lock, flags);
		return -EPIPE;
	}
	memset(v->dma + pos, 0, bytes);
	memset(&v->tone, 0, sizeof(v->tone));
	v->provided += frames;
	spin_unlock_irqrestore(&v->lock, flags);
	return 0;
}

static int vf_ioctl(struct snd_pcm_substream *s, unsigned int cmd, void *arg)
{
	struct vf320 *v = snd_pcm_substream_chip(s);
	unsigned long flags;
	if (cmd == SNDRV_PCM_IOCTL1_RESET) {
		spin_lock_irqsave(&v->lock, flags);
		if (v->running) {
			spin_unlock_irqrestore(&v->lock, flags);
			return -EBUSY;
		}
		vf_stop_locked(v);
		if (readw(vf_addr(v, VF_AUDIO_SND + 0x3a))) {
			spin_unlock_irqrestore(&v->lock, flags);
			return -EIO;
		}
		v->produced = v->consumed = v->published = 0;
		memset(&v->tone, 0, sizeof(v->tone));
		v->notified = v->read_frame = 0;
		v->provided = 0;
		v->appl = 0;
		spin_unlock_irqrestore(&v->lock, flags);
	}
	return snd_pcm_lib_ioctl(s, cmd, arg);
}

static const struct snd_pcm_ops vf_ops = {
	.open = vf_open, .close = vf_close, .ioctl = vf_ioctl,
	.hw_params = vf_hw_params, .prepare = vf_prepare, .trigger = vf_trigger,
	.sync_stop = vf_sync_stop, .pointer = vf_pointer, .ack = vf_ack,
	.copy = vf_copy, .fill_silence = vf_silence,
};

static int vf_ctl_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *i)
{
	i->type = k->private_value ? SNDRV_CTL_ELEM_TYPE_BOOLEAN : SNDRV_CTL_ELEM_TYPE_INTEGER;
	i->count = 1;
	i->value.integer.min = 0;
	i->value.integer.max = k->private_value ? 1 : 100;
	return 0;
}
static int vf_ctl_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *val)
{
	struct vf320 *v = snd_kcontrol_chip(k);
	val->value.integer.value[0] = k->private_value ? READ_ONCE(v->enabled) : READ_ONCE(v->volume);
	return 0;
}
static int vf_ctl_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *val)
{
	struct vf320 *v = snd_kcontrol_chip(k);
	long n = val->value.integer.value[0];
	unsigned long flags;
	int changed;
	if (n < 0 || n > (k->private_value ? 1 : 100))
		return -EINVAL;
	spin_lock_irqsave(&v->lock, flags);
	if (k->private_value) {
		changed = v->enabled != n;
		WRITE_ONCE(v->enabled, !!n);
		if (v->running)
			vf_audio_gain(&v->hw, n);
	} else {
		changed = v->volume != n;
		WRITE_ONCE(v->volume, n);
	}
	spin_unlock_irqrestore(&v->lock, flags);
	return changed;
}
static const struct snd_kcontrol_new vf_controls[] = {
	{ .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = "PCM Playback Volume",
	  .info = vf_ctl_info, .get = vf_ctl_get, .put = vf_ctl_put },
	{ .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = "PCM Playback Switch",
	  .info = vf_ctl_info, .get = vf_ctl_get, .put = vf_ctl_put, .private_value = 1 },
};

static void vf_proc_read(struct snd_info_entry *entry, struct snd_info_buffer *b)
{
	struct vf320 *v = entry->private_data;
	unsigned long flags;
	u64 produced, published, consumed;
	u32 ctl = 0, gain = 0, frames;
	u16 wr = 0, rd = 0;
	struct vf_xrun_stats x;
	bool opened, running;
	spin_lock_irqsave(&v->lock, flags);
	opened = v->opened;
	running = v->running;
	produced = v->produced;
	published = v->published;
	consumed = v->consumed;
	x = v->xruns;
	frames = v->ring_frames;
	if (opened) {
		ctl = vf_read(v, VF_AUDIO_SND + 4);
		gain = vf_read(v, VF_AUDIO_SND + 0x90);
		wr = readw(vf_addr(v, VF_AUDIO_SND + 0x38));
		rd = readw(vf_addr(v, VF_AUDIO_SND + 0x3a));
	}
	spin_unlock_irqrestore(&v->lock, flags);
	snd_iprintf(b, "mode=48000/S16_LE/2 buffer=%u period=256 frames peak<=%u\n",
		frames * 4, READ_ONCE(peak));
	snd_iprintf(b, "opened=%u running=%u produced=%llu published=%llu consumed=%llu\n",
		opened, running, produced, published, consumed);
	snd_iprintf(b, "xruns=%u last_xrun=%s rd_frame=%u queued=%u last_gap_us=%llu max_tick_us=%llu\n",
		x.total, xrun_name[x.last], x.last_pos, x.last_queued,
		div_u64(x.last_gap_ns, 1000), div_u64(x.max_tick_gap_ns, 1000));
	for (unsigned int i = 1; i < ARRAY_SIZE(xrun_name); i++)
		snd_iprintf(b, "%s=%u%c", xrun_name[i], x.counts[i], i + 1 == ARRAY_SIZE(xrun_name) ? '\n' : ' ');
	if (opened)
		snd_iprintf(b, "dma=%pad wr16=%u rd16=%u ctl=%08x gain=%08x\n",
			&v->dma_addr, wr, rd, ctl, gain);
	if (v->capture_registered) {
		struct vf_spin *s = &v->spin;

		mutex_lock(&s->mutex);
		snd_iprintf(b, "spin_generation=%u active=%u rc=%d before=%u armed=%u cursor=%u changes=%u capture_bytes=%llu\n",
			s->generation, s->active, s->result, s->before_trigger,
			s->after_trigger, s->final, s->changes, s->consumed);
		snd_iprintf(b, "spin_last_rd=%u wr=%u ctl=%08x irq0=%08x irq1=%08x\n",
			s->stopped_reader, s->stopped_writer, s->stopped_control,
			s->stopped_irq0, s->stopped_irq1);
		mutex_unlock(&s->mutex);
	}
}

static ssize_t hdmi_capture_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct vf320 *v = dev_get_drvdata(dev);
	struct vf_spin *s = &v->spin;
	ssize_t n;

	mutex_lock(&s->mutex);
	n = sysfs_emit(buf, "rc=%d bytes=%u peak_l=%u peak_r=%u changes=%u first=%u final=%u ctl=%08x irq0=%08x irq1=%08x\n",
		s->result, s->bytes, s->peak[0], s->peak[1], s->changes, s->initial, s->final,
		s->control, s->irq0, s->irq1);
	mutex_unlock(&s->mutex);
	return n;
}

static ssize_t hdmi_capture_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct vf320 *v = dev_get_drvdata(dev);
	int rc;

	if (!sysfs_streq(buf, "capture"))
		return -EINVAL;
	if (!mutex_trylock(&v->spin.mutex))
		return -EBUSY;
	/* vf_open holds this mutex while setting opened. vf_prepare can
	 * reset the whole block only during an open playback session. */
	if (v->capture_open || READ_ONCE(v->opened)) {
		mutex_unlock(&v->spin.mutex);
		return -EBUSY;
	}
	rc = clk_bulk_prepare_enable(v->nclocks, v->clocks);
	if (!rc) {
		memset(v->spin.ring, 0, VF_SPIN_BYTES);
		rc = vf_spin_capture(&v->spin, v->region[0].io,
			readl(vf_addr(v, VF_AUDIO_SYS + 0x154)));
		clk_bulk_disable_unprepare(v->nclocks, v->clocks);
	}
	v->spin.result = rc;
	mutex_unlock(&v->spin.mutex);
	return rc ? rc : count;
}
static DEVICE_ATTR_RW(hdmi_capture);

static ssize_t hdmi_samples_read(struct file *file, struct kobject *kobj,
				 const struct bin_attribute *attr, char *buf, loff_t off, size_t size)
{
	struct vf320 *v = dev_get_drvdata(kobj_to_dev(kobj));
	size_t n = 0;

	mutex_lock(&v->spin.mutex);
	if (off >= 0 && off < v->spin.bytes) {
		size_t at = (v->spin.initial * 16u + (size_t)off) & (VF_SPIN_BYTES - 1);
		size_t head;

		n = min_t(size_t, size, v->spin.bytes - off);
		head = min_t(size_t, n, VF_SPIN_BYTES - at);
		memcpy(buf, v->spin.ring + at, head);
		memcpy(buf + head, v->spin.ring, n - head);
	}
	mutex_unlock(&v->spin.mutex);
	return n;
}
static const BIN_ATTR_RO(hdmi_samples, VF_SPIN_BYTES);

static struct attribute *vf_spin_attrs[] = { &dev_attr_hdmi_capture.attr, NULL };
static const struct bin_attribute *const vf_spin_bins[] = { &bin_attr_hdmi_samples, NULL };
static const struct attribute_group vf_spin_group = {
	.attrs = vf_spin_attrs,
	.bin_attrs = vf_spin_bins,
};

/* O_NONBLOCK is mandatory so a cable unplug can never block the viewer.
 * Allocate fds through ALSA's card file list for unbind/disconnect semantics. */
static int vf_capture_open(struct inode *inode, struct file *file)
{
	struct vf320 *v = container_of(file->private_data, struct vf320, capture_device);
	unsigned long flags;
	int rc;

	if ((file->f_flags & O_ACCMODE) != O_RDONLY || !(file->f_flags & O_NONBLOCK))
		return -EINVAL;
	mutex_lock(&v->spin.mutex);
	if (!v->opened || !v->prepared || v->capture_open) {
		rc = -EBUSY;
		goto out;
	}
	rc = snd_card_file_add(v->card, file);
	if (rc)
		goto out;
	memset(v->spin.ring, 0, VF_SPIN_BYTES);
	spin_lock_irqsave(&v->lock, flags);
	rc = vf_spin_begin(&v->spin, v->region[0].io, readl(vf_addr(v, VF_AUDIO_SYS + 0x154)));
	spin_unlock_irqrestore(&v->lock, flags);
	if (rc) {
		snd_card_file_remove(v->card, file);
		goto out;
	}
	v->capture_open = true;
	file->private_data = v;
	nonseekable_open(inode, file);
out:
	mutex_unlock(&v->spin.mutex);
	return rc;
}

static ssize_t vf_capture_read(struct file *file, char __user *dst, size_t count, loff_t *offset)
{
	struct vf320 *v = file->private_data;
	void *buf;
	int rc;

	if (!count)
		return 0;
	if (count % 16)
		return -EINVAL;
	count = min_t(size_t, count, 4096);
	buf = kmalloc(count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&v->spin.mutex);
	if (!v->opened || !v->prepared || !v->spin.active) {
		rc = -EPIPE;
	} else {
		rc = vf_spin_read(&v->spin, buf, count);
		if (rc < 0 && rc != -EAGAIN) {
			v->spin.result = rc;
			vf_end_capture(v);
		}
	}
	mutex_unlock(&v->spin.mutex);
	if (rc > 0 && copy_to_user(dst, buf, rc))
		rc = -EFAULT;
	kfree(buf);
	return rc;
}

static int vf_capture_release(struct inode *inode, struct file *file)
{
	struct vf320 *v = file->private_data;

	mutex_lock(&v->spin.mutex);
	vf_end_capture(v);
	v->capture_open = false;
	mutex_unlock(&v->spin.mutex);
	snd_card_file_remove(v->card, file);
	return 0;
}

static const struct file_operations vf_capture_ops = {
	.owner = THIS_MODULE, .open = vf_capture_open, .read = vf_capture_read,
	.release = vf_capture_release,
};

static int vf_register_capture(struct device *dev, struct vf320 *v)
{
	void *group;
	int rc;

	group = devres_open_group(dev, NULL, GFP_KERNEL);
	if (!group)
		return -ENOMEM;
	rc = vf_spin_init(dev, &v->spin);
	if (rc)
		goto fail;
	if (spindiag) {
		rc = device_add_group(dev, &vf_spin_group);
		if (rc)
			goto fail;
	}
	v->capture_device = (struct miscdevice){
		.minor = MISC_DYNAMIC_MINOR, .name = "vf320-hdmi-pcm", .mode = 0600,
		.parent = dev, .fops = &vf_capture_ops
	};
	rc = misc_register(&v->capture_device);
	if (rc) {
		if (spindiag)
			device_remove_group(dev, &vf_spin_group);
		goto fail;
	}
	v->capture_registered = true;
	devres_remove_group(dev, group);
	return 0;
fail:
	devres_release_group(dev, group);
	return rc;
}

static int vf_probe(struct platform_device *pdev)
{
	struct vf320 *v;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct snd_info_entry *entry;
	unsigned int i;
	int ret;
	ret = snd_devm_card_new(&pdev->dev, -1, "VF320", THIS_MODULE, sizeof(*v), &card);
	if (ret)
		return ret;
	v = card->private_data;
	v->card = card;
	v->region[0] = (struct vf_region){"audio", VF_AUDIO_SND, 0x200};
	v->region[1] = (struct vf_region){"source", VF_AUDIO_SYS + 0x6c, 4};
	v->region[2] = (struct vf_region){"reset", VF_AUDIO_SYS + 0x80, 4};
	v->region[3] = (struct vf_region){"divider", VF_AUDIO_SYS + 0x148, 0x10};
	v->region[4] = (struct vf_region){"pll", VF_AUDIO_SYS + 0x470, 0xc};
	v->region[5] = (struct vf_region){"pad", VF_AUDIO_SYS + 0x505, 1};
	for (i = 0; i < ARRAY_SIZE(v->region); i++) {
		struct resource *r = platform_get_resource_byname(pdev, IORESOURCE_MEM, v->region[i].name);
		if (!r || r->start != v->region[i].base || resource_size(r) != v->region[i].bytes)
			return -EINVAL;
		v->region[i].io = devm_ioremap_resource(&pdev->dev, r);
		if (IS_ERR(v->region[i].io))
			return PTR_ERR(v->region[i].io);
	}
	v->nclocks = devm_clk_bulk_get_all(&pdev->dev, &v->clocks);
	if (v->nclocks != 14)
		return dev_err_probe(&pdev->dev, v->nclocks < 0 ? v->nclocks : -EINVAL,
			"need all 14 SDK audio gates\n");
	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(29));
	if (ret)
		return ret;
	v->ring_frames = VF_AUDIO_FRAMES;
	v->capacity = VF_HDMI_AUDIO_FRAMES;
	v->dma = dmam_alloc_coherent(&pdev->dev, v->capacity * 4u, &v->dma_addr, GFP_KERNEL);
	if (!v->dma) {
		v->capacity = VF_AUDIO_FRAMES;
		v->dma = dmam_alloc_coherent(&pdev->dev, v->capacity * 4u, &v->dma_addr, GFP_KERNEL);
	}
	if (!v->dma)
		return -ENOMEM;
	if (!v->dma_addr || v->dma_addr > 0x20000000u - v->capacity * 4u || (v->dma_addr & 31))
		return -ERANGE;
	mutex_init(&v->spin.mutex);
	spin_lock_init(&v->lock);
	hrtimer_setup(&v->timer, vf_tick, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	v->hw = (struct vf_audio_io){v, vf_read, vf_write, vf_half, vf_byte};
	v->volume = 100; /* still silent: Playback Switch defaults off */
	ret = snd_pcm_new(card, "D3100 I2SO to SPO", 0, 1, 0, &pcm);
	if (ret)
		return ret;
	pcm->private_data = v;
	strscpy(pcm->name, "VF320 bounded S16 playback");
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &vf_ops);
	for (i = 0; i < ARRAY_SIZE(vf_controls); i++) {
		ret = snd_ctl_add(card, snd_ctl_new1(&vf_controls[i], v));
		if (ret)
			return ret;
	}
	strscpy(card->driver, "snd-vf320");
	strscpy(card->shortname, "VF320 D3100");
	strscpy(card->longname, "VF320 D3100 I2SO/SPO 48k bounded bring-up");
	ret = snd_card_proc_new(card, "vf320", &entry);
	if (ret)
		return ret;
	snd_info_set_text_ops(entry, v, vf_proc_read);
	platform_set_drvdata(pdev, v);
	ret = snd_card_register(card);
	if (ret || (!spindiag && !hdmipcm))
		return ret;
	ret = vf_register_capture(&pdev->dev, v);
	if (ret && !spindiag) {
		dev_warn(&pdev->dev, "HDMI capture unavailable (%d), playback available\n", ret);
		return 0;
	}
	return ret;
}

static void vf_remove(struct platform_device *pdev)
{
	struct vf320 *v = platform_get_drvdata(pdev);
	if (v->capture_registered) {
		if (spindiag)
			device_remove_group(&pdev->dev, &vf_spin_group);
		misc_deregister(&v->capture_device);
	}
	/* Wait for users before devres unmaps registers/releases DMA. */
	snd_card_disconnect_sync(v->card);
	hrtimer_cancel(&v->timer);
	/* A stuck DMA disable can keep the capture engine marked active after
	 * its owner closes. With all PCM users gone, retry after the documented
	 * audio reset, then let the devres action free only a quiescent ring. */
	if (v->spin.active && !clk_bulk_prepare_enable(v->nclocks, v->clocks)) {
		vf_reset_audio(v);
		vf_end_capture(v);
		clk_bulk_disable_unprepare(v->nclocks, v->clocks);
	}
	snd_card_free(v->card);
}
static void vf_shutdown(struct platform_device *pdev)
{
	struct vf320 *v = platform_get_drvdata(pdev);
	unsigned long flags;
	mutex_lock(&v->spin.mutex);
	vf_end_capture(v);
	v->prepared = false;
	spin_lock_irqsave(&v->lock, flags);
	if (v->opened)
		vf_stop_locked(v);
	spin_unlock_irqrestore(&v->lock, flags);
	hrtimer_cancel(&v->timer);
	mutex_unlock(&v->spin.mutex);
}
static const struct of_device_id vf_match[] = {
	{ .compatible = "hichip,d3100-vf320-audio" }, {}
};
MODULE_DEVICE_TABLE(of, vf_match);
static struct platform_driver vf_driver = {
	.probe = vf_probe, .remove = vf_remove, .shutdown = vf_shutdown,
	.driver = { .name = "snd-vf320", .of_match_table = vf_match },
};
module_platform_driver(vf_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("VF320 D3100 bounded I2SO/SPO playback bring-up");
