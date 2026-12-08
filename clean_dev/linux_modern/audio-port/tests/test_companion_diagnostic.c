/* The SPO diagnostic against a socketpair peer: framing, ACK or no ACK (both UNKNOWN), the exact
 * four frames, disconnects, a hung PCM, and the guardian that mutes after the owner dies. */
#define _GNU_SOURCE
#include "vfcompanion_diagnostic.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct shared { _Atomic unsigned mute, pcm, finished, enabled, reenabled; int hang, fail_mute; };
static struct shared *shared;
static uint64_t milliseconds(void)
{
    struct timespec t;assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int mute(void *context)
{
    assert(context==shared);
    atomic_store(&shared->enabled,0);
    atomic_fetch_add(&shared->mute,1);
    return shared->fail_mute?-EIO:0;
}
int vf_audio_probe_main(int argc, char **argv)
{
    assert(argc==2 && !strcmp(argv[1],"--quiet"));
    if(shared->hang==2){
        signal(SIGTERM,SIG_IGN);
        unsigned prior=atomic_load(&shared->mute);
        atomic_store(&shared->enabled,1);
        atomic_fetch_add(&shared->pcm,1); /* Fixture ready only after IGNORE. */
        while(atomic_load(&shared->mute)==prior)usleep(1000);
        atomic_store(&shared->enabled,1); /* Late configure after first mute. */
        atomic_store(&shared->reenabled,1);
        for(;;)pause();
    }
    atomic_fetch_add(&shared->pcm,1);
    if(shared->hang)for(;;)pause();
    struct timespec t={.tv_nsec=100000000};nanosleep(&t,NULL);
    atomic_fetch_add(&shared->finished,1);
    return 0;
}

struct peer { int fd, ack, disconnect; unsigned frames; uint8_t commands[4], values[4]; };
static void *peer_run(void *context)
{
    struct peer *p=context;
    uint8_t frame[10];size_t used=0;
    while(p->frames<4){
        ssize_t n=read(p->fd,frame+used,sizeof(frame)-used);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)break;
        used+=(size_t)n;
        if(used!=sizeof(frame))continue;
        uint8_t expected[VFCP_FRAME_MAX];
        assert(vfcp_encode(frame[5],frame+7,1,expected)==10);
        assert(!memcmp(expected,frame,10));
        p->commands[p->frames]=frame[5];p->values[p->frames]=frame[7];++p->frames;used=0;
        if(p->disconnect){shutdown(p->fd,SHUT_RDWR);break;}
        if(p->ack){uint8_t zero=0;assert(vfcp_encode(0,&zero,1,expected)==10);assert(write(p->fd,expected,10)==10);}
    }
    return NULL;
}
static void reset_shared(void)
{
    memset(shared,0,sizeof(*shared));
}
static void test_parser(void)
{
    uint8_t ack[VFCP_FRAME_MAX],status=0;
    struct vfdiag_observation o={0};
    assert(vfcp_encode(0,&status,1,ack)==10);
    for(unsigned n=0;n<10;n++)vfdiag_observe(&o,ack+n,1);
    assert(o.ack_count==1 && !memcmp(o.last_ack,ack,10));
    vfdiag_observe(&o,ack,10);assert(o.ack_count==2); /* Still only observations. */
    ack[8]^=1;vfdiag_observe(&o,ack,10);assert(o.ack_count==2 && o.malformed==1);
    status=7;assert(vfcp_encode(0,&status,1,ack)==10);vfdiag_observe(&o,ack,10);
    assert(o.ack_count==3 && o.last_ack[7]==7);
    uint8_t identity[3]={1,2,3};int n=vfcp_encode(0x45,identity,3,ack);
    vfdiag_observe(&o,ack,(size_t)n);assert(o.ignored_frames==1 && o.ack_count==3);
    const uint8_t bad[]={0xac,0x69,0xff,0xff,0,0,1};vfdiag_observe(&o,bad,sizeof(bad));
    assert(o.malformed==2);
}
static void run_case(int ack, int disconnect, int hang)
{
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    assert(!fcntl(pair[0],F_SETFL,O_NONBLOCK));
    int runtime=open("/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC);assert(runtime>=0);
    struct peer peer={.fd=pair[1],.ack=ack,.disconnect=disconnect};pthread_t thread;
    reset_shared();shared->hang=hang;
    struct vfco_server_config c={.uart_fd=pair[0],.runtime_fd=runtime,.local_mute=mute,.local_context=shared};
    assert(!pthread_create(&thread,NULL,peer_run,&peer));
    uint64_t start=milliseconds();int result=vfco_diagnostic_run(&c);uint64_t elapsed=milliseconds()-start;
    shutdown(pair[0],SHUT_RDWR);assert(!pthread_join(thread,NULL));
    assert(elapsed<2300 && atomic_load(&shared->mute)>=3);
    if(disconnect){assert(result<0 && !atomic_load(&shared->pcm));}
    else if(hang){assert(result<0 && atomic_load(&shared->pcm)==1 && !atomic_load(&shared->finished));}
    else{
        assert(!result && atomic_load(&shared->pcm)==1 && atomic_load(&shared->finished)==1);
        assert(peer.frames==4);
        assert(peer.commands[0]==0xc7 && peer.values[0]==1);
        assert(peer.commands[1]==0xc8 && peer.values[1]==1);
        assert(peer.commands[2]==0xc7 && peer.values[2]==0);
        assert(peer.commands[3]==0xc7 && peer.values[3]==1);
    }
    close(pair[0]);close(pair[1]);close(runtime);
}

static void parent_death(int reenable)
{
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    assert(!fcntl(pair[0],F_SETFL,O_NONBLOCK));
    int runtime=open("/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC);assert(runtime>=0);
    reset_shared();shared->hang=reenable?2:1;
    fflush(stdout);fflush(stderr);
    pid_t owner=fork();assert(owner>=0);
    if(!owner){
        close(pair[1]);
        struct vfco_server_config c={.uart_fd=pair[0],.runtime_fd=runtime,.local_mute=mute,.local_context=shared};
        _exit(vfco_diagnostic_run(&c)?1:0);
    }
    close(pair[0]);
    struct peer peer={.fd=pair[1]};pthread_t thread;
    assert(!pthread_create(&thread,NULL,peer_run,&peer));
    uint64_t deadline=milliseconds()+1000;
    while(!atomic_load(&shared->pcm) && milliseconds()<deadline)usleep(1000);
    assert(atomic_load(&shared->pcm)==1);
    unsigned previous=atomic_load(&shared->mute);
    assert(!kill(owner,SIGKILL));int status;assert(waitpid(owner,&status,0)==owner);
    deadline=milliseconds()+1000;
    while(atomic_load(&shared->mute)<=previous && milliseconds()<deadline)usleep(1000);
    assert(atomic_load(&shared->mute)>previous); /* Guardian outlives owner. */
    if(reenable){
        deadline=milliseconds()+700;
        while(atomic_load(&shared->mute)<previous+2 && milliseconds()<deadline)usleep(1000);
        assert(atomic_load(&shared->reenabled)==1);
        assert(atomic_load(&shared->mute)>=previous+2);
        assert(!atomic_load(&shared->enabled)); /* Verified post-reap mute. */
    }
    shutdown(pair[1],SHUT_RDWR);assert(!pthread_join(thread,NULL));
    close(pair[1]);close(runtime);
}
static void input_refusals(void)
{
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    assert(!fcntl(pair[0],F_SETFL,O_NONBLOCK));
    reset_shared();
    struct vfco_server_config c={.uart_fd=pair[0],.runtime_fd=-1,.fresh_hardware_epoch=1,
        .local_mute=mute,.local_context=shared};
    assert(vfco_diagnostic_run(&c)==-EINVAL && !atomic_load(&shared->mute));
    c.fresh_hardware_epoch=0;shared->fail_mute=1;
    assert(vfco_diagnostic_run(&c)==-EIO && atomic_load(&shared->mute)==1);
    char byte;assert(recv(pair[1],&byte,1,MSG_DONTWAIT)==-1 && errno==EAGAIN);
    assert(!atomic_load(&shared->pcm));
    close(pair[0]);close(pair[1]);
}
int main(void)
{
    signal(SIGPIPE,SIG_IGN);
    shared=mmap(NULL,sizeof(*shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    assert(shared!=MAP_FAILED);
    test_parser();input_refusals();
    run_case(1,0,0);run_case(0,0,0);run_case(0,1,0);run_case(0,0,1);
    parent_death(0);parent_death(1);
    puts("PASS diagnostic framing, ACK/absence UNKNOWN, exact4frames, disconnect-before-PCM, hung-PCM deadline, owner-death and late-reenable guardian");
    munmap(shared,sizeof(*shared));
    return 0;
}
