/* vf-companion-audio-diag --spo-preview: the one-shot SPO diagnostic of DIAGNOSTIC.md. A forked
 * guardian mutes again if the diagnostic dies; companion outcomes are always reported UNKNOWN. */
#define _GNU_SOURCE
#include "vfcompanion_diagnostic.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DIAG_MS 1500u
#define FRAME_MS 150u
static volatile sig_atomic_t cancelled;
static void cancel(int signal_number) { (void)signal_number; cancelled = 1; }
static uint64_t now_ms(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void discard(struct vfdiag_observation *o, size_t n)
{
    o->used -= n;
    memmove(o->buffer, o->buffer + n, o->used);
}

void vfdiag_observe(struct vfdiag_observation *o, const void *bytes, size_t length)
{
    const uint8_t *p = bytes;
    while (length--) {
        if (o->used == sizeof(o->buffer)) { ++o->malformed; discard(o, 1); }
        o->buffer[o->used++] = *p++;
        while (o->used) {
            int size = vfcp_frame_check(o->buffer, o->used);
            if (!size) break;
            if (size < 0) {
                if (size == VFCP_FRAME_MALFORMED) ++o->malformed;
                discard(o, 1); continue;
            }
            if (size == 10 && !o->buffer[4] && !o->buffer[5] && o->buffer[6] == 1) {
                ++o->ack_count;
                memcpy(o->last_ack, o->buffer, 10);
            } else {
                ++o->ignored_frames; /* Names/identities/event payloads are not logged. */
            }
            discard(o, (size_t)size);
        }
    }
}

static int receive(int fd, struct vfdiag_observation *observation)
{
    uint8_t bytes[256];
    ssize_t n = read(fd, bytes, sizeof(bytes));
    if (n > 0) { vfdiag_observe(observation, bytes, (size_t)n); return 0; }
    if (!n) return -ECONNRESET;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -errno;
}

/* At most one frame attempt; never retry a command after partial/ambiguous TX.
 * Success means accepted by the local UART queue, NOT companion confirmation. */
static int send_observe(int fd, uint8_t command, uint8_t value, uint64_t overall,
                        struct vfdiag_observation *observation, size_t *accepted)
{
    uint8_t frame[VFCP_FRAME_MAX];
    int size;
    if (!((command == 0xc7 && value <= 1) || (command == 0xc8 && value == 1))) return -EINVAL;
    size = vfcp_encode(command, &value, 1, frame);
    if (size < 0) return size;
    uint64_t started = now_ms(), deadline = started + FRAME_MS;
    if (!started) return -EIO;
    if (deadline > overall) deadline = overall;
    *accepted = 0;
    bool drained = false;
    while (!cancelled) {
        uint64_t now = now_ms();
        if (!now) return -EIO;
        if (now >= deadline) break;
        struct pollfd p = {fd, POLLIN | (*accepted < (size_t)size ? POLLOUT : 0), 0};
        int interval = deadline-now < 10 ? (int)(deadline-now) : 10;
        if (poll(&p, 1, interval) < 0) { if (errno == EINTR) continue; return -errno; }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) return -ECONNRESET;
        if (p.revents & POLLIN) { int r = receive(fd, observation); if (r) return r; }
        if (p.revents & POLLOUT) {
            ssize_t n = write(fd, frame + *accepted, (size_t)size - *accepted);
            if (n > 0) *accepted += (size_t)n;
            else if (!n) return -EIO;
            else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -errno;
        }
        if (*accepted == (size_t)size) {
            int queued = -1;
            if (ioctl(fd, TIOCOUTQ, &queued)) return -errno;
            if (queued < 0) return -EIO;
            drained = queued == 0;
            /* A fixed observation interval; generic ACK timing cannot shorten
             * it or become a causal acknowledgement for this command. */
            if (drained && now_ms()-started >= 50) return 0;
        }
    }
    return cancelled ? -ECANCELED : -ETIMEDOUT;
}

struct guard_report { int ready, pcm_started, pcm_reaped, pcm_status, mute_result, deadline, mute_first_result; };

/* Owns/reaps its PCM child, so its PID cannot be recycled before cleanup.
 * It never has a UART fd. Parent death, cancel or deadline first mutes ALSA,
 * then terminates/reaps playback independently of any companion response. */
static void guardian(const struct vfco_server_config *c, int command_fd,
                     int report_fd, uint64_t deadline)
{
    struct guard_report report = {.ready=1, .pcm_status=-1};
    pid_t pcm = -1;
    close(c->uart_fd);
    close(c->runtime_fd);
    report.mute_result = c->local_mute(c->local_context);
    if (write(report_fd, &report, sizeof(report)) != (ssize_t)sizeof(report) || report.mute_result) goto done;
    for (;;) {
        uint64_t now = now_ms();
        if (!now || now >= deadline || cancelled) { report.deadline=1; break; }
        if (pcm > 0) {
            int status;
            pid_t got = waitpid(pcm, &status, WNOHANG);
            if (got == pcm) { report.pcm_reaped=1;report.pcm_status=status;pcm=-1;break; }
            if (got < 0 && errno != EINTR) break;
        }
        struct pollfd p = {command_fd, POLLIN, 0};
        if (poll(&p, 1, 10) < 0) { if (errno == EINTR) continue; break; }
        if (p.revents & (POLLHUP | POLLERR | POLLNVAL)) break;
        if (p.revents & POLLIN) {
            char command;
            if (read(command_fd, &command, 1) != 1 || command != 'P' || report.pcm_started) break;
            if (deadline-now < 400) { report.deadline=1; break; }
            pcm = fork();
            if (pcm < 0) break;
            if (!pcm) {
                close(command_fd);close(report_fd);
                /* Do not inherit diagnostic's cancellation flag handler:
                 * until the probe installs its own handlers, TERM must stop
                 * the child rather than allow a later Playback Switch = 1. */
                const int defaults[]={SIGINT,SIGTERM,SIGHUP,SIGQUIT,SIGPIPE};
                struct sigaction reset={.sa_handler=SIG_DFL};sigemptyset(&reset.sa_mask);
                for(unsigned i=0;i<sizeof(defaults)/sizeof(defaults[0]);i++)
                    if(sigaction(defaults[i],&reset,NULL))_exit(1);
                char *argv[] = {"vf-audio-probe", "--quiet", NULL};
                int result = vf_audio_probe_main(2, argv);
                fflush(stdout);fflush(stderr);
                _exit(result ? 1 : 0);
            }
            report.pcm_started=1;
        }
    }
done:
    report.ready=0;
    report.mute_first_result = c->local_mute(c->local_context);
    if (pcm > 0) {
        (void)kill(pcm, SIGTERM);
        uint64_t end = now_ms()+100;
        for (unsigned retry=0; retry<100; ++retry) {
            int status;
            pid_t got = waitpid(pcm, &status, WNOHANG);
            if (got == pcm) { report.pcm_reaped=1;report.pcm_status=status;pcm=-1;break; }
            struct timespec pause = {.tv_nsec=1000000};nanosleep(&pause,NULL);
            uint64_t now=now_ms();if(!now || now>=end)break;
        }
        if (pcm > 0) {
            (void)kill(pcm,SIGKILL);
            end=now_ms()+100;
            for(unsigned retry=0;retry<100;++retry){
                int status;
                pid_t got=waitpid(pcm,&status,WNOHANG);
                if(got==pcm){report.pcm_reaped=1;report.pcm_status=status;break;}
                struct timespec pause={.tv_nsec=1000000};nanosleep(&pause,NULL);
                uint64_t now=now_ms();if(!now || now>=end)break;
            }
        }
    }
    /* A child already inside configure may race the first mute and enable
     * playback afterward. Reassert/verify mute after termination as well.
     * Close/DROP completion is reported only if waitpid actually reaped PCM. */
    report.mute_result = c->local_mute(c->local_context);
    (void)write(report_fd,&report,sizeof(report));
    close(command_fd);close(report_fd);
    _exit(0);
}

static int await_report(int fd, struct guard_report *report, uint64_t deadline,
                        int uart, struct vfdiag_observation *observation)
{
    while (!cancelled) {
        uint64_t now = now_ms();
        if (!now || now >= deadline) return -ETIMEDOUT;
        struct pollfd p[2] = {{fd,POLLIN,0},{uart,POLLIN,0}};
        int wait = deadline-now < 10 ? (int)(deadline-now) : 10;
        if (poll(p,2,wait)<0) {if(errno==EINTR)continue;return -errno;}
        if (p[0].revents&POLLIN) {
            ssize_t n=read(fd,report,sizeof(*report));
            return n==(ssize_t)sizeof(*report)?0:-EIO;
        }
        if (p[0].revents&(POLLHUP|POLLERR|POLLNVAL)) return -ECHILD;
        if (p[1].revents&POLLIN) {int r=receive(uart,observation);if(r)return r;}
        if (p[1].revents&(POLLHUP|POLLERR|POLLNVAL)) return -ECONNRESET;
    }
    return -ECANCELED;
}

int vfco_diagnostic_run(const struct vfco_server_config *c)
{
    const int signals[]={SIGINT,SIGTERM,SIGHUP,SIGQUIT,SIGPIPE};
    struct sigaction old[5], action={.sa_handler=cancel};
    struct vfdiag_observation observation={0};
    struct guard_report report={0};
    int commands[2]={-1,-1}, reports[2]={-1,-1}, result=0, armed=0, installed=0;
    pid_t guard=-1;
    size_t accepted=0, total=0;
    bool transport_clean=true;
    uint64_t start=now_ms(), deadline=start+DIAG_MS;
    cancelled=0;
    if (!c || c->uart_fd<0 || c->fresh_hardware_epoch || !c->local_mute || !start) return -EINVAL;
    int flags=fcntl(c->uart_fd,F_GETFL);
    if(flags<0 || !(flags&O_NONBLOCK))return -EINVAL;
    result=c->local_mute(c->local_context);
    if(result)return result;
    sigemptyset(&action.sa_mask);
    for (;installed<5;installed++) if(sigaction(signals[installed],&action,&old[installed])) {result=-errno;goto done;}
    fflush(stdout);fflush(stderr);
    if(pipe2(commands,O_CLOEXEC|O_NONBLOCK)||pipe2(reports,O_CLOEXEC|O_NONBLOCK)){result=-errno;goto done;}
    guard=fork();
    if(guard<0){result=-errno;goto done;}
    if(!guard){close(commands[1]);close(reports[0]);guardian(c,commands[0],reports[1],deadline);}
    close(commands[0]);commands[0]=-1;close(reports[1]);reports[1]=-1;
    result=await_report(reports[0],&report,deadline,c->uart_fd,&observation);
    if(result || !report.ready || report.mute_result){if(!result)result=-EIO;goto done;}
    const uint8_t sequence[3][2]={{0xc7,1},{0xc8,1},{0xc7,0}};
    for(unsigned n=0;n<3;n++){
        accepted=0;
        result=send_observe(c->uart_fd,sequence[n][0],sequence[n][1],deadline,&observation,&accepted);
        total+=accepted;
        printf("diagnostic command=%02x value=%u accepted=%zu result=%d confirmation=UNKNOWN\n",sequence[n][0],sequence[n][1],accepted,result);
        if(result){transport_clean=false;goto done;}
    }
    if(write(commands[1],"P",1)!=1){result=-errno;goto done;}
    armed=1;
    result=await_report(reports[0],&report,deadline+250,c->uart_fd,&observation);
    if(!result && (report.ready || !report.pcm_started || !report.pcm_reaped || report.mute_result || report.mute_first_result ||
                  !WIFEXITED(report.pcm_status) || WEXITSTATUS(report.pcm_status)))result=-EIO;
done:
    /* Local mute first. Cleanup never depends on an ACK or successful UART TX. */
    int local=c->local_mute(c->local_context);
    if(local && !result)result=local;
    if(commands[1]>=0){close(commands[1]);commands[1]=-1;}
    if(guard>0){
        uint64_t end=now_ms()+300;
        int status;
        for(unsigned retry=0;retry<300;++retry){
            if(waitpid(guard,&status,WNOHANG)!=0)break;
            uint64_t now=now_ms();if(!now || now>=end)break;
            struct timespec p={.tv_nsec=1000000};nanosleep(&p,NULL);
        }
        /* The guardian owns its independent 1500 ms deadline. Never kill it
         * before it has muted/reaped the PCM child. */
    }
    if(transport_clean && guard>0 && !cancelled){
        accepted=0;
        int cleanup=send_observe(c->uart_fd,0xc7,1,now_ms()+FRAME_MS,&observation,&accepted);
        total+=accepted;
        printf("diagnostic cleanup_c7 accepted=%zu result=%d confirmation=UNKNOWN\n",accepted,cleanup);
        if(cleanup && !result)result=cleanup;
    }
    for(int n=0;n<2;n++){if(commands[n]>=0)close(commands[n]);if(reports[n]>=0)close(reports[n]);}
    while(installed>0){--installed;(void)sigaction(signals[installed],&old[installed],NULL);}
    printf("diagnostic result=%d pcm_armed=%d pcm_reaped=%d local_mute_result=%d guardian_first_mute=%d guardian_final_mute=%d accepted_bytes=%zu ack_observations=%u last_ack=",
           result,armed,report.pcm_reaped,local,report.mute_first_result,report.mute_result,total,observation.ack_count);
    if(observation.ack_count)for(unsigned n=0;n<10;n++)printf("%02x",observation.last_ack[n]);
    else printf("none");
    puts(" companion_outcome=UNKNOWN epoch=unresolved-hardware-epoch");
    return result;
}
