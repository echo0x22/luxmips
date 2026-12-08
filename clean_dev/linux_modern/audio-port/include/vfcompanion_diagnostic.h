#ifndef VF_COMPANION_DIAGNOSTIC_H
#define VF_COMPANION_DIAGNOSTIC_H
#include "vfcompanion_owner.h"

/* Isolated, explicit one-shot diagnostic. Never establishes an epoch and never
 * updates vfco's production confirmation state. ACKs have no request identity. */
struct vfdiag_observation {
    unsigned ack_count, malformed, ignored_frames;
    uint8_t last_ack[10], buffer[VFCP_FRAME_MAX];
    size_t used;
};
void vfdiag_observe(struct vfdiag_observation *, const void *, size_t);
int vfco_diagnostic_run(const struct vfco_server_config *);
int vf_audio_probe_main(int argc, char **argv);
#endif
