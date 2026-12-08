#ifndef VFVIDEO_H
#define VFVIDEO_H
#include "vfcapture.h"
#include "vfport.h"
#include "vftile.h"

struct vf_video_result {
    unsigned x, y, width, height;
    uint32_t colorspace, transfer_function, source_encoding, source_quantization;
};

/* Progressive8-bit YUYV/NV12/RGB32/BGR32 to opaque nonlinear RGB preview.
 * Uses explicit V4L2 metadata (601/709, full/limited), preserves transfer and
 * primaries, and performs no gamut/gamma correction or HDR/deinterlacing.
 * Aspect-preserving nearest-neighbor fit, black letterbox, existing surface
 * channel/stride/offset/flip handling. No allocation, fd access or lease release.
 * scratch_count is pixels and must cover surface width; memory regions must not
 * overlap. On malformed/unsupported input no destination pixels are changed.
 * Success means bytes copied, not physical scanout or acoustic confirmation. */
int vf_video_present(const struct vf_capture_frame *frame, struct vf_surface *surface,
                      uint32_t *scratch, size_t scratch_count, struct vf_video_result *result);

struct vf_video_tiled422_frame {
    struct vf_tile_plan layout;
    const void *luma, *chroma; /* Full-resolution Y plane; interleaved Cb/Cr plane. */
    size_t luma_bytes, chroma_bytes;
    uint32_t field, colorspace, ycbcr_encoding, quantization, transfer_function;
};
/* Explicit tiled 8-bit 4:2:2 input, even width and progressive only. Both planes
 * share the declared tile layout. Caller must establish that layout from the
 * producer; buffer capacity alone cannot identify it. No invented V4L2 fourcc.
 * Reads directly from tiled planes and uses the same one-row RGB scratch as
 * vf_video_present(). The owning capture/display lease remains with the caller. */
int vf_video_present_tiled422(const struct vf_video_tiled422_frame *frame, struct vf_surface *surface,
                               uint32_t *scratch, size_t scratch_count, struct vf_video_result *result);
#endif
