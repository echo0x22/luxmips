#ifndef VFHDMI_AUDIO_H
#define VFHDMI_AUDIO_H
#include "vfhdmi.h"
#include "vfcompanion_client.h"

struct vf_hdmi_audio;
struct vf_hdmi_audio_result {
    struct vf_hdmi_action action;
    struct vfcc_outcome owner;
    int transport_error;
    int completion_known; /* NOT_SENT or a valid terminal owner reply only. */
    int policy_result; /* Negative local errno or0; meaningful only if known. */
};

/* Single event-loop caller. Copies the socket path; create performs no I/O.
 * The worker uses only the shared typed owner client, never UART or shell.
 * Route preparation/PCM remain external to these mute/unmute callbacks. */
int vf_hdmi_audio_create(struct vf_hdmi_audio **audio, const struct vfcc_endpoint *endpoint);
/* Exactly one job; successfully submitted sequence numbers strictly increase.
 * Negative return means no worker/request was dispatched.
 * UNMUTE requires a confirmed MUTE from this worker. Deadline uses the same
 * CLOCK_MONOTONIC epoch as the policy; per-exchange maximum remains3000 ms. */
int vf_hdmi_audio_submit(struct vf_hdmi_audio *audio, const struct vf_hdmi_action *action);
/* Nonblocking try-join:0=not finished/no job,1=result,negative=local error.
 * Only completion_known permits vf_hdmi_complete/audio_complete(policy_result).
 * MAY_HAVE_EXECUTED latches uncertain ownership and refuses further submissions;
 * leave the original policy action pending even after its deadline expires. */
int vf_hdmi_audio_poll(struct vf_hdmi_audio *audio, struct vf_hdmi_audio_result *result);
int vf_hdmi_audio_uncertain(const struct vf_hdmi_audio *audio);
/* Explicit external assertion that the real owner has drained/quiesced the
 * unknown request. Socket closure, elapsed time and a status reply alone do not
 * establish this. Clears only this worker's latch, not policy ownership, mute,
 * source, acoustic state or the owner's hardware epoch. */
int vf_hdmi_audio_owner_quiesced(struct vf_hdmi_audio *audio);
/* Refuses a running/uncollected job or uncertain owner; never pthread_cancel. */
int vf_hdmi_audio_destroy(struct vf_hdmi_audio **audio);
#endif
