#include "vfhdmi_avi.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static void checksum(unsigned char packet[17])
{
    unsigned sum = 0; packet[3] = 0;
    for (unsigned i = 0; i < 17; ++i) sum += packet[i];
    packet[3] = (unsigned char)(0U-sum);
}
static void packet_fields_and_failures(void)
{
    unsigned char packet[18] = {0x82,2,13};
    packet[4] = 0x20|0x10|0xc|2;
    packet[5] = 0x80|0x20|8;
    packet[6] = 0x80|0x20|0x08|2;
    packet[7] = 16;
    packet[8] = 0x40|0x20|3;
    packet[9] = 0x34; packet[10] = 0x12; packet[11] = 0x78; packet[12] = 0x56;
    packet[13] = 0xbc; packet[14] = 0x9a; packet[15] = 0xf0; packet[16] = 0xde;
    checksum(packet);
    struct vf_hdmi_avi avi;
    assert(!vf_hdmi_avi_parse(packet,17,&avi));
    assert(avi.origin == VF_HDMI_AVI_WIRE_CHECKED && avi.encoding == VF_HDMI_YUV422);
    assert(avi.colorimetry == 2 && avi.extended_colorimetry == 2 && avi.rgb_quantization == 2 && avi.ycc_quantization == 1);
    assert(avi.vic == 16 && avi.pixel_repetition == 3 && avi.scan == 2 && avi.picture_aspect == 2);
    assert(avi.active_aspect_present && avi.active_aspect == 8 && avi.it_content && avi.content_type == 2 && avi.nonuniform_scaling == 2);
    assert(avi.horizontal_bars && avi.vertical_bars && avi.top_bar == 0x1234 && avi.bottom_bar == 0x5678);
    assert(avi.left_bar == 0x9abc && avi.right_bar == 0xdef0);
    const struct vf_hdmi_avi before = avi;
    for (unsigned size = 0; size < 17; ++size) assert(vf_hdmi_avi_parse(packet,size,&avi) == -EMSGSIZE);
    assert(vf_hdmi_avi_parse(packet,18,&avi) == -EMSGSIZE);
    assert(!memcmp(&avi,&before,sizeof(avi)));
    for (unsigned byte = 0; byte < 17; ++byte) {
        packet[byte] ^= 1;
        assert(vf_hdmi_avi_parse(packet,17,&avi) < 0);
        packet[byte] ^= 1;
        assert(!memcmp(&avi,&before,sizeof(avi)));
    }
    packet[4] |= 0x80; checksum(packet);
    assert(vf_hdmi_avi_parse(packet,17,&avi) == -ENOTSUP);
    packet[4] &= ~0x80; packet[7] |= 0x80; checksum(packet);
    assert(vf_hdmi_avi_parse(packet,17,&avi) == -ENOTSUP);
    packet[7] &= ~0x80; packet[4] &= ~(0x10|0xc); checksum(packet);
    assert(!vf_hdmi_avi_parse(packet,17,&avi));
    assert(!avi.active_aspect_present && !avi.active_aspect && !avi.top_bar && !avi.bottom_bar && !avi.left_bar && !avi.right_bar);
    assert(vf_hdmi_avi_parse(NULL,17,&avi) == -EINVAL);
    assert(vf_hdmi_avi_parse(packet,17,NULL) == -EINVAL);
}
static void policy_preserves_unknowns(void)
{
    unsigned char packet[17] = {0x82,2,13};
    struct vf_hdmi_avi avi;
    struct vf_hdmi_avi_defaults defaults = {.dynamic_range = VF_HDMI_DYNAMIC_SDR};
    struct vf_hdmi_sdr_color color;
    for (unsigned encoding = 0; encoding < 3; ++encoding)
        for (unsigned matrix = 1; matrix <= 2; ++matrix)
            for (unsigned range = 1; range <= 2; ++range) {
                packet[4] = encoding << 5; packet[5] = matrix << 6; packet[6] = range << 2;
                packet[8] = (range-1) << 6; checksum(packet);
                assert(!vf_hdmi_avi_parse(packet,17,&avi));
                assert(!vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color));
                assert(color.encoding == (enum vf_hdmi_pixel_encoding)encoding && color.matrix == (enum vf_hdmi_matrix)matrix);
                assert(color.range == (enum vf_hdmi_range)range && !color.matrix_defaulted && !color.range_defaulted);
            }
    packet[4] = packet[5] = packet[6] = packet[8] = 0; checksum(packet);
    assert(!vf_hdmi_avi_parse(packet,17,&avi));
    memset(&color,0x55,sizeof(color)); const struct vf_hdmi_sdr_color before = color;
    assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -EAGAIN);
    defaults.matrix = VF_HDMI_MATRIX_709;
    assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -EAGAIN);
    defaults.rgb_range = VF_HDMI_RANGE_FULL;
    defaults.dynamic_range = VF_HDMI_DYNAMIC_UNKNOWN;
    assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -EAGAIN);
    defaults.dynamic_range = VF_HDMI_DYNAMIC_HDR;
    assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -ENOTSUP);
    assert(!memcmp(&color,&before,sizeof(color)));
    defaults.dynamic_range = VF_HDMI_DYNAMIC_SDR;
    assert(!vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color));
    assert(color.matrix == VF_HDMI_MATRIX_709 && color.range == VF_HDMI_RANGE_FULL && color.matrix_defaulted && color.range_defaulted);
    const struct vf_hdmi_avi good = avi;
    for (unsigned fault = 0; fault < 7; ++fault) {
        avi = good;
        switch (fault) {
        case 0: avi.encoding = VF_HDMI_YUV420; break;
        case 1: avi.colorimetry = 3; break;
        case 2: avi.pixel_repetition = 1; break;
        case 3: avi.rgb_quantization = 3; break;
        case 4: avi.encoding = VF_HDMI_YUV422; avi.ycc_quantization = 2; break;
        case 5: avi.encoding = VF_HDMI_YUV444; avi.ycc_quantization = 3; break;
        case 6: avi.scan = 3; break;
        }
        const struct vf_hdmi_sdr_color retained = color;
        assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -ENOTSUP);
        assert(!memcmp(&color,&retained,sizeof(color)));
    }
    avi = good; avi.encoding = (enum vf_hdmi_pixel_encoding)99;
    assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -EINVAL);
    defaults.matrix = (enum vf_hdmi_matrix)99;
    assert(vf_hdmi_avi_resolve_sdr(&good,&defaults,&color) == -EINVAL);
}
static void register_observations_are_partial(void)
{
    struct vf_hdmi_avi avi = {.vic = 77};
    assert(vf_hdmi_avi_observe(0,0,0,&avi) == -ENODATA && avi.vic == 77);
    const struct vf_hdmi_avi_defaults defaults = {VF_HDMI_MATRIX_709,VF_HDMI_RANGE_FULL,VF_HDMI_DYNAMIC_SDR};
    struct vf_hdmi_sdr_color color;
    for (unsigned encoding = 0; encoding < 4; ++encoding) for (unsigned matrix = 0; matrix < 4; ++matrix)
        for (unsigned rgb_range = 0; rgb_range < 4; ++rgb_range) for (unsigned ycc_range = 0; ycc_range < 4; ++ycc_range) {
            uint32_t first = ycc_range << 30;
            uint32_t second = (encoding<<5)|(matrix<<14)|(rgb_range<<18)|(16U<<24)|(5U<<20);
            assert(!vf_hdmi_avi_observe(1U<<18,first,second,&avi));
            assert(avi.origin == VF_HDMI_AVI_REGISTERS_PARTIAL && avi.encoding == (enum vf_hdmi_pixel_encoding)encoding);
            assert(avi.colorimetry == matrix && avi.rgb_quantization == rgb_range && avi.ycc_quantization == ycc_range);
            assert(avi.vic == 16 && avi.extended_colorimetry == 5 && !avi.pixel_repetition && !avi.active_aspect_present);
            assert(vf_hdmi_avi_resolve_sdr(&avi,&defaults,&color) == -EAGAIN);
        }
}
int main(void)
{
    packet_fields_and_failures(); policy_preserves_unknowns(); register_observations_are_partial();
    puts("AVI: exact/checksummed packet fields, partial register observations and explicit SDR/default policy passed");
    return 0;
}
