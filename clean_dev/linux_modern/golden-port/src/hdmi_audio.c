#define _GNU_SOURCE
#include "vfhdmi_audio.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>

struct vf_hdmi_audio {
    struct vfcc_endpoint endpoint;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    pthread_t thread;
    int active, uncertain, confirmed_mute, have_owner;
    struct vfcc_instance owner;
    uint64_t transaction, last_sequence;
    struct vf_hdmi_audio_result job;
};

static void *exchange(void *argument)
{
    struct vf_hdmi_audio *audio = argument;
    enum vfcc_operation operation = audio->job.action.operation == VF_HDMI_OP_MUTE ? VFCC_MUTE : VFCC_UNMUTE;
    uint64_t now;
    int result = vfcc_monotonic_ms(&now);
    uint64_t deadline = audio->job.action.deadline_ms;
    if (!result && deadline > now && deadline - now > VFCC_TIMEOUT_MAX_MS) deadline = now + VFCC_TIMEOUT_MAX_MS;
    if (!result) result = vfcc_exchange(&audio->endpoint, operation, deadline, &audio->job.owner);
    audio->job.transport_error = result;
    return NULL;
}

int vf_hdmi_audio_create(struct vf_hdmi_audio **output, const struct vfcc_endpoint *endpoint)
{
    if (!output || !endpoint || !endpoint->socket_path) return -EINVAL;
    *output = NULL;
    size_t length = strnlen(endpoint->socket_path, sizeof(((struct sockaddr_un *)0)->sun_path));
    if (!length || length >= sizeof(((struct sockaddr_un *)0)->sun_path)) return -ENAMETOOLONG;
    struct vf_hdmi_audio *audio = calloc(1, sizeof(*audio));
    if (!audio) return -ENOMEM;
    memcpy(audio->path, endpoint->socket_path, length + 1);
    audio->endpoint = *endpoint;
    audio->endpoint.socket_path = audio->path;
    *output = audio;
    return 0;
}

int vf_hdmi_audio_submit(struct vf_hdmi_audio *audio, const struct vf_hdmi_action *action)
{
    if (!audio || !action || !action->sequence || !action->generation ||
        (action->operation != VF_HDMI_OP_MUTE && action->operation != VF_HDMI_OP_UNMUTE)) return -EINVAL;
    if (audio->active) return -EBUSY;
    if (audio->uncertain) return -EUCLEAN;
    if (action->sequence <= audio->last_sequence) return -ESTALE;
    if (action->operation == VF_HDMI_OP_UNMUTE && !audio->confirmed_mute) return -EPERM;
    uint64_t now;
    int result = vfcc_monotonic_ms(&now);
    if (result) return result;
    if (action->deadline_ms <= now) return -ETIMEDOUT;
    memset(&audio->job, 0, sizeof(audio->job));
    audio->job.action = *action;
    pthread_attr_t attributes;
    result = pthread_attr_init(&attributes);
    if (result) return -result;
    size_t stack = 128U * 1024U;
#if defined(__SANITIZE_ADDRESS__)
    stack = 1024U * 1024U;
#endif
    result = pthread_attr_setstacksize(&attributes, stack);
    if (!result) result = pthread_create(&audio->thread, &attributes, exchange, audio);
    pthread_attr_destroy(&attributes);
    if (result) return -result;
    audio->active = 1;
    audio->last_sequence = action->sequence;
    return 0;
}

static int same_owner(struct vfcc_instance first, struct vfcc_instance second)
{
    return first.pid == second.pid && first.started_ms == second.started_ms;
}

int vf_hdmi_audio_poll(struct vf_hdmi_audio *audio, struct vf_hdmi_audio_result *output)
{
    if (!audio || !output) return -EINVAL;
    if (!audio->active) return 0;
    int result = pthread_tryjoin_np(audio->thread, NULL);
    if (result == EBUSY) return 0;
    if (result) return -result;
    audio->active = 0;
    /* pthread join synchronizes all worker writes; no result is read early. */
    struct vf_hdmi_audio_result *job = &audio->job;
    if (job->owner.delivery == VFCC_MAY_HAVE_EXECUTED) {
        audio->uncertain = 1;
        audio->confirmed_mute = 0;
    } else if (job->owner.delivery == VFCC_NOT_SENT) {
        job->completion_known = 1;
        job->policy_result = job->transport_error < 0 ? job->transport_error : -EIO;
        audio->confirmed_mute = 0;
    } else if (job->owner.delivery == VFCC_TERMINAL_REPLY) {
        job->completion_known = 1;
        job->policy_result = vfcc_error_errno(job->owner.reply.error);
        if (!job->policy_result && !vfcc_companion_confirmed(&job->owner)) job->policy_result = -EPROTO;
        if (!job->policy_result && audio->have_owner) {
            if (same_owner(audio->owner, job->owner.reply.owner)) {
                if (job->owner.reply.transaction_id <= audio->transaction) job->policy_result = -EPROTO;
            } else if (job->action.operation == VF_HDMI_OP_UNMUTE) job->policy_result = -ESTALE;
        }
        if (!job->policy_result) {
            audio->owner = job->owner.reply.owner;
            audio->transaction = job->owner.reply.transaction_id;
            audio->have_owner = 1;
            audio->confirmed_mute = job->action.operation == VF_HDMI_OP_MUTE;
        } else audio->confirmed_mute = 0;
    } else {
        audio->uncertain = 1;
        audio->confirmed_mute = 0;
        job->transport_error = -EPROTO;
    }
    *output = *job;
    return 1;
}

int vf_hdmi_audio_uncertain(const struct vf_hdmi_audio *audio)
{
    return audio ? audio->uncertain : -EINVAL;
}

int vf_hdmi_audio_owner_quiesced(struct vf_hdmi_audio *audio)
{
    if (!audio) return -EINVAL;
    if (audio->active) return -EBUSY;
    audio->uncertain = audio->confirmed_mute = audio->have_owner = 0;
    memset(&audio->job, 0, sizeof(audio->job));
    return 0;
}

int vf_hdmi_audio_destroy(struct vf_hdmi_audio **pointer)
{
    if (!pointer || !*pointer) return 0;
    if ((*pointer)->active || (*pointer)->uncertain) return -EBUSY;
    free(*pointer); *pointer = NULL;
    return 0;
}
