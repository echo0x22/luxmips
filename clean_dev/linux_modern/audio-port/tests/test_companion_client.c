/* libvfcompanion_client: the strict JSON reply parser and real socket exchanges with a fake
 * daemon thread (identity check, deadlines, replies that arrive too late). */
#define _GNU_SOURCE
#include "vfcompanion_client.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char passive[] =
    "{\"schema\":1,\"result\":-117,\"error\":\"epoch-unverified\",\"owner_pid\":42,"
    "\"instance\":\"42-12345\",\"epoch\":\"unresolved-hardware-epoch\","
    "\"epoch_proof\":\"missing-reset-or-ordered-barrier\",\"transaction_id\":0,"
    "\"companion_muted\":-1,\"source\":\"unknown\",\"local_mute_result\":0,"
    "\"received_bytes\":0,\"events\":0,\"last_event_command\":0,\"last_event_length\":0,"
    "\"malformed\":0,\"unsolicited_acks\":0,\"wire_result\":null,\"acoustic_verified\":false}\n";
static const char muted[] =
    "{\"acoustic_verified\":false, \"schema\":1,\"result\":0,\"error\":\"ok\",\"owner_pid\":42,"
    "\"instance\":\"42-12345\",\"epoch\":\"verified\",\"epoch_proof\":\"trusted-platform-reset\","
    "\"transaction_id\":18446744073709551615,\"companion_muted\":1,\"source\":\"fiber\","
    "\"local_mute_result\":0,\"received_bytes\":10,\"events\":1,\"last_event_command\":69,"
    "\"last_event_length\":1,\"malformed\":0,\"unsolicited_acks\":1,\"wire_result\":0}";

static void replace(char *out,const char *source,const char *needle,const char *replacement)
{
    const char *at=strstr(source,needle);
    assert(at);
    size_t prefix=(size_t)(at-source);
    memcpy(out,source,prefix);
    strcpy(out+prefix,replacement);
    strcat(out,at+strlen(needle));
}
static void parser_tests(void)
{
    struct vfcc_reply reply;
    char buffer[2048];
    assert(vfcc_parse_reply(passive,strlen(passive),&reply)==0);
    assert(reply.error==VFCC_ERROR_EPOCH_UNVERIFIED && reply.target_result==-117);
    assert(reply.owner.pid==42 && reply.owner.started_ms==12345);
    assert(reply.epoch==VFCC_EPOCH_UNRESOLVED && !reply.wire_result_present);
    assert(vfcc_error_errno(reply.error)==-EUCLEAN);
    assert(vfcc_parse_reply(muted,strlen(muted),&reply)==0);
    assert(reply.transaction_id==UINT64_MAX && reply.source==VFCC_SOURCE_FIBER);
    struct vfcc_outcome outcome={.operation=VFCC_MUTE,.delivery=VFCC_TERMINAL_REPLY,.reply=reply};
    assert(vfcc_companion_confirmed(&outcome));
    outcome.operation=VFCC_STATUS;assert(!vfcc_companion_confirmed(&outcome));
    outcome.operation=VFCC_LOCAL_MUTE;assert(!vfcc_companion_confirmed(&outcome));
    outcome.operation=VFCC_UNMUTE;assert(!vfcc_companion_confirmed(&outcome));
    outcome.operation=VFCC_MUTE;outcome.delivery=VFCC_MAY_HAVE_EXECUTED;
    assert(!vfcc_companion_confirmed(&outcome));
    const struct {const char *old,*replacement;} bad[] = {
        {"\"schema\":1","\"schema\":1,\"schema\":1"},
        {"\"schema\":1","\"schema\":2"},
        {"\"schema\":1","\"schema\":1,\"extra\":0"},
        {"\"error\":\"epoch-unverified\"","\"error\":\"future\""},
        {"\"result\":-117","\"result\":0"},
        {"\"result\":-117","\"result\":-2147483649"},
        {"\"result\":-117","\"result\":-0"},
        {"\"result\":-117","\"result\":-1.17"},
        {"\"result\":-117","\"result\":\"-117\""},
        {"\"owner_pid\":42","\"owner_pid\":0"},
        {"42-12345","43-12345"},
        {"42-12345","42-18446744073709551616"},
        {"\"transaction_id\":0","\"transaction_id\":18446744073709551616"},
        {"\"transaction_id\":0","\"transaction_id\":-1"},
        {"\"transaction_id\":0","\"transaction_id\":00"},
        {"\"companion_muted\":-1","\"companion_muted\":2"},
        {"\"epoch\":\"unresolved-hardware-epoch\"","\"epoch\":\"verified\""},
        {"\"source\":\"unknown\"","\"source\":\"new-source\""},
        {"\"local_mute_result\":0","\"local_mute_result\":1"},
        {"\"last_event_length\":0","\"last_event_length\":129"},
        {"\"malformed\":0","\"malformed\":4294967296"},
        {"\"wire_result\":null","\"wire_result\":false"},
        {"\"acoustic_verified\":false","\"acoustic_verified\":true"},
        {"\"schema\":1","\"sche\\u006da\":1"},
    };
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++) {
        replace(buffer,passive,bad[i].old,bad[i].replacement);
        memset(&reply,0xa5,sizeof(reply));
        assert(vfcc_parse_reply(buffer,strlen(buffer),&reply)<0);
        struct vfcc_reply zero={0};assert(!memcmp(&reply,&zero,sizeof(reply)));
    }
    size_t complete=(size_t)(strrchr(passive,'}')-passive)+1;
    for(size_t n=0;n<complete;n++) assert(vfcc_parse_reply(passive,n,&reply)<0);
    strcpy(buffer,passive);strcat(buffer,"garbage");
    assert(vfcc_parse_reply(buffer,strlen(buffer),&reply)<0);
    strcpy(buffer,passive);buffer[10]=0;
    assert(vfcc_parse_reply(buffer,strlen(passive),&reply)<0);
    memset(buffer,' ',sizeof(buffer));
    assert(vfcc_parse_reply(buffer,sizeof(buffer),&reply)==-EMSGSIZE);
}

struct server {
    int listener, received;
    unsigned delay_ms;
    const char *response;
};
static void *serve(void *context)
{
    struct server *server=context;
    int fd=accept(server->listener,NULL,NULL);
    assert(fd>=0);
    char packet[128];
    ssize_t n=recv(fd,packet,sizeof(packet),0);
    if(n>0) {
        assert(n==(ssize_t)strlen("VFCP/1 mute"));
        assert(!memcmp(packet,"VFCP/1 mute",(size_t)n));
        server->received++;
        struct timespec delay={.tv_nsec=(long)server->delay_ms*1000000};
        nanosleep(&delay,NULL);
        if(server->response) (void)send(fd,server->response,strlen(server->response),MSG_NOSIGNAL);
    }
    close(fd);return NULL;
}
static void exchange_test(const char *response,unsigned delay,unsigned timeout,
                           enum vfcc_delivery delivery,int expected,unsigned uid_delta)
{
    char directory[]="/tmp/vfcc-XXXXXX",path[108];
    assert(mkdtemp(directory));
    snprintf(path,sizeof(path),"%s/sock",directory);
    struct sockaddr_un address={.sun_family=AF_UNIX};strcpy(address.sun_path,path);
    struct server server={.listener=socket(AF_UNIX,SOCK_SEQPACKET,0),.response=response,.delay_ms=delay};
    assert(server.listener>=0);
    assert(!bind(server.listener,(struct sockaddr *)&address,sizeof(address)));
    assert(!listen(server.listener,1));
    pthread_t thread;assert(!pthread_create(&thread,NULL,serve,&server));
    uint64_t now;assert(!vfcc_monotonic_ms(&now));
    struct vfcc_endpoint endpoint={.socket_path=path,.owner_uid=geteuid()+uid_delta};
    struct vfcc_outcome outcome;
    int result=vfcc_exchange(&endpoint,VFCC_MUTE,now+timeout,&outcome);
    assert(result==expected);
    assert(outcome.delivery==delivery);
    assert(outcome.operation==VFCC_MUTE && outcome.finished_ms>=outcome.started_ms);
    if(delivery==VFCC_TERMINAL_REPLY) {
        assert(!strcmp(outcome.raw,response));
        assert(outcome.reply.error==VFCC_ERROR_EPOCH_UNVERIFIED);
        assert(!vfcc_companion_confirmed(&outcome));
    }
    assert(!pthread_join(thread,NULL));
    assert(server.received==(uid_delta ? 0 : 1));
    close(server.listener);unlink(path);rmdir(directory);
}
int main(void)
{
    parser_tests();
    exchange_test(passive,0,1000,VFCC_TERMINAL_REPLY,0,0);
    exchange_test(passive,150,25,VFCC_MAY_HAVE_EXECUTED,-ETIMEDOUT,0);
    exchange_test(NULL,0,1000,VFCC_MAY_HAVE_EXECUTED,-ECONNRESET,0);
    exchange_test("{}",0,1000,VFCC_MAY_HAVE_EXECUTED,-EPROTO,0);
    char oversized[2048];memset(oversized,'x',sizeof(oversized));oversized[sizeof(oversized)-1]=0;
    exchange_test(oversized,0,1000,VFCC_MAY_HAVE_EXECUTED,-EMSGSIZE,0);
    exchange_test(passive,0,1000,VFCC_NOT_SENT,-EPERM,1);
    struct vfcc_endpoint endpoint={.socket_path="/nonexistent/vfcc",.owner_uid=geteuid()};
    struct vfcc_outcome outcome;
    assert(vfcc_exchange(&endpoint,VFCC_MUTE,1,&outcome)==-ETIMEDOUT);
    assert(outcome.delivery==VFCC_NOT_SENT);
    uint64_t now=0;assert(!vfcc_monotonic_ms(&now));
    assert(vfcc_exchange(&endpoint,VFCC_MUTE,now+10000,&outcome)==-EINVAL);
    assert(outcome.delivery==VFCC_NOT_SENT);
    puts("typed client strict parser, terminal/unknown boundary, identity, deadline: PASS");
    return 0;
}
