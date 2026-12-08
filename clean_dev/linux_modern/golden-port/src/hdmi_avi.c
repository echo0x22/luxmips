#include "vfhdmi_avi.h"
#include <errno.h>

static struct vf_hdmi_avi fields(unsigned b1, unsigned b2, unsigned b3, unsigned b4)
{
    struct vf_hdmi_avi avi = {
        .encoding = (enum vf_hdmi_pixel_encoding)((b1 >> 5) & 3),
        .scan = b1 & 3, .active_aspect_present = !!(b1 & 0x10),
        .picture_aspect = (b2 >> 4) & 3, .colorimetry = (b2 >> 6) & 3,
        .it_content = b3 >> 7, .extended_colorimetry = (b3 >> 4) & 7,
        .rgb_quantization = (b3 >> 2) & 3, .nonuniform_scaling = b3 & 3,
        .vic = b4 & 0x7f
    };
    if (avi.active_aspect_present) avi.active_aspect = b2 & 15;
    return avi;
}

int vf_hdmi_avi_parse(const void *packet, size_t bytes, struct vf_hdmi_avi *result)
{
    if (!packet || !result) return -EINVAL;
    if (bytes != 17) return -EMSGSIZE;
    const unsigned char *p = packet;
    if (p[0] != 0x82 || p[2] != 13) return -EPROTO;
    if (p[1] != 2) return -ENOTSUP;
    unsigned checksum = 0;
    for (unsigned i = 0; i < 17; ++i) checksum += p[i];
    if (checksum & 255U) return -EBADMSG;
    if ((p[4] | p[7]) & 0x80) return -ENOTSUP;
    struct vf_hdmi_avi avi = fields(p[4],p[5],p[6],p[7]);
    avi.origin = VF_HDMI_AVI_WIRE_CHECKED;
    avi.ycc_quantization = p[8] >> 6;
    avi.content_type = (p[8] >> 4) & 3;
    avi.pixel_repetition = p[8] & 15;
    avi.horizontal_bars = !!(p[4] & 8);
    avi.vertical_bars = !!(p[4] & 4);
    if (avi.horizontal_bars) {
        avi.top_bar = p[9] | ((unsigned)p[10] << 8);
        avi.bottom_bar = p[11] | ((unsigned)p[12] << 8);
    }
    if (avi.vertical_bars) {
        avi.left_bar = p[13] | ((unsigned)p[14] << 8);
        avi.right_bar = p[15] | ((unsigned)p[16] << 8);
    }
    *result = avi;
    return 0;
}

int vf_hdmi_avi_observe(uint32_t status, uint32_t first, uint32_t second, struct vf_hdmi_avi *result)
{
    if (!result) return -EINVAL;
    if (!(status & (1U << 18))) return -ENODATA;
    struct vf_hdmi_avi avi = fields(second & 255,(second >> 8) & 255,(second >> 16) & 255,second >> 24);
    avi.origin = VF_HDMI_AVI_REGISTERS_PARTIAL;
    avi.ycc_quantization = first >> 30;
    *result = avi;
    return 0;
}

static int validate(const struct vf_hdmi_avi *a, const struct vf_hdmi_avi_defaults *d)
{
    return !a || !d || (unsigned)a->origin > VF_HDMI_AVI_REGISTERS_PARTIAL ||
        (unsigned)a->encoding > VF_HDMI_YUV420 || a->colorimetry > 3 || a->extended_colorimetry > 7 ||
        a->rgb_quantization > 3 || a->ycc_quantization > 3 || a->vic > 127 || a->pixel_repetition > 15 ||
        a->scan > 3 || a->picture_aspect > 3 || a->active_aspect_present > 1 || a->active_aspect > 15 ||
        a->it_content > 1 || a->content_type > 3 || a->nonuniform_scaling > 3 ||
        a->horizontal_bars > 1 || a->vertical_bars > 1 || a->top_bar > 65535 || a->bottom_bar > 65535 ||
        a->left_bar > 65535 || a->right_bar > 65535 || (unsigned)d->matrix > VF_HDMI_MATRIX_709 ||
        (unsigned)d->rgb_range > VF_HDMI_RANGE_FULL || (unsigned)d->dynamic_range > VF_HDMI_DYNAMIC_HDR ? -EINVAL : 0;
}

int vf_hdmi_avi_resolve_sdr(const struct vf_hdmi_avi *avi, const struct vf_hdmi_avi_defaults *defaults,
                            struct vf_hdmi_sdr_color *color)
{
    if (!color || validate(avi,defaults)) return -EINVAL;
    if (avi->origin != VF_HDMI_AVI_WIRE_CHECKED || defaults->dynamic_range == VF_HDMI_DYNAMIC_UNKNOWN) return -EAGAIN;
    if (defaults->dynamic_range != VF_HDMI_DYNAMIC_SDR || avi->encoding == VF_HDMI_YUV420 ||
        avi->colorimetry == 3 || avi->pixel_repetition || avi->scan == 3) return -ENOTSUP;
    struct vf_hdmi_sdr_color next = {.encoding = avi->encoding};
    next.matrix = avi->colorimetry ? (enum vf_hdmi_matrix)avi->colorimetry : defaults->matrix;
    next.matrix_defaulted = avi->colorimetry == 0;
    if (next.matrix == VF_HDMI_MATRIX_UNKNOWN) return -EAGAIN;
    if (avi->encoding == VF_HDMI_RGB) {
        if (avi->rgb_quantization == 3) return -ENOTSUP;
        next.range = avi->rgb_quantization ? (enum vf_hdmi_range)avi->rgb_quantization : defaults->rgb_range;
        next.range_defaulted = avi->rgb_quantization == 0;
        if (next.range == VF_HDMI_RANGE_UNKNOWN) return -EAGAIN;
    } else {
        if (avi->ycc_quantization > 1) return -ENOTSUP;
        next.range = avi->ycc_quantization ? VF_HDMI_RANGE_FULL : VF_HDMI_RANGE_LIMITED;
    }
    *color = next;
    return 0;
}
