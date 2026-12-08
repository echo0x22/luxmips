/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed-mode reconstruction of libauddrv.a; provenance in evidence/ and README.
 * Preserve unrelated bits. No blind full-register replay of a live snapshot. */
#include "vfaudio_hw.h"
#ifdef __KERNEL__
#include <linux/errno.h>
#else
#include <errno.h>
#endif

static void update(const struct vf_audio_io *io, vf_u32 address,
                   vf_u32 mask, vf_u32 value)
{
    io->write32(io->context, address,
        (io->read32(io->context, address) & ~mask) | (value & mask));
}
#define U(bank, off, mask, val) update(io, (bank)+(off), (mask), (val))
#define W(bank, off, val) io->write32(io->context, (bank)+(off), (val))
#define H(bank, off, val) io->write16(io->context, (bank)+(off), (val))
#define B(bank, off, val) io->write8(io->context, (bank)+(off), (val))
#define S VF_AUDIO_SND
#define Y VF_AUDIO_SYS

int vf_audio_configure(const struct vf_audio_io *io, vf_u32 dma)
{
    return vf_audio_configure_ring(io, dma, VF_AUDIO_FRAMES);
}

int vf_audio_configure_ring(const struct vf_audio_io *io, vf_u32 dma, unsigned frames)
{
    if ((frames != VF_AUDIO_FRAMES && frames != VF_HDMI_AUDIO_FRAMES) ||
        !io || !io->read32 || !io->write32 || !io->write16 || !io->write8 ||
        !dma || (dma & 31) || dma > 0x20000000u - frames * 4)
        return -EINVAL;

    /* apll_dai_hw_params, 48kHz, non-HC1512 branch. */
    H(Y, 0x47a, 0x0158);
    H(Y, 0x478, 0x0007);
    U(Y, 0x470, 0x000f0000, 0x00010000);
    U(Y, 0x470, 0x00f00000, 0x00200000);
    U(Y, 0x470, 8, 0);
    U(Y, 0x474, 0x00ffffff, 0x00106000);

    /* spo_dai_hw_params: PCM from I2SO DMA, S16 left aligned. */
    U(S, 0x110, 0x00010000, 0);
    H(S, 0x114, 0);
    U(S, 0x160, 2, 0);
    U(S, 0x104, 0x00020000, 0);
    U(S, 0x110, 0x20, 0);
    U(S, 0x110, 0x10, 0x10);
    U(S, 0x110, 0x00100000, 0x00100000);
    U(S, 0x110, 0x0f, 0);
    U(S, 0x160, 0x0f000000, 0x02000000);
    U(S, 0x160, 0xc0000000, 0);
    U(S, 0x118, 0x00010000, 0x00010000);
    B(S, 0x119, 0x30);
    B(Y, 0x14e, 0x30);
    B(Y, 0x14d, 0x30);
    U(S, 0x160, 4, 4);
    W(S, 0x164, io->read32(io->context, S+0x160));
    U(S, 0x104, 0x00010000, 0);
    W(S, 0x168, 0xab0080b8);
    W(S, 0x16c, 0x890180b8);

    /* i2so_platform_hw_params. FREERUN=0, no in-band STC header. */
    U(Y, 0x06c, 0x80, 0);
    U(S, 0x034, 0x00030000, 0x00010000);
    U(S, 0x034, 0x02000000, 0x02000000);
    U(S, 0x034, 0x00300000, 0x00100000);
    U(S, 0x034, 0x08000000, 0x08000000);
    U(S, 0x034, 0x01000000, 0x01000000);
    W(S, 0x030, dma);
    H(S, 0x034, frames / 4);
    H(S, 0x05c, VF_AUDIO_PERIOD);

    /* i2s_dai_hw_params: 294.912MHz /16 MCLK, /192 stereo bitclock. */
    U(S, 0x050, 0x30, 0);
    U(S, 0x050, 0x400, 0);
    U(Y, 0x148, 0xff800000, 0x08000000);
    U(S, 0x050, 0x800, 0);
    U(Y, 0x148, 0x3ff, 0xc0);
    U(Y, 0x154, 0x4000, 0x4000);
    U(S, 0x004, 1, 1);
    U(S, 0x004, 0x100, 0x100);
    U(S, 0x050, 3, 0);
    return 0;
}

void vf_audio_gain(const struct vf_audio_io *io, int enabled)
{
    /* Exact audio_unmute immediate-step setup; target 255 has no calibrated dB value. */
    W(S, 0x090, enabled ? 0x00ff0000 : 0);
    B(S, 0x098, 1);
    B(S, 0x092, enabled ? 255 : 0);
}

void vf_audio_start(const struct vf_audio_io *io)
{
    /* Polling backend: leave the unclaimed audio IRQ disabled. */
    U(S, 0x008, 0x101, 0);
    U(S, 0x00c, 1, 0);
    U(S, 0x004, 2, 2);       /* spo_dai_trigger */
    U(S, 0x004, 0x200, 0x200);
    U(S, 0x050, 0x20000000, 0x20000000);
    U(S, 0x004, 0x00010000, 0x00010000); /* after publishing PCM */
}

void vf_audio_stop(const struct vf_audio_io *io)
{
    U(S, 0x050, 0x20000000, 0);
    U(S, 0x004, 0x00010000, 0);
    U(S, 0x008, 0x101, 0);
    U(S, 0x00c, 1, 0);
    H(S, 0x038, 0);
    U(S, 0x034, 0x10000000, 0);
}

vf_s16 vf_audio_limit(vf_s16 sample, unsigned volume, int enabled)
{
    int gain;
    if (!enabled) return 0;
    if (volume > 100) volume = 100;
    gain = (int)(volume * volume);
    /* Maximum |output| is 128; the int32 bounds are proven by an exhaustive test. */
    return (vf_s16)(((int)sample * gain) / (256 * 10000));
}

/* Soft limiter above the knee: y = knee + d * room / (d + room), d = |x| - knee. Continuous,
 * monotonic, never reaches full scale, so boosted sound gets louder without square-wave
 * clipping. Below the knee the signal is untouched. */
#define VF_AUDIO_KNEE 24576

static int vf_audio_softlimit(int v)
{
    int a = v < 0 ? -v : v, room = 32767 - VF_AUDIO_KNEE;

    if (a > VF_AUDIO_KNEE) {
        int d = a - VF_AUDIO_KNEE;

        a = VF_AUDIO_KNEE + d * room / (d + room);	/* d <= 2^17, room < 2^13: fits int */
    }
    return v < 0 ? -a : a;
}

/* peak is the gain ceiling: 32768 = unity. Up to VF_AUDIO_PEAK_MAX (4x, +12 dB) is allowed, so
 * the output can be louder than the vendor firmware's maximum; above unity the soft limiter
 * keeps the result inside 16 bits. volume 0..100 is the ALSA control, squared. */
vf_s16 vf_audio_scale(vf_s16 sample, unsigned volume, int enabled, unsigned peak)
{
    int v;
    if (!enabled) return 0;
    if (volume > 100) volume = 100;
    if (peak > VF_AUDIO_PEAK_MAX) peak = VF_AUDIO_PEAK_MAX;
    /* |sample * peak| < 2^15 * 2^17 = 2^32: multiply in 64 bits and shift (no 64-bit division:
     * the kernel has no __divdi3 on 32-bit MIPS); then |v| <= 2^17 and v * 10000 < 2^31. */
    v = (int)(((long long)sample * (long long)peak) >> 15);
    v = v * (int)(volume * volume) / 10000;
    return (vf_s16)vf_audio_softlimit(v);
}
