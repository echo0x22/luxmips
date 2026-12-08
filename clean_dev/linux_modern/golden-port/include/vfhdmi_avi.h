#ifndef VFHDMI_AVI_H
#define VFHDMI_AVI_H
#include <stddef.h>
#include <stdint.h>

enum vf_hdmi_pixel_encoding { VF_HDMI_RGB, VF_HDMI_YUV422, VF_HDMI_YUV444, VF_HDMI_YUV420 };
enum vf_hdmi_matrix { VF_HDMI_MATRIX_UNKNOWN, VF_HDMI_MATRIX_601, VF_HDMI_MATRIX_709 };
enum vf_hdmi_range { VF_HDMI_RANGE_UNKNOWN, VF_HDMI_RANGE_LIMITED, VF_HDMI_RANGE_FULL };
enum vf_hdmi_dynamic_range { VF_HDMI_DYNAMIC_UNKNOWN, VF_HDMI_DYNAMIC_SDR, VF_HDMI_DYNAMIC_HDR };
enum vf_hdmi_avi_origin { VF_HDMI_AVI_WIRE_CHECKED, VF_HDMI_AVI_REGISTERS_PARTIAL };
struct vf_hdmi_avi {
    enum vf_hdmi_avi_origin origin;
    enum vf_hdmi_pixel_encoding encoding;
    unsigned colorimetry, extended_colorimetry, rgb_quantization, ycc_quantization;
    unsigned vic, pixel_repetition, scan, picture_aspect, active_aspect_present, active_aspect;
    unsigned it_content, content_type, nonuniform_scaling;
    unsigned horizontal_bars, vertical_bars, top_bar, bottom_bar, left_bar, right_bar;
};
struct vf_hdmi_avi_defaults {
    /* Explicit owner facts, never inferred from buffer size or pixel count. */
    enum vf_hdmi_matrix matrix;
    enum vf_hdmi_range rgb_range;
    enum vf_hdmi_dynamic_range dynamic_range;
};
struct vf_hdmi_sdr_color {
    enum vf_hdmi_pixel_encoding encoding;
    enum vf_hdmi_matrix matrix;
    enum vf_hdmi_range range;
    unsigned matrix_defaulted, range_defaulted;
};
/* Complete17-byte AVI type0x82/version2/length13 packet including checksum.
 * Rejects unsupported version/reserved top bits instead of masking them away.
 * No device access; invalid input leaves result unchanged. Parsing alone does
 * not imply a supported mode, SDR transfer, component depth or pixel layout. */
int vf_hdmi_avi_parse(const void *packet, size_t bytes, struct vf_hdmi_avi *result);
/* Exact fields copied by golden from core0f80(bit18),03a0,03a4. Partial origin
 * has no checksum, repetition, bars or content proof and cannot pass resolve.
 * Caller must obtain a coherent snapshot from the current source generation. */
int vf_hdmi_avi_observe(uint32_t core_0f80, uint32_t core_03a0, uint32_t core_03a4,
                        struct vf_hdmi_avi *result);
/* Resolve only this port's current progressive SDR color subset. Explicit601/
 *709 and RGB/YCC full/limited are preserved. Unknown defaults return-EAGAIN;
 * HDR,420,extended gamut and repetition return-ENOTSUP. The caller must obtain
 * SDR independently; an AVI packet does not provide HDR/transfer assurance. */
int vf_hdmi_avi_resolve_sdr(const struct vf_hdmi_avi *avi, const struct vf_hdmi_avi_defaults *defaults,
                            struct vf_hdmi_sdr_color *color);
#endif
