/* SPDX-License-Identifier: GPL-2.0-only */
/* Register-level D3100 audio setup (I2SO DMA -> SPO) and the software volume/limiter.
 * The same source builds into snd-vf320 (kernel/audio_hw.c) and into libvfaudio.a for
 * vf-audio-probe and the host tests. */
#ifndef VF_AUDIO_HW_H
#define VF_AUDIO_HW_H
#ifdef __KERNEL__
#include <linux/types.h>
typedef u32 vf_u32;
typedef s16 vf_s16;
#else
#include <stdint.h>
typedef uint32_t vf_u32;
typedef int16_t vf_s16;
#endif

#define VF_AUDIO_SYS 0x18800000u
#define VF_AUDIO_SND 0x1880a000u
#define VF_AUDIO_FRAMES 1024u
#define VF_HDMI_AUDIO_FRAMES 4096u
#define VF_AUDIO_PERIOD 256u
#define VF_AUDIO_PCM_PEAK 128

/* At 48 kHz each ring traverses in 21.33 or 85.33 ms. Keep the inferred
 * cursor distance unambiguous with the same conservative fraction of each. */
static inline int vf_audio_poll_late(unsigned frames, unsigned long long gap_ns)
{
    return gap_ns >= (frames == VF_HDMI_AUDIO_FRAMES ? 40000000ull : 10000000ull);
}

/* Caller owns the mapped audio resources, clocks and serialization. */
struct vf_audio_io {
    void *context;
    vf_u32 (*read32)(void *, vf_u32);
    void (*write32)(void *, vf_u32, vf_u32);
    void (*write16)(void *, vf_u32, unsigned);
    void (*write8)(void *, vf_u32, unsigned);
};
/* Fixed 48kHz S16_LE stereo FREERUN, 4096-byte coherent ring. Does not start.
 * Hardware reset, clocks, L05 pinmux and companion are caller responsibilities.
 * Invalid DMA addresses cause no register writes. */
int vf_audio_configure(const struct vf_audio_io *, vf_u32 dma_address);
int vf_audio_configure_ring(const struct vf_audio_io *, vf_u32 dma_address, unsigned frames);
void vf_audio_stop(const struct vf_audio_io *);
void vf_audio_start(const struct vf_audio_io *);
void vf_audio_gain(const struct vf_audio_io *, int enabled);
/* Logical software volume, NOT an assertion about the hardware gain law. */
vf_s16 vf_audio_limit(vf_s16 sample, unsigned volume, int enabled);
/* Same curve with an explicit full-scale ceiling instead of the fixed 128. */
#define VF_AUDIO_PEAK_MAX 131072u	/* 4x unity: +12 dB, soft-limited */
vf_s16 vf_audio_scale(vf_s16 sample, unsigned volume, int enabled, unsigned peak);
#endif
