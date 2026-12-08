/* vf-companionctl: send one operation to vf-companiond and print its JSON reply. Never retries:
 * a lost reply means the command may have run. */
#define _GNU_SOURCE
#include "vfcompanion_client.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc,char **argv)
{
    struct vfcc_endpoint endpoint={.socket_path=VFCC_DEFAULT_SOCKET,.owner_uid=geteuid()};
    struct vfcc_outcome outcome;
    enum vfcc_operation operation;
    uint64_t now=0;
    int argument=1;
    if(argc>=3 && !strcmp(argv[1],"--socket")){endpoint.socket_path=argv[2];argument=3;}
    const char *command=argc==argument+1 ? argv[argument] : "";
    if(vfcc_operation_parse(command,&operation)) {
        fprintf(stderr,"usage: vf-companionctl [--socket PATH] status|local-mute|mute|select-fiber|select-aux|unmute\n");
        return !strcmp(command,"--help") ? 0 : 2;
    }
    int result=vfcc_monotonic_ms(&now);
    if(result){fprintf(stderr,"vf-companionctl: clock error %d\n",result);return 1;}
    result=vfcc_exchange(&endpoint,operation,now+VFCC_TIMEOUT_MAX_MS,&outcome);
    if(result) {
        fprintf(stderr,"vf-companionctl: transport/parse error %d; %s; no automatic retry\n",
                result,outcome.delivery==VFCC_MAY_HAVE_EXECUTED ?
                "completion unknown" : "request not sent");
        return 1;
    }
    fputs(outcome.raw,stdout);
    if(outcome.reply.target_result) {
        fprintf(stderr,"vf-companionctl: owner %s (target result %d); no automatic retry\n",
                vfcc_error_name(outcome.reply.error),outcome.reply.target_result);
        return 1;
    }
    return 0;
}
