/* vfcp_exchange_fd on a real nonblocking socketpair: a split ACK, a timeout, and a late ACK that
 * must not complete the next request. */
#define _POSIX_C_SOURCE 200809L
#include "vfcompanion.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct peer {int fd; int silent;};
static const uint8_t ack[]={0xac,0x69,10,0,0,0,1,0,0x20,1};
static void *peer(void *arg)
{
    struct peer *p=arg;
    uint8_t buf[10];size_t got=0;
    while(got<sizeof(buf)){
        ssize_t n=read(p->fd,buf+got,sizeof(buf)-got);assert(n>0);got+=(size_t)n;
    }
    assert(buf[0]==0xac && buf[1]==0x69 && buf[5]==0xc7 && buf[7]==1);
    if(!p->silent){
        struct timespec wait={.tv_nsec=1000000};
        assert(write(p->fd,ack,3)==3);nanosleep(&wait,NULL);
        assert(write(p->fd,ack+3,7)==7);
    }
    return NULL;
}
static void run(int silent)
{
    int fds[2];pthread_t thread;struct vfcp c;
    struct peer p;
    assert(socketpair(AF_UNIX,SOCK_STREAM,0,fds)==0);
    vfcp_init(&c,NULL,NULL);
    assert(vfcp_exchange_fd(&c,fds[0],VFCP_MUTE,7,100)==-EINVAL);
    assert(fcntl(fds[0],F_SETFL,O_NONBLOCK)==0);
    p.fd=fds[1];p.silent=silent;
    assert(pthread_create(&thread,NULL,peer,&p)==0);
    int ret=vfcp_exchange_fd(&c,fds[0],VFCP_MUTE,7,100);
    assert(ret==(silent?-ETIMEDOUT:0));
    assert(pthread_join(thread,NULL)==0);
    if(silent){
        assert(write(fds[1],ack,sizeof(ack))==sizeof(ack));
        assert(vfcp_exchange_fd(&c,fds[0],VFCP_UNMUTE,8,100)==-EPIPE);
    }
    close(fds[0]);close(fds[1]);
}
int main(void)
{
    signal(SIGPIPE,SIG_IGN); /* Test sockets only; production fd is a UART. */
    run(0);run(1);
    puts("PASS actual nonblocking fd exchange, split ACK, timeout and rejected late-ACK reuse");
    return 0;
}
