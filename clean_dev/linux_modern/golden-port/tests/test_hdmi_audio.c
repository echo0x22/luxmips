#define _GNU_SOURCE
#include "vfhdmi_audio.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum reply_mode { SUCCESS, QUARANTINE, WRONG_STATE, MALFORMED, SILENT };
struct server {
    int fd, gate, released, received;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    const char *path, *operation;
    enum reply_mode mode;
    unsigned transaction, instance;
};
static uint64_t now_ms(void) { uint64_t now; assert(!vfcc_monotonic_ms(&now)); return now; }
static void pause_short(void) { const struct timespec delay = {.tv_nsec = 1000000}; nanosleep(&delay, NULL); }
static void *serve(void *argument)
{
    struct server *s = argument;
    int fd = accept4(s->fd, NULL, NULL, SOCK_CLOEXEC); assert(fd >= 0);
    char request[80], expected[80], reply[1024];
    ssize_t length = recv(fd, request, sizeof(request) - 1, 0); assert(length > 0);
    request[length] = 0;
    snprintf(expected, sizeof(expected), "VFCP/1 %s", s->operation); assert(!strcmp(request, expected));
    pthread_mutex_lock(&s->lock); s->received = 1;
    while (s->gate && !s->released) pthread_cond_wait(&s->changed, &s->lock);
    pthread_mutex_unlock(&s->lock);
    if (s->mode != SILENT) {
        if (s->mode == MALFORMED) strcpy(reply, "{}");
        else {
            int passive = s->mode == QUARANTINE;
            int muted = !strcmp(s->operation, "mute");
            if (s->mode == WRONG_STATE) muted = !muted;
            snprintf(reply, sizeof(reply), "{\"schema\":1,\"result\":%d,\"error\":\"%s\",\"owner_pid\":%ld,"
                "\"instance\":\"%ld-%u\",\"epoch\":\"%s\",\"epoch_proof\":\"%s\",\"transaction_id\":%u,"
                "\"companion_muted\":%d,\"source\":\"%s\",\"local_mute_result\":0,\"received_bytes\":0,\"events\":0,"
                "\"last_event_command\":0,\"last_event_length\":0,\"malformed\":0,\"unsolicited_acks\":0,"
                "\"wire_result\":%s,\"acoustic_verified\":false}",
                passive ? -117 : 0, passive ? "epoch-unverified" : "ok", (long)getpid(), (long)getpid(), s->instance,
                passive ? "unresolved-hardware-epoch" : "verified", passive ? "missing-reset-or-ordered-barrier" : "trusted-platform-reset",
                passive ? 0 : s->transaction, passive ? -1 : muted, passive ? "unknown" : "fiber", passive ? "null" : "0");
        }
        assert(send(fd, reply, strlen(reply), MSG_NOSIGNAL) == (ssize_t)strlen(reply));
    }
    close(fd); return NULL;
}
static void start_server(struct server *s, const char *path, const char *operation,
                          enum reply_mode mode, unsigned transaction, unsigned instance, int gate)
{
    *s = (struct server){.path = path, .operation = operation, .mode = mode,
        .transaction = transaction, .instance = instance, .gate = gate};
    assert(!pthread_mutex_init(&s->lock, NULL)); assert(!pthread_cond_init(&s->changed, NULL));
    s->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0); assert(s->fd >= 0);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    assert(strlen(path) < sizeof(address.sun_path)); strcpy(address.sun_path, path);
    assert(!bind(s->fd, (struct sockaddr *)&address, sizeof(address))); assert(!chmod(path, 0600));
    assert(!listen(s->fd, 1)); assert(!pthread_create(&s->thread, NULL, serve, s));
}
static void wait_received(struct server *s)
{
    uint64_t deadline = now_ms() + 2000;
    for (;;) {
        pthread_mutex_lock(&s->lock); int received = s->received; pthread_mutex_unlock(&s->lock);
        if (received) return;
        assert(now_ms() < deadline); pause_short();
    }
}
static void finish_server(struct server *s)
{
    pthread_mutex_lock(&s->lock); s->released = 1; pthread_cond_signal(&s->changed); pthread_mutex_unlock(&s->lock);
    assert(!pthread_join(s->thread, NULL)); close(s->fd); unlink(s->path);
    pthread_cond_destroy(&s->changed); pthread_mutex_destroy(&s->lock);
}
static struct vf_hdmi_audio_result wait_result(struct vf_hdmi_audio *audio)
{
    struct vf_hdmi_audio_result result;
    uint64_t deadline = now_ms() + 4000;
    for (;;) {
        int ready = vf_hdmi_audio_poll(audio, &result);
        assert(ready >= 0);
        if (ready) return result;
        assert(now_ms() < deadline); pause_short();
    }
}
static struct vf_hdmi_audio *create(const char *path)
{
    struct vf_hdmi_audio *audio = NULL;
    struct vfcc_endpoint endpoint = {.socket_path = path, .owner_uid = getuid()};
    assert(!vf_hdmi_audio_create(&audio, &endpoint)); return audio;
}
static struct vf_hdmi_action action(enum vf_hdmi_operation operation, unsigned sequence, unsigned timeout)
{
    return (struct vf_hdmi_action){.operation = operation, .generation = 7, .sequence = sequence,
        .deadline_ms = now_ms() + timeout};
}
static void terminal_and_not_sent(const char *path)
{
    struct vf_hdmi_audio *audio = create(path);
    struct vf_hdmi_action a = action(VF_HDMI_OP_MUTE, 1, 1000);
    assert(!vf_hdmi_audio_submit(audio, &a));
    struct vf_hdmi_audio_result r = wait_result(audio);
    assert(r.completion_known && r.policy_result == -ENOENT && r.owner.delivery == VFCC_NOT_SENT);
    assert(vf_hdmi_audio_submit(audio, &a) == -ESTALE);
    struct server s;
    start_server(&s, path, "mute", QUARANTINE, 1, 1000, 0);
    a = action(VF_HDMI_OP_MUTE, 2, 1000); assert(!vf_hdmi_audio_submit(audio, &a)); r = wait_result(audio);
    assert(r.completion_known && r.policy_result == -EUCLEAN && !r.transport_error);
    assert(r.owner.reply.local_mute_result == 0 && !vfcc_companion_confirmed(&r.owner)); finish_server(&s);
    start_server(&s, path, "mute", WRONG_STATE, 2, 1000, 0);
    a = action(VF_HDMI_OP_MUTE, 3, 1000); assert(!vf_hdmi_audio_submit(audio, &a)); r = wait_result(audio);
    assert(r.completion_known && r.policy_result == -EPROTO); finish_server(&s);
    a = action(VF_HDMI_OP_UNMUTE, 4, 1000); assert(vf_hdmi_audio_submit(audio, &a) == -EPERM);
    assert(!vf_hdmi_audio_destroy(&audio));
}
static void unknown_completion(const char *path, enum reply_mode mode)
{
    struct vf_hdmi_audio *audio = create(path);
    struct vf_hdmi_config config; struct vf_hdmi *policy = NULL;
    vf_hdmi_config_default(&config); config.audio_enabled = 1; config.operation_timeout_ms = 200;
    assert(!vf_hdmi_create(&policy, &config, now_ms())); assert(!vf_hdmi_request(policy, 1, now_ms(), NULL));
    struct vf_hdmi_action a; assert(vf_hdmi_next(policy, now_ms(), &a) == 1);
    struct server s; start_server(&s, path, "mute", mode, 1, 1000, mode == SILENT);
    assert(!vf_hdmi_audio_submit(audio, &a)); wait_received(&s);
    struct vf_hdmi_audio_result r = wait_result(audio);
    assert(!r.completion_known && r.owner.delivery == VFCC_MAY_HAVE_EXECUTED && r.transport_error < 0);
    assert(vf_hdmi_audio_uncertain(audio) == 1 && vf_hdmi_audio_destroy(&audio) == -EBUSY);
    assert(vf_hdmi_audio_submit(audio, &a) == -EUCLEAN);
    assert(!vf_hdmi_tick(policy, now_ms()));
    struct vf_hdmi_snapshot state; assert(!vf_hdmi_snapshot(policy, &state));
    assert(state.pending && vf_hdmi_destroy(&policy) == -EBUSY);
    finish_server(&s); /* Fixture is now actually drained, not just timed out. */
    assert(!vf_hdmi_audio_owner_quiesced(audio));
    assert(vf_hdmi_complete(policy, &a, -ECANCELED, now_ms()) == 1);
    assert(vf_hdmi_next(policy, now_ms(), &a) == 1 && a.operation == VF_HDMI_OP_STOP);
    assert(vf_hdmi_complete(policy, &a, 0, now_ms()) == 1);
    assert(!vf_hdmi_destroy(&policy)); assert(!vf_hdmi_audio_destroy(&audio));
}
static void cancel_while_unmute_waits(const char *path)
{
    struct vf_hdmi_audio *audio = create(path);
    struct vf_hdmi_config config; struct vf_hdmi *policy = NULL;
    vf_hdmi_config_default(&config); config.audio_enabled = 1;
    assert(!vf_hdmi_create(&policy, &config, now_ms())); assert(!vf_hdmi_request(policy, 1, now_ms(), NULL));
    struct vf_hdmi_action a; struct server s;
    assert(vf_hdmi_next(policy, now_ms(), &a) == 1 && a.operation == VF_HDMI_OP_MUTE);
    start_server(&s, path, "mute", SUCCESS, 1, 1000, 0); assert(!vf_hdmi_audio_submit(audio, &a));
    struct vf_hdmi_audio_result r = wait_result(audio); finish_server(&s);
    assert(r.completion_known && !r.policy_result && r.action.sequence == a.sequence);
    assert(vf_hdmi_complete(policy, &r.action, r.policy_result, now_ms()) == 1);
    for (unsigned i = 0; i < 3; ++i) {
        assert(vf_hdmi_next(policy, now_ms(), &a) == 1);
        assert(vf_hdmi_complete(policy, &a, 0, now_ms()) == 1);
    }
    assert(vf_hdmi_presented(policy, a.generation, 0, now_ms()) == 1);
    assert(vf_hdmi_next(policy, now_ms(), &a) == 1 && a.operation == VF_HDMI_OP_UNMUTE);
    start_server(&s, path, "unmute", SUCCESS, 2, 1000, 1); assert(!vf_hdmi_audio_submit(audio, &a)); wait_received(&s);
    assert(vf_hdmi_audio_poll(audio, &r) == 0);
    assert(vf_hdmi_audio_destroy(&audio) == -EBUSY && vf_hdmi_audio_owner_quiesced(audio) == -EBUSY);
    assert(!vf_hdmi_request(policy, 0, now_ms(), NULL));
    struct vf_hdmi_snapshot state; assert(!vf_hdmi_snapshot(policy, &state));
    assert(state.phase == VF_HDMI_DRAINING && state.pending); /* Main loop remains usable. */
    finish_server(&s); r = wait_result(audio);
    assert(r.completion_known && !r.policy_result);
    assert(vf_hdmi_complete(policy, &r.action, r.policy_result, now_ms()) == 1);
    assert(vf_hdmi_next(policy, now_ms(), &a) == 1 && a.operation == VF_HDMI_OP_MUTE);
    start_server(&s, path, "mute", SUCCESS, 3, 1000, 0); assert(!vf_hdmi_audio_submit(audio, &a)); r = wait_result(audio); finish_server(&s);
    assert(r.completion_known && !r.policy_result && vf_hdmi_complete(policy, &r.action, r.policy_result, now_ms()) == 1);
    assert(vf_hdmi_next(policy, now_ms(), &a) == 1 && a.operation == VF_HDMI_OP_STOP);
    assert(vf_hdmi_complete(policy, &a, 0, now_ms()) == 1);
    assert(!vf_hdmi_snapshot(policy, &state) && state.phase == VF_HDMI_OFF);
    assert(!vf_hdmi_destroy(&policy)); assert(!vf_hdmi_audio_destroy(&audio));
}
static void owner_restart_and_counter_replay(const char *path)
{
    for (unsigned restart = 0; restart < 2; ++restart) {
        struct vf_hdmi_audio *audio = create(path); struct server s;
        struct vf_hdmi_action a = action(VF_HDMI_OP_MUTE, 1, 1000);
        start_server(&s, path, "mute", SUCCESS, 2, 1000, 0); assert(!vf_hdmi_audio_submit(audio, &a));
        struct vf_hdmi_audio_result r = wait_result(audio); finish_server(&s); assert(!r.policy_result);
        a = action(VF_HDMI_OP_UNMUTE, 2, 1000);
        start_server(&s, path, "unmute", SUCCESS, restart ? 3 : 2, restart ? 2000 : 1000, 0);
        assert(!vf_hdmi_audio_submit(audio, &a)); r = wait_result(audio); finish_server(&s);
        assert(r.completion_known && r.policy_result == (restart ? -ESTALE : -EPROTO));
        assert(!vf_hdmi_audio_destroy(&audio));
    }
    struct vf_hdmi_audio *audio = create(path); struct server s;
    for (unsigned step = 0; step < 3; ++step) {
        struct vf_hdmi_action a = action(step == 1 ? VF_HDMI_OP_UNMUTE : VF_HDMI_OP_MUTE, step + 1, 1000);
        start_server(&s, path, step == 1 ? "unmute" : "mute", SUCCESS, step ? 2 : 1, 1000, 0);
        assert(!vf_hdmi_audio_submit(audio, &a));
        struct vf_hdmi_audio_result r = wait_result(audio); finish_server(&s);
        assert(r.completion_known && r.policy_result == (step == 2 ? -EPROTO : 0));
    }
    assert(!vf_hdmi_audio_destroy(&audio));
}
int main(void)
{
    char directory[] = "/tmp/vf-hdmi-audio-XXXXXX", path[108];
    assert(mkdtemp(directory)); assert(snprintf(path, sizeof(path), "%s/control.sock", directory) > 0);
    terminal_and_not_sent(path); unknown_completion(path, SILENT); unknown_completion(path, MALFORMED);
    cancel_while_unmute_waits(path); owner_restart_and_counter_replay(path);
    assert(!rmdir(directory));
    puts("HDMI audio worker: real owner IPC, quarantine, unknown completion, cancellation and owner correlation passed");
    return 0;
}
