/* vf-companiond's control server: text requests ("VFCP/1 mute", ...) on a Unix socket in the
 * runtime directory, a JSON status reply for each, and a mute fallback when a client or the
 * UART fails. */
#define _GNU_SOURCE
#include "vfcompanion_owner.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define CLIENTS 4
static volatile sig_atomic_t stopped;
static void stop(int sig) { (void)sig; stopped=1; }
static uint64_t millis(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec*1000 + (unsigned)t.tv_nsec/1000000;
}
static int request(struct vfco *owner, const char *buffer, size_t size)
{
    static const struct { const char *text; enum vfcp_action action; } commands[] = {
        {"VFCP/1 mute", VFCP_MUTE}, {"VFCP/1 unmute", VFCP_UNMUTE},
        {"VFCP/1 select-aux", VFCP_AUX}, {"VFCP/1 select-fiber", VFCP_FIBER},
    };
    if (size == strlen("VFCP/1 status") && !memcmp(buffer, "VFCP/1 status", size)) return 0;
    if (size == strlen("VFCP/1 local-mute") && !memcmp(buffer, "VFCP/1 local-mute", size))
        return vfco_local_mute(owner);
    for (unsigned i=0; i<sizeof(commands)/sizeof(commands[0]); i++)
        if (size == strlen(commands[i].text) && !memcmp(buffer, commands[i].text, size))
            return vfco_control(owner, commands[i].action, vfcp_exchange_fd);
    return -EINVAL;
}
static void fallback(struct vfco *owner)
{
    (void)vfco_local_mute(owner);
    if (owner->fresh_epoch && owner->link.state != VFCP_FAULT && owner->companion_muted == 0)
        (void)vfco_control(owner, VFCP_MUTE, vfcp_exchange_fd);
}
static int reply(int client, const struct vfco *owner, int result, uint64_t instance)
{
    char json[1024];
    const char *error = !result ? "ok" : result == -EUCLEAN ? "epoch-unverified" :
        result == -EPIPE ? "epoch-poisoned" : result == -ETIMEDOUT ? "deadline" :
        result == -EPERM ? "sequence-required" : result == -EINVAL ? "invalid-request" :
        result == -EMSGSIZE ? "request-too-large" : result == -EREMOTEIO ? "negative-ack" :
        result == -EAGAIN ? "incomplete-input" : "io-or-backend-error";
    char wire[24];
    if (owner->link.state == VFCP_PASSIVE || owner->link.state == VFCP_READY)
        strcpy(wire,"null");
    else snprintf(wire,sizeof(wire),"%d",owner->link.result);
    const char *source = owner->source == VFCO_FIBER ? "fiber" :
                         owner->source == VFCO_AUX ? "aux" : "unknown";
    int n=snprintf(json, sizeof(json),
        "{\"schema\":1,\"result\":%d,\"error\":\"%s\",\"owner_pid\":%ld,\"instance\":\"%ld-%" PRIu64 "\","
        "\"epoch\":\"%s\",\"epoch_proof\":\"%s\",\"transaction_id\":%" PRIu64 ","
        "\"companion_muted\":%d,\"source\":\"%s\",\"local_mute_result\":%d,"
        "\"received_bytes\":%" PRIu64 ",\"events\":%" PRIu64 ",\"last_event_command\":%u,"
        "\"last_event_length\":%u,\"malformed\":%u,\"unsolicited_acks\":%u,"
        "\"wire_result\":%s,\"acoustic_verified\":false}\n",
        result, error, (long)getpid(), (long)getpid(), instance, vfco_epoch_state(owner),
        owner->fresh_epoch ? "trusted-platform-reset" : "missing-reset-or-ordered-barrier",
        owner->requests, owner->companion_muted, source, owner->local_mute_result,
        owner->received_bytes, owner->events, owner->last_command, owner->last_length,
        owner->link.malformed, owner->link.unsolicited_acks, wire);
    if (n<0 || n>=(int)sizeof(json)) return -EOVERFLOW;
    ssize_t written=send(client, json, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT);
    return written==n ? 0 : (written<0 ? -errno : -EIO);
}
int vfco_server_run(const struct vfco_server_config *config)
{
    struct vfco owner;
    struct sockaddr_un address={.sun_family=AF_UNIX};
    struct stat old, socket_stat={0};
    struct sigaction action={.sa_handler=stop}, old_term, old_int;
    struct pollfd polls[2+CLIENTS];
    uint64_t deadlines[CLIENTS]={0}, instance=millis();
    int result=0, bound=0, handlers=0;
    if (!config || config->uart_fd<0 || config->runtime_fd<0 || !config->socket_path ||
        strlen(config->socket_path)>=sizeof(address.sun_path)) return -EINVAL;
    vfco_init(&owner, config->uart_fd, config->fresh_hardware_epoch,
              config->local_mute, config->local_context);
    (void)vfco_local_mute(&owner);
    for (unsigned i=0; i<2+CLIENTS; i++) polls[i]=(struct pollfd){.fd=-1,.events=POLLIN};
    polls[1].fd=config->uart_fd;
    if (!fstatat(config->runtime_fd, "control.sock", &old, AT_SYMLINK_NOFOLLOW)) {
        if (!S_ISSOCK(old.st_mode) || old.st_uid!=geteuid()) return -EPERM;
        if (unlinkat(config->runtime_fd, "control.sock", 0)) return -errno;
    } else if (errno!=ENOENT) return -errno;
    polls[0].fd=socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (polls[0].fd<0) {result=-errno;goto done;}
    strcpy(address.sun_path, config->socket_path);
    if (bind(polls[0].fd, (struct sockaddr *)&address, sizeof(address))) {result=-errno;goto done;}
    bound=1;
    if (fchmodat(config->runtime_fd, "control.sock", 0600, 0) ||
        fstatat(config->runtime_fd, "control.sock", &socket_stat, AT_SYMLINK_NOFOLLOW) ||
        listen(polls[0].fd, CLIENTS)) {result=-errno;goto done;}
    sigemptyset(&action.sa_mask);
    stopped=0;
    if (sigaction(SIGTERM, &action, &old_term)) {result=-errno;goto done;}
    if (sigaction(SIGINT, &action, &old_int)) {
        result=-errno;sigaction(SIGTERM,&old_term,NULL);goto done;
    }
    handlers=1;
    while (!stopped) {
        int count=poll(polls, 2+CLIENTS, 100);
        if (count<0) {if(errno==EINTR)continue;result=-errno;break;}
        if (stopped) break;
        uint64_t now=millis();
        if (polls[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            vfco_fault(&owner, -ENODEV);polls[1].fd=-1;
        } else if (polls[1].revents & POLLIN) {
            unsigned char bytes[1024];
            ssize_t n=read(config->uart_fd, bytes, sizeof(bytes));
            if (n>0) {
                if (owner.link.state!=VFCP_FAULT && vfco_feed(&owner, bytes, (size_t)n, now))
                    fallback(&owner);
            } else if (!n || (errno!=EAGAIN && errno!=EINTR)) {
                vfco_fault(&owner, n ? -errno : -ECONNRESET);polls[1].fd=-1;
            }
        }
        /* Handle existing clients before accepting new ones; at most four. */
        for (unsigned i=0; i<CLIENTS; i++) {
            struct pollfd *p=&polls[2+i];
            if (p->fd<0) continue;
            /* A prior client's synchronous wire exchange may have taken 500ms.
             * Recheck before POLLIN; queued bytes do not revive an expired RPC. */
            if (millis()>=deadlines[i]) {
                char expired[64];
                /* Consume one packet without dispatch, so close with an unread
                 * request does not reset away the terminal seqpacket reply. */
                (void)recv(p->fd,expired,sizeof(expired),MSG_DONTWAIT | MSG_TRUNC);
                (void)reply(p->fd,&owner,-ETIMEDOUT,instance);
                close(p->fd);p->fd=-1;continue;
            }
            if (p->revents & POLLIN) {
                char buffer[64];
                ssize_t n=recv(p->fd, buffer, sizeof(buffer), MSG_DONTWAIT | MSG_TRUNC);
                if (n>0) {
                    int status=n>(ssize_t)sizeof(buffer) ? -EMSGSIZE : request(&owner,buffer,(size_t)n);
                    if (reply(p->fd,&owner,status,instance)) fallback(&owner);
                }
                close(p->fd);p->fd=-1;
            } else if (p->revents & (POLLHUP | POLLERR | POLLNVAL)) {
                close(p->fd);p->fd=-1;
            }
        }
        if (polls[0].revents & POLLIN) {
            int client=accept4(polls[0].fd,NULL,NULL,SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (client>=0) {
                struct ucred credentials;
                socklen_t size=sizeof(credentials);
                unsigned i=0;
                if (!getsockopt(client,SOL_SOCKET,SO_PEERCRED,&credentials,&size) &&
                    (unsigned long)credentials.uid==config->allowed_uid) {
                    for (;i<CLIENTS;i++) if(polls[2+i].fd<0) {
                        polls[2+i].fd=client;deadlines[i]=millis()+250;break;
                    }
                } else i=CLIENTS;
                if (i==CLIENTS) close(client);
            } else if (errno!=EAGAIN && errno!=EINTR) {result=-errno;break;}
        }
    }
done:
    fallback(&owner);
    for (unsigned i=0;i<2+CLIENTS;i++) if (i!=1 && polls[i].fd>=0) close(polls[i].fd);
    if (bound && !fstatat(config->runtime_fd,"control.sock",&old,AT_SYMLINK_NOFOLLOW) &&
        S_ISSOCK(old.st_mode) && old.st_uid==geteuid() &&
        old.st_ino==socket_stat.st_ino && old.st_dev==socket_stat.st_dev)
        (void)unlinkat(config->runtime_fd,"control.sock",0);
    if (handlers) {sigaction(SIGTERM,&old_term,NULL);sigaction(SIGINT,&old_int,NULL);}
    return result;
}
