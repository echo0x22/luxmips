/* libvfcompanion_client: operation and error names, the strict JSON reply parser and the socket
 * exchange (SO_PEERCRED must name the expected daemon uid). */
#define _GNU_SOURCE
#include "vfcompanion_client.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char *const operations[]={"status","local-mute","mute","unmute","select-aux","select-fiber"};
static const char *const errors[]={"ok","epoch-unverified","epoch-poisoned","deadline","sequence-required",
    "invalid-request","request-too-large","negative-ack","incomplete-input","io-or-backend-error"};
const char *vfcc_operation_name(enum vfcc_operation op)
{
    return (unsigned)op<sizeof(operations)/sizeof(operations[0]) ? operations[op] : NULL;
}
int vfcc_operation_parse(const char *name,enum vfcc_operation *op)
{
    if(!name || !op)return -EINVAL;
    for(unsigned i=0;i<sizeof(operations)/sizeof(operations[0]);i++)
        if(!strcmp(name,operations[i])){*op=(enum vfcc_operation)i;return 0;}
    return -EINVAL;
}
const char *vfcc_error_name(enum vfcc_error error)
{
    return (unsigned)error<sizeof(errors)/sizeof(errors[0]) ? errors[error] : NULL;
}
int vfcc_error_errno(enum vfcc_error error)
{
    static const int values[]={0,EUCLEAN,EPIPE,ETIMEDOUT,EPERM,EINVAL,EMSGSIZE,EREMOTEIO,EAGAIN,EIO};
    return (unsigned)error<sizeof(values)/sizeof(values[0]) ? -values[error] : -EINVAL;
}

struct json {const char *at,*end;};
static void space(struct json *j)
{
    while(j->at<j->end && (*j->at==' ' || *j->at=='\t' || *j->at=='\n' || *j->at=='\r'))j->at++;
}
static int token(struct json *j,char c)
{
    space(j);if(j->at==j->end || *j->at++!=c)return -EPROTO;return 0;
}
static int string(struct json *j,char *buffer,size_t capacity)
{
    size_t n=0;
    if(token(j,'"'))return -EPROTO;
    while(j->at<j->end && *j->at!='"') {
        unsigned char c=(unsigned char)*j->at++;
        if(c<32 || c>126 || c=='\\' || n+1>=capacity)return -EPROTO;
        buffer[n++]=(char)c;
    }
    if(j->at==j->end)return -EPROTO;
    j->at++;buffer[n]=0;return 0;
}
static int digits(struct json *j,uint64_t *number)
{
    uint64_t value=0;
    const char *start=j->at;
    while(j->at<j->end && *j->at>='0' && *j->at<='9') {
        unsigned digit=(unsigned)(*j->at++-'0');
        if(value>(UINT64_MAX-digit)/10)return -EPROTO;
        value=value*10+digit;
    }
    if(j->at==start || (j->at-start>1 && *start=='0'))return -EPROTO;
    *number=value;return 0;
}
static int unsigned_number(struct json *j,uint64_t maximum,uint64_t *number)
{
    space(j);if(digits(j,number) || *number>maximum)return -EPROTO;return 0;
}
static int negative_or_zero(struct json *j,int32_t *number)
{
    uint64_t magnitude;
    space(j);
    int negative=j->at<j->end && *j->at=='-';
    if(negative)j->at++;
    if(digits(j,&magnitude) || magnitude>4095 || (negative && !magnitude) ||
       (!negative && magnitude))return -EPROTO;
    *number=negative ? -(int32_t)magnitude : 0;return 0;
}
static int choice(struct json *j,const char *const *names,size_t count,int *value)
{
    char word[64];
    if(string(j,word,sizeof(word)))return -EPROTO;
    for(size_t i=0;i<count;i++)if(!strcmp(word,names[i])){*value=(int)i;return 0;}
    return -EPROTO;
}
static int instance(struct json *j,struct vfcc_instance *owner)
{
    char word[48];uint64_t pid;
    if(string(j,word,sizeof(word)))return -EPROTO;
    struct json text={word,word+strlen(word)};
    if(digits(&text,&pid) || !pid || pid>INT32_MAX || text.at==text.end || *text.at++!='-' ||
        digits(&text,&owner->started_ms) || text.at!=text.end)return -EPROTO;
    owner->pid=(uint32_t)pid;return 0;
}

int vfcc_parse_reply(const char *data,size_t length,struct vfcc_reply *output)
{
    static const char *const names[]={"schema","result","error","owner_pid","instance","epoch",
        "epoch_proof","transaction_id","companion_muted","source","local_mute_result",
        "received_bytes","events","last_event_command","last_event_length","malformed",
        "unsolicited_acks","wire_result","acoustic_verified"};
    static const char *const epochs[]={"unresolved-hardware-epoch","verified","poisoned"};
    static const char *const proofs[]={"missing-reset-or-ordered-barrier","trusted-platform-reset"};
    static const char *const sources[]={"unknown","aux","fiber"};
    struct vfcc_reply r={0};
    uint32_t seen=0,owner_pid=0;
    if(!output)return -EINVAL;
    memset(output,0,sizeof(*output));
    if(!data)return -EINVAL;
    if(length>VFCC_REPLY_MAX)return -EMSGSIZE;
    struct json j={data,data+length};
    if(token(&j,'{'))return -EPROTO;
    for(;;) {
        char name[40];uint64_t number;int value,rc=0;unsigned field;
        if(string(&j,name,sizeof(name)) || token(&j,':'))return -EPROTO;
        for(field=0;field<sizeof(names)/sizeof(names[0]);field++)if(!strcmp(name,names[field]))break;
        if(field==sizeof(names)/sizeof(names[0]) || seen&(1u<<field))return -EPROTO;
        seen|=1u<<field;
        switch(field) {
        case 0: rc=unsigned_number(&j,1,&number);if(!rc && number!=1)rc=-EPROTO;break;
        case 1: rc=negative_or_zero(&j,&r.target_result);break;
        case 2:
            rc=choice(&j,errors,sizeof(errors)/sizeof(errors[0]),&value);
            if(!rc)r.error=(enum vfcc_error)value;
            break;
        case 3: rc=unsigned_number(&j,INT32_MAX,&number);if(!rc){owner_pid=(uint32_t)number;if(!number)rc=-EPROTO;}break;
        case 4: rc=instance(&j,&r.owner);break;
        case 5: rc=choice(&j,epochs,3,&value);if(!rc)r.epoch=(enum vfcc_epoch)value;break;
        case 6: rc=choice(&j,proofs,2,&value);if(!rc)r.proof=(enum vfcc_proof)value;break;
        case 7: rc=unsigned_number(&j,UINT64_MAX,&r.transaction_id);break;
        case 8:
            space(&j);
            if(j.at<j.end && *j.at=='-') {
                int32_t muted=0;rc=negative_or_zero(&j,&muted);
                if(!rc && muted!=-1)rc=-EPROTO;
                if(!rc)r.companion_muted=muted;
            }
            else {rc=unsigned_number(&j,1,&number);if(!rc)r.companion_muted=(int)number;}
            break;
        case 9: rc=choice(&j,sources,3,&value);if(!rc)r.source=(enum vfcc_source)value;break;
        case 10: rc=negative_or_zero(&j,&r.local_mute_result);break;
        case 11: rc=unsigned_number(&j,UINT64_MAX,&r.received_bytes);break;
        case 12: rc=unsigned_number(&j,UINT64_MAX,&r.events);break;
        case 13: rc=unsigned_number(&j,255,&number);if(!rc)r.last_event_command=(uint32_t)number;break;
        case 14: rc=unsigned_number(&j,128,&number);if(!rc)r.last_event_length=(uint32_t)number;break;
        case 15: rc=unsigned_number(&j,UINT32_MAX,&number);if(!rc)r.malformed=(uint32_t)number;break;
        case 16: rc=unsigned_number(&j,UINT32_MAX,&number);if(!rc)r.unsolicited_acks=(uint32_t)number;break;
        case 17:
            space(&j);
            if(j.end-j.at>=4 && !memcmp(j.at,"null",4))j.at+=4;
            else {rc=negative_or_zero(&j,&r.wire_result);r.wire_result_present=1;}
            break;
        case 18:
            space(&j);if(j.end-j.at<5 || memcmp(j.at,"false",5))rc=-EPROTO;else j.at+=5;
            break;
        }
        if(rc)return rc;
        space(&j);
        if(j.at<j.end && *j.at=='}'){j.at++;break;}
        if(token(&j,','))return -EPROTO;
    }
    space(&j);
    if(j.at!=j.end || seen!=(1u<<19)-1 || r.owner.pid!=owner_pid ||
        (!r.target_result)!=(r.error==VFCC_ERROR_OK))return -EPROTO;
    if(r.epoch==VFCC_EPOCH_UNRESOLVED &&
        (r.proof!=VFCC_PROOF_MISSING || r.transaction_id || r.wire_result_present ||
         r.companion_muted!=-1 || r.source!=VFCC_SOURCE_UNKNOWN))return -EPROTO;
    if(r.epoch==VFCC_EPOCH_VERIFIED &&
        (r.proof!=VFCC_PROOF_PLATFORM_RESET || (r.wire_result_present && r.wire_result)))return -EPROTO;
    if(r.epoch==VFCC_EPOCH_POISONED &&
        (r.companion_muted!=-1 || r.source!=VFCC_SOURCE_UNKNOWN ||
         !r.wire_result_present || !r.wire_result))return -EPROTO;
    *output=r;return 0;
}

int vfcc_monotonic_ms(uint64_t *out)
{
    struct timespec t;
    if(!out)return -EINVAL;
    if(clock_gettime(CLOCK_MONOTONIC,&t))return -errno;
    if(t.tv_sec<0 || (uint64_t)t.tv_sec>(UINT64_MAX-999)/1000)return -EOVERFLOW;
    *out=(uint64_t)t.tv_sec*1000+(unsigned)t.tv_nsec/1000000;return 0;
}
static int wait_fd(int fd,short events,uint64_t deadline)
{
    struct pollfd p={.fd=fd,.events=events};
    for(;;) {
        uint64_t now=0;int rc=vfcc_monotonic_ms(&now);
        if(rc)return rc;
        if(now>=deadline)return -ETIMEDOUT;
        int n=poll(&p,1,(int)(deadline-now));
        if(n<0 && errno==EINTR)continue;
        if(n<0)return -errno;
        if(!n)return -ETIMEDOUT;
        if((rc=vfcc_monotonic_ms(&now)))return rc;
        if(now>=deadline)return -ETIMEDOUT;
        if(p.revents&events)return 0;
        return -ECONNRESET;
    }
}
int vfcc_exchange(const struct vfcc_endpoint *endpoint,enum vfcc_operation operation,
                  uint64_t deadline,struct vfcc_outcome *outcome)
{
    struct sockaddr_un address={.sun_family=AF_UNIX};
    struct ucred credentials;
    socklen_t size=sizeof(credentials);
    int fd=-1,result;
    uint64_t now=0;
    if(!outcome)return -EINVAL;
    memset(outcome,0,sizeof(*outcome));outcome->operation=operation;outcome->deadline_ms=deadline;
    const char *name=vfcc_operation_name(operation);
    if(!endpoint || !endpoint->socket_path || !name)return -EINVAL;
    if((result=vfcc_monotonic_ms(&now)))return result;
    outcome->started_ms=outcome->finished_ms=now;
    if(deadline<=now)return -ETIMEDOUT;
    if(deadline-now>VFCC_TIMEOUT_MAX_MS)return -EINVAL;
    size_t path_length=strnlen(endpoint->socket_path,sizeof(address.sun_path));
    if(!path_length || path_length>=sizeof(address.sun_path))return -ENAMETOOLONG;
    memcpy(address.sun_path,endpoint->socket_path,path_length+1);
    fd=socket(AF_UNIX,SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,0);
    if(fd<0){result=-errno;goto done;}
    if(connect(fd,(struct sockaddr *)&address,sizeof(address))) {
        if(errno!=EINPROGRESS){result=-errno;goto done;}
        if((result=wait_fd(fd,POLLOUT,deadline)))goto done;
        int error=0;socklen_t error_size=sizeof(error);
        if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&error_size)){result=-errno;goto done;}
        if(error){result=-error;goto done;}
    }
    if(getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&credentials,&size)){result=-errno;goto done;}
    if(size!=sizeof(credentials) || credentials.uid!=endpoint->owner_uid){result=-EPERM;goto done;}
    char packet[64];int length=snprintf(packet,sizeof(packet),"VFCP/1 %s",name);
    if((result=wait_fd(fd,POLLOUT,deadline)))goto done;
    outcome->delivery=VFCC_MAY_HAVE_EXECUTED;
    ssize_t n=send(fd,packet,(size_t)length,MSG_NOSIGNAL);
    if(n!=length){result=n<0 ? -errno : -EIO;goto done;}
    if((result=wait_fd(fd,POLLIN,deadline)))goto done;
    n=recv(fd,outcome->raw,VFCC_REPLY_MAX,MSG_TRUNC);
    if(n<0){result=-errno;goto done;}
    if(!n){result=-ECONNRESET;goto done;}
    if((size_t)n>VFCC_REPLY_MAX){result=-EMSGSIZE;goto done;}
    outcome->raw_length=(size_t)n;outcome->raw[n]=0;
    result=vfcc_parse_reply(outcome->raw,(size_t)n,&outcome->reply);
    if(!result)outcome->delivery=VFCC_TERMINAL_REPLY;
done:
    if(fd>=0)close(fd);
    if(!vfcc_monotonic_ms(&now))outcome->finished_ms=now;
    outcome->terminal_late=outcome->delivery==VFCC_TERMINAL_REPLY && outcome->finished_ms>=deadline;
    return result;
}
int vfcc_companion_confirmed(const struct vfcc_outcome *outcome)
{
    if(!outcome || outcome->delivery!=VFCC_TERMINAL_REPLY)return 0;
    const struct vfcc_reply *r=&outcome->reply;
    if(r->target_result || r->error!=VFCC_ERROR_OK || r->epoch!=VFCC_EPOCH_VERIFIED ||
       r->proof!=VFCC_PROOF_PLATFORM_RESET || !r->transaction_id ||
       !r->wire_result_present || r->wire_result || r->local_mute_result)return 0;
    switch(outcome->operation) {
    case VFCC_MUTE:return r->companion_muted==1;
    case VFCC_UNMUTE:return r->companion_muted==0 && r->source!=VFCC_SOURCE_UNKNOWN;
    case VFCC_SELECT_AUX:return r->companion_muted==1 && r->source==VFCC_SOURCE_AUX;
    case VFCC_SELECT_FIBER:return r->companion_muted==1 && r->source==VFCC_SOURCE_FIBER;
    default:return 0;
    }
}
