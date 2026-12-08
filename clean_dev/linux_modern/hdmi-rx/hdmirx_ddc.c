// SPDX-License-Identifier: GPL-2.0-or-later
/* Bounded service for the HC16xx HDMI DDC register interface. Register
 * semantics are corroborated by golden init 0x80095814 / ISR 0x80095640.
 * This implementation is shared by host tests and the Linux platform driver. */
#include "vfddc.h"
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <string.h>
#endif

#define SELECT_IRQ 0x10u
#define STOP_IRQ 0x20u
#define OWN_IRQS (SELECT_IRQ | STOP_IRQ)
#define FIFO_IRQ 0x01u
#define FIFO_FULL 0x02u
#define FIFO_FLUSH 0x80u
#define DDC_ENABLE 0x20u
#define SEND_ENABLE 0x40u

int vf_edid_validate(const unsigned char *edid, unsigned int size,
                     struct vf_edid_info *info)
{
    static const unsigned char header[] = {0,255,255,255,255,255,255,0};
    struct vf_edid_info result = {0};
    unsigned int block, at;

    if (!edid || (size != 128 && size != 256)) return -EINVAL;
    if (memcmp(edid, header, sizeof(header))) return -EINVAL;
    if (edid[18] != 1 || edid[19] < 3 || edid[19] > 4) return -EOPNOTSUPP;
    if ((unsigned int)(edid[126] + 1) != size / 128) return -EINVAL;
    for (block = 0; block < size / 128; ++block) {
        unsigned int sum = 0;
        for (at = 0; at < 128; ++at) sum += edid[block * 128 + at];
        if (sum & 255) return -EBADMSG;
    }
    result.blocks = size / 128;
    result.version = edid[18]; result.revision = edid[19];
    result.preferred_clock_khz = ((unsigned int)edid[54] | (unsigned int)edid[55] << 8) * 10;
    if (result.preferred_clock_khz) {
        result.preferred_width = edid[56] | (unsigned int)(edid[58] & 0xf0) << 4;
        result.preferred_height = edid[59] | (unsigned int)(edid[61] & 0xf0) << 4;
        result.preferred_interlaced = !!(edid[71] & 0x80);
    }
    for (block = 1; block < result.blocks; ++block) {
        const unsigned char *extension = edid + block * 128;
        unsigned int end = extension[2];
        if (extension[0] != 2) continue;
        ++result.cta_extensions;
        if (!end) continue;
        if (end < 4 || end > 127) return -EINVAL;
        for (at = 4; at < end;) {
            unsigned int tag = extension[at] >> 5, length = extension[at] & 31;
            const unsigned char *payload = extension + at + 1;
            if (length > end - at - 1) return -EINVAL;
            if (tag == 1) {
                if (!length || length % 3) return -EINVAL;
                result.audio_descriptors += length / 3;
            } else if (tag == 2) result.video_descriptors += length;
            else if (tag == 3) {
                if (length < 3) return -EINVAL;
                if (payload[0] == 3 && payload[1] == 0x0c && payload[2] == 0)
                    result.hdmi_vendor_block = 1;
            } else if (tag == 7 && !length) return -EINVAL;
            at += length + 1;
        }
    }
    if (info) *info = result;
    return 0;
}

static unsigned char rd(struct vf_ddc *ddc, unsigned int reg)
{
    return ddc->ops.read(ddc->context, reg);
}

static void wr(struct vf_ddc *ddc, unsigned int reg, unsigned char value)
{
    ddc->ops.write(ddc->context, reg, value);
}

static int valid(const struct vf_ddc *ddc)
{
    return ddc && ddc->ops.read && ddc->ops.write;
}

static void quiesce(struct vf_ddc *ddc)
{
    wr(ddc, VF_DDC_IER, 0);
    wr(ddc, VF_DDC_IER1, 0);
    wr(ddc, VF_DDC_CONTROL, rd(ddc, VF_DDC_CONTROL) & ~(SEND_ENABLE | DDC_ENABLE));
    wr(ddc, VF_DDC_ISR, OWN_IRQS);
    wr(ddc, VF_DDC_ISR1, FIFO_IRQ);
    ddc->enabled = 0;
}

static int fail(struct vf_ddc *ddc)
{
    quiesce(ddc);
    ddc->last_error = -EIO;
    ++ddc->faults;
    return -EIO;
}

static int flush(struct vf_ddc *ddc)
{
    unsigned int count;
    wr(ddc, VF_DDC_FCR, FIFO_FLUSH);
    for (count = 0; count < VF_DDC_FIFO_BUDGET; ++count)
        if (!(rd(ddc, VF_DDC_FCR) & 0x3f)) return 0;
    return -EIO;
}

int vf_ddc_init(struct vf_ddc *ddc, const struct vf_ddc_ops *ops, void *context)
{
    if (!ddc || !ops || !ops->read || !ops->write) return -EINVAL;
    memset(ddc, 0, sizeof(*ddc));
    ddc->ops = *ops; ddc->context = context;
    return 0;
}

int vf_ddc_set_edid(struct vf_ddc *ddc, const unsigned char *edid, unsigned int size)
{
    int result;
    if (!valid(ddc)) return -EINVAL;
    if (ddc->enabled) return -EBUSY;
    result = vf_edid_validate(edid, size, NULL);
    if (result) return result;
    memmove(ddc->edid, edid, size);
    memset(ddc->edid + size, 255, sizeof(ddc->edid) - size);
    ddc->edid_size = size;
    return 0;
}

int vf_ddc_enable(struct vf_ddc *ddc)
{
    if (!valid(ddc)) return -EINVAL;
    if (ddc->enabled) return 0;
    if (!ddc->edid_size) return -ENODATA;
    quiesce(ddc);
    wr(ddc, VF_DDC_HCR, rd(ddc, VF_DDC_HCR) & ~0x80);
    wr(ddc, VF_DDC_SAR, (rd(ddc, VF_DDC_SAR) & 1) | 0xa0);
    wr(ddc, VF_DDC_SEGMENT_ADDR, 0x60);
    wr(ddc, VF_DDC_CONTROL, rd(ddc, VF_DDC_CONTROL) | DDC_ENABLE);
    wr(ddc, VF_DDC_HPCC, 2); wr(ddc, VF_DDC_LPCC, 2);
    wr(ddc, VF_DDC_TRIGGER, (rd(ddc, VF_DDC_TRIGGER) & 0xc0) | 15);
    if (flush(ddc)) return fail(ddc);
    ddc->offset = 0; ddc->segment = 0; ddc->last_error = 0;
    ddc->enabled = 1;
    wr(ddc, VF_DDC_IER1, FIFO_IRQ);
    wr(ddc, VF_DDC_IER, OWN_IRQS);
    return 0;
}

int vf_ddc_disable(struct vf_ddc *ddc)
{
    if (!valid(ddc)) return -EINVAL;
    quiesce(ddc);
    if (flush(ddc)) return fail(ddc);
    return 0;
}

static int fill(struct vf_ddc *ddc)
{
    unsigned int count;
    for (count = 0; count < VF_DDC_FIFO_BUDGET; ++count) {
        unsigned char value;
        if (rd(ddc, VF_DDC_HSR) & FIFO_FULL) return 0;
        value = !ddc->segment ? ddc->edid[ddc->offset] : 255;
        wr(ddc, VF_DDC_DATA, value);
        ++ddc->offset; /* Defined 8-bit EEPROM offset wrap, never an array overrun. */
        ++ddc->queued_bytes;
    }
    return rd(ddc, VF_DDC_HSR) & FIFO_FULL ? 0 : -EIO;
}

int vf_ddc_irq(struct vf_ddc *ddc)
{
    unsigned int status, fifo, count;
    if (!valid(ddc)) return -EINVAL;
    if (!ddc->enabled) return 0;
    status = rd(ddc, VF_DDC_ISR) & OWN_IRQS;
    fifo = rd(ddc, VF_DDC_ISR1) & FIFO_IRQ;
    if (!status && !fifo) return 0;
    ++ddc->interrupts;
    /* Direct W1C values preserve other pending events. */
    if (status) wr(ddc, VF_DDC_ISR, status);
    if (fifo) wr(ddc, VF_DDC_ISR1, fifo);
    if (status & STOP_IRQ) {
        unsigned int control = rd(ddc, VF_DDC_CONTROL);
        ++ddc->stops;
        if (control & SEND_ENABLE) {
            wr(ddc, VF_DDC_CONTROL, control & ~SEND_ENABLE);
            if (flush(ddc)) return fail(ddc);
            return 1;
        }
        /* Golden ISR 0x800956a4 only flushes after transmitting. The FIFO
         * on an offset-write STOP belongs to RX. In a polled service that
         * STOP and the next read SELECT can already be pending together. */
        if (!(status & SELECT_IRQ)) return 1;
    }
    if (rd(ddc, VF_DDC_ADDRESS) != 0xa1) return 1;
    if (!(rd(ddc, VF_DDC_CONTROL) & SEND_ENABLE)) {
        /* Golden consumes the offset bytes at the first read-address event,
         * not at the write-address event used by the newer SDK implementation. */
        for (count = 0; count < VF_DDC_FIFO_BUDGET; ++count) {
            if (!(rd(ddc, VF_DDC_FCR) & 0x3f)) break;
            ddc->offset = rd(ddc, VF_DDC_DATA);
        }
        if (rd(ddc, VF_DDC_FCR) & 0x3f) return fail(ddc);
        if (flush(ddc)) return fail(ddc);
        ddc->segment = rd(ddc, VF_DDC_SEGMENT);
        if (fill(ddc)) return fail(ddc);
        wr(ddc, VF_DDC_CONTROL, rd(ddc, VF_DDC_CONTROL) | SEND_ENABLE);
    } else if (fill(ddc)) return fail(ddc);
    return 1;
}
