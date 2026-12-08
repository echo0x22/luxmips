/* vf-companiond's owner of the AC6955F link on ttyS1: mute and source state, the epoch rule
 * (wire commands only after a trusted fresh reset), the local ALSA mute fallback, and the
 * platform and server entry points. */
#ifndef VF_COMPANION_OWNER_H
#define VF_COMPANION_OWNER_H
#include "vfcompanion.h"

enum vfco_source { VFCO_UNKNOWN, VFCO_AUX, VFCO_FIBER };
struct vfco {
    struct vfcp link;
    int uart_fd, fresh_epoch, companion_muted, local_mute_result;
    enum vfco_source source;
    uint64_t requests, received_bytes, events;
    unsigned last_command, last_length;
    int (*local_mute)(void *);
    void *local_context;
};
typedef int (*vfco_exchange_fn)(struct vfcp *, int, enum vfcp_action, uint64_t, unsigned);
/* fresh_hardware_epoch is a TRUSTED platform/reset fact, never a user flag.
 * Current production platform has no reset proof and always passes zero.
 * Test simulators may pass one when they own a freshly created fake endpoint. */
void vfco_init(struct vfco *, int fd, int fresh_hardware_epoch,
               int (*local_mute)(void *), void *);
int vfco_local_mute(struct vfco *);
int vfco_control(struct vfco *, enum vfcp_action, vfco_exchange_fn);
int vfco_feed(struct vfco *, const void *, size_t, uint64_t);
void vfco_fault(struct vfco *, int error);
const char *vfco_epoch_state(const struct vfco *);

/* Already-acquired UART fd, private runtime directory, authenticated local uid.
 * The platform entrypoint owns path/mapping/console/openers checks. No shell is
 * executed and no raw UART command is exposed by this server. */
struct vfco_server_config {
    int uart_fd, runtime_fd, fresh_hardware_epoch;
    unsigned long allowed_uid;
    const char *socket_path;
    int (*local_mute)(void *);
    void *local_context;
};
int vfco_server_run(const struct vfco_server_config *);
int vfco_alsa_mute(void *unused);
int vfco_configure_uart(int fd);
int vfco_open_runtime(const char *path);
int vfco_lock_runtime(int directory_fd);
#endif
