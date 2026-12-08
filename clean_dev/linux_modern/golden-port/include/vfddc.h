#ifndef VFDDC_H
#define VFDDC_H

/* Portable HC16xx HDMI DDC service core. The caller serializes all calls.
 * Register callbacks must be nonblocking. No function opens a device. */
#define VF_EDID_BLOCK_SIZE 128u
#define VF_EDID_MAX_SIZE 256u
#define VF_DDC_FIFO_BUDGET 64u

enum vf_ddc_register {
    VF_DDC_HCR = 0x00, VF_DDC_HSR = 0x01,
    VF_DDC_IER = 0x02, VF_DDC_ISR = 0x03, VF_DDC_SAR = 0x04,
    VF_DDC_HPCC = 0x06, VF_DDC_LPCC = 0x07, VF_DDC_FCR = 0x0c,
    VF_DDC_CONTROL = 0x0d, VF_DDC_SEGMENT_ADDR = 0x0e,
    VF_DDC_SEGMENT = 0x0f, VF_DDC_DATA = 0x10, VF_DDC_ADDRESS = 0x11,
    VF_DDC_IER1 = 0x20, VF_DDC_ISR1 = 0x21, VF_DDC_TRIGGER = 0x22
};

struct vf_edid_info {
    unsigned int blocks, version, revision, cta_extensions;
    unsigned int audio_descriptors, video_descriptors, hdmi_vendor_block;
    unsigned int preferred_width, preferred_height, preferred_clock_khz;
    unsigned int preferred_interlaced;
};

struct vf_ddc_ops {
    unsigned char (*read)(void *context, unsigned int reg);
    void (*write)(void *context, unsigned int reg, unsigned char value);
};

struct vf_ddc {
    struct vf_ddc_ops ops;
    void *context;
    unsigned char edid[VF_EDID_MAX_SIZE];
    unsigned int edid_size;
    unsigned char offset, segment;
    int enabled, last_error;
    unsigned long long interrupts, queued_bytes, stops, faults;
};

/* Validates EDID 1.3/1.4 header, every checksum, exact extension count and CTA
 * data-block bounds. Unknown extension payloads are not semantically validated.
 * info is unchanged on error. No timing is declared supported by this check. */
int vf_edid_validate(const unsigned char *edid, unsigned int size,
                     struct vf_edid_info *info);
int vf_ddc_init(struct vf_ddc *ddc, const struct vf_ddc_ops *ops, void *context);
/* Replacement is permitted only while disabled; HPD policy belongs to the
 * receiver owner. The old valid image is retained if validation fails. */
int vf_ddc_set_edid(struct vf_ddc *ddc, const unsigned char *edid, unsigned int size);
int vf_ddc_enable(struct vf_ddc *ddc);
int vf_ddc_disable(struct vf_ddc *ddc);
/* Returns 0 for no owned interrupt, 1 for handled, -errno for a fault which
 * disables the service. RX drain, flush and TX fill each have a finite budget.
 * queued_bytes counts FIFO writes, never bytes acknowledged by a source. */
int vf_ddc_irq(struct vf_ddc *ddc);
#endif
