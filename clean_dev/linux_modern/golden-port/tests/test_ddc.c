#include "vfddc.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

struct fake {
    unsigned char registers[0x29], rx[64], tx[256];
    unsigned int rx_size, rx_read, tx_size, capacity, reads, writes;
    int stuck_receive, stuck_flush, never_full;
    unsigned int isr_write, isr1_write;
};

static unsigned char read_register(void *context, unsigned int reg)
{
    struct fake *f = context;
    assert(reg < sizeof(f->registers));
    ++f->reads;
    if (reg == VF_DDC_FCR) {
        if (f->stuck_flush || f->stuck_receive) return 1;
        if (f->rx_read < f->rx_size) return f->rx_size - f->rx_read;
        return f->tx_size;
    }
    if (reg == VF_DDC_DATA) {
        if (f->stuck_receive) return 0x80;
        assert(f->rx_read < f->rx_size);
        return f->rx[f->rx_read++];
    }
    if (reg == VF_DDC_HSR)
        return !f->never_full && f->tx_size >= f->capacity ? 2 : 0;
    return f->registers[reg];
}

static void write_register(void *context, unsigned int reg, unsigned char value)
{
    struct fake *f = context;
    assert(reg < sizeof(f->registers));
    ++f->writes;
    if (reg == VF_DDC_ISR) {
        f->isr_write = value;
        f->registers[reg] &= ~value;
    } else if (reg == VF_DDC_ISR1) {
        f->isr1_write = value;
        f->registers[reg] &= ~value;
    } else if (reg == VF_DDC_FCR && (value & 0x80)) {
        f->rx_read = f->rx_size = f->tx_size = 0;
    } else if (reg == VF_DDC_DATA) {
        assert(f->tx_size < sizeof(f->tx));
        f->tx[f->tx_size++] = value;
    } else f->registers[reg] = value;
}

static void checksum(unsigned char *block)
{
    unsigned int sum = 0;
    for (unsigned int i = 0; i < 127; ++i) sum += block[i];
    block[127] = (unsigned char)-sum;
}

static void fixture(unsigned char *edid, unsigned int blocks)
{
    static const unsigned char header[] = {0,255,255,255,255,255,255,0};
    memset(edid, 0, VF_EDID_MAX_SIZE);
    memcpy(edid, header, sizeof(header));
    edid[18] = 1; edid[19] = 3;
    /* 1280 x 720 at 74.25 MHz, detailed timing fields only. */
    edid[54] = 1; edid[55] = 29;
    edid[56] = 0; edid[58] = 0x50;
    edid[59] = 0xd0; edid[61] = 0x20;
    edid[126] = blocks - 1;
    checksum(edid);
    if (blocks == 2) {
        unsigned char *cta = edid + 128;
        cta[0] = 2; cta[1] = 3; cta[2] = 14;
        cta[4] = 0x23; cta[5] = 9; cta[6] = 7; cta[7] = 7;
        cta[8] = 0x41; cta[9] = 4;
        cta[10] = 0x63; cta[11] = 3; cta[12] = 0x0c;
        checksum(cta);
    }
}

static void setup(struct vf_ddc *ddc, struct fake *f, unsigned int blocks)
{
    const struct vf_ddc_ops ops = {read_register, write_register};
    unsigned char edid[VF_EDID_MAX_SIZE];
    memset(f, 0, sizeof(*f)); f->capacity = 8;
    assert(!vf_ddc_init(ddc, &ops, f));
    fixture(edid, blocks);
    assert(!vf_ddc_set_edid(ddc, edid, blocks * 128));
    assert(!vf_ddc_enable(ddc));
    assert(ddc->enabled);
    assert(f->registers[VF_DDC_SAR] == 0xa0);
    assert(f->registers[VF_DDC_SEGMENT_ADDR] == 0x60);
    assert(f->registers[VF_DDC_IER] == 0x30);
    assert(f->registers[VF_DDC_IER1] == 1);
}

static void begin_read(struct fake *f, unsigned char offset, unsigned char segment)
{
    f->registers[VF_DDC_ADDRESS] = 0xa1;
    f->registers[VF_DDC_SEGMENT] = segment;
    f->registers[VF_DDC_ISR] = 0x10;
    f->rx[0] = offset; f->rx_size = 1; f->rx_read = 0;
}

static void test_validate(void)
{
    unsigned char edid[256];
    struct vf_edid_info info = {0}, old;
    fixture(edid, 2);
    assert(!vf_edid_validate(edid, sizeof(edid), &info));
    assert(info.blocks == 2 && info.version == 1 && info.revision == 3);
    assert(info.preferred_width == 1280 && info.preferred_height == 720);
    assert(info.preferred_clock_khz == 74250 && !info.preferred_interlaced);
    assert(info.cta_extensions == 1 && info.audio_descriptors == 1);
    assert(info.video_descriptors == 1 && info.hdmi_vendor_block == 1);
    old = info;
    edid[140] ^= 1;
    assert(vf_edid_validate(edid, sizeof(edid), &info) == -EBADMSG);
    assert(!memcmp(&old, &info, sizeof(info)));
    fixture(edid, 2); edid[130] = 3; checksum(edid + 128);
    assert(vf_edid_validate(edid, sizeof(edid), &info) == -EINVAL);
    fixture(edid, 2); edid[132] = 0x3f; checksum(edid + 128);
    assert(vf_edid_validate(edid, sizeof(edid), &info) == -EINVAL);
    fixture(edid, 2); edid[132] = 0x22; checksum(edid + 128);
    assert(vf_edid_validate(edid, sizeof(edid), &info) == -EINVAL);
    fixture(edid, 2); edid[126] = 0; checksum(edid);
    assert(vf_edid_validate(edid, sizeof(edid), &info) == -EINVAL);
    assert(vf_edid_validate(edid, 129, &info) == -EINVAL);
    assert(vf_edid_validate(NULL, 128, &info) == -EINVAL);
    fixture(edid, 1); edid[0] = 1; checksum(edid);
    assert(vf_edid_validate(edid, 128, &info) == -EINVAL);
    fixture(edid, 1); edid[19] = 5; checksum(edid);
    assert(vf_edid_validate(edid, 128, &info) == -EOPNOTSUPP);
    fixture(edid, 2); edid[128] = 0x70; checksum(edid + 128);
    assert(!vf_edid_validate(edid, sizeof(edid), &info));
    assert(!info.cta_extensions); /* Unknown extension: checksum only. */
}

static void test_transfer(void)
{
    struct vf_ddc ddc;
    struct fake f;
    setup(&ddc, &f, 2);
    assert(vf_ddc_irq(&ddc) == 0);
    assert(vf_ddc_set_edid(&ddc, ddc.edid, 256) == -EBUSY);
    begin_read(&f, 252, 0);
    /* Unowned status bits must not be accidentally acknowledged by RMW. */
    f.registers[VF_DDC_ISR] |= 1;
    assert(vf_ddc_irq(&ddc) == 1);
    assert(f.isr_write == 0x10 && f.registers[VF_DDC_ISR] == 1);
    for (unsigned int i = 0; i < 8; ++i)
        assert(f.tx[i] == ddc.edid[(252 + i) & 255]);
    assert(ddc.offset == 4 && ddc.queued_bytes == 8);
    assert(f.registers[VF_DDC_CONTROL] & 0x40);
    f.tx_size = 0; f.registers[VF_DDC_ISR1] = 1;
    assert(vf_ddc_irq(&ddc) == 1);
    for (unsigned int i = 0; i < 8; ++i) assert(f.tx[i] == ddc.edid[4 + i]);
    f.registers[VF_DDC_ISR] |= 0x20;
    assert(vf_ddc_irq(&ddc) == 1 && ddc.stops == 1);
    assert(!f.tx_size && !(f.registers[VF_DDC_CONTROL] & 0x40));
    begin_read(&f, 0, 1);
    assert(vf_ddc_irq(&ddc) == 1);
    for (unsigned int i = 0; i < 8; ++i) assert(f.tx[i] == 255);
    assert(!vf_ddc_disable(&ddc));
    assert(!f.registers[VF_DDC_IER] && !f.registers[VF_DDC_IER1]);
    assert(!(f.registers[VF_DDC_CONTROL] & 0x60));
    assert(vf_ddc_irq(&ddc) == 0);
}

static void test_offset_stop(void)
{
    struct vf_ddc ddc;
    struct fake f;
    setup(&ddc, &f, 2);
    begin_read(&f, 54, 0);
    f.registers[VF_DDC_ADDRESS] = 0xa0;
    f.registers[VF_DDC_ISR] = 0x20;
    assert(vf_ddc_irq(&ddc) == 1);
    assert(f.rx_size == 1 && f.rx_read == 0 && !f.tx_size);
    /* Last board trace: address a1, STOP + SELECT, one unread offset, SEND off. */
    f.registers[VF_DDC_ADDRESS] = 0xa1;
    f.registers[VF_DDC_ISR] = 0xf0;
    assert(vf_ddc_irq(&ddc) == 1);
    assert(f.tx_size == f.capacity);
    for (unsigned int i = 0; i < f.capacity; ++i) assert(f.tx[i] == ddc.edid[54 + i]);
    assert(f.registers[VF_DDC_CONTROL] & 0x40);
}

static void test_single_block_and_replacement(void)
{
    struct vf_ddc ddc;
    struct fake f;
    unsigned char old[256], replacement[256];
    setup(&ddc, &f, 1);
    begin_read(&f, 252, 0);
    assert(vf_ddc_irq(&ddc) == 1);
    for (unsigned int i = 0; i < 4; ++i) assert(f.tx[i] == 255);
    for (unsigned int i = 4; i < 8; ++i) assert(f.tx[i] == ddc.edid[i - 4]);
    assert(!vf_ddc_disable(&ddc));
    memcpy(old, ddc.edid, sizeof(old));
    fixture(replacement, 2); replacement[50] = 123;
    assert(vf_ddc_set_edid(&ddc, replacement, 256) == -EBADMSG);
    assert(ddc.edid_size == 128 && !memcmp(old, ddc.edid, sizeof(old)));
    checksum(replacement);
    assert(!vf_ddc_set_edid(&ddc, replacement, 256));
    assert(ddc.edid_size == 256 && ddc.edid[50] == 123);
}

static void test_bounded_faults(void)
{
    struct vf_ddc ddc;
    struct fake f;
    unsigned int before;
    setup(&ddc, &f, 2); begin_read(&f, 0, 0);
    f.stuck_receive = 1; before = f.reads;
    assert(vf_ddc_irq(&ddc) == -EIO);
    assert(f.reads - before < 256 && !ddc.enabled && ddc.faults == 1);
    assert(ddc.last_error == -EIO && !f.registers[VF_DDC_IER]);
    f.stuck_receive = 0;
    assert(!vf_ddc_enable(&ddc) && !ddc.last_error);
    f.stuck_flush = 1; f.registers[VF_DDC_CONTROL] |= 0x40; f.registers[VF_DDC_ISR] = 0x20;
    before = f.reads;
    assert(vf_ddc_irq(&ddc) == -EIO);
    assert(f.reads - before < 256 && !ddc.enabled && ddc.faults == 2);
    setup(&ddc, &f, 2); begin_read(&f, 0, 0);
    f.never_full = 1; before = f.writes;
    assert(vf_ddc_irq(&ddc) == -EIO);
    assert(f.writes - before < 128 && ddc.queued_bytes == VF_DDC_FIFO_BUDGET);
    assert(!ddc.enabled && ddc.last_error == -EIO);
}

int main(void)
{
    struct vf_ddc ddc;
    struct fake f = {0};
    const struct vf_ddc_ops ops = {read_register, write_register};
    assert(vf_ddc_init(&ddc, NULL, &f) == -EINVAL);
    assert(!vf_ddc_init(&ddc, &ops, &f));
    assert(vf_ddc_enable(&ddc) == -ENODATA);
    assert(f.reads == 0 && f.writes == 0);
    test_validate(); test_transfer(); test_offset_stop();
    test_single_block_and_replacement();
    test_bounded_faults();
    puts("EDID/DDC validation, transfers, replacement and bounded fault tests passed");
    return 0;
}
