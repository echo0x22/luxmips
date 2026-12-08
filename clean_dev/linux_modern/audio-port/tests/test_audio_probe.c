/* Execute the real probe against a bounded fake ALSA syscall boundary.
 * No device node is opened. States model the exact mainline drain contract. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>
int fake_ioctl(int,unsigned long,...);
int fake_open(const char *,int,...);
int fake_close(int);
int fake_uname(struct utsname *);
int fake_clock_gettime(clockid_t,struct timespec *);
int fake_nanosleep(const struct timespec *,struct timespec *);
int fake_poll(struct pollfd *,nfds_t,int);
unsigned fake_alarm(unsigned);
#define main probe_main
#define ioctl fake_ioctl
#define open fake_open
#define close fake_close
#define uname fake_uname
#define clock_gettime fake_clock_gettime
#define nanosleep fake_nanosleep
#define poll fake_poll
#define alarm fake_alarm
#include "../src/audio_probe.c"
#undef main
#undef ioctl
#undef open
#undef close
#undef uname
#undef clock_gettime
#undef nanosleep
#undef poll
#undef alarm

enum scenario { NORMAL, INITIAL_XRUN, XRUN_RACE, DRAIN_XRUN, SHORT_SETUP, STALLED, STATUS_ERROR };
static enum scenario scenario;
static unsigned submitted,drains,status_reads,after_reads,drop_calls,closed,max_sleep;
static uint64_t fake_ms;
static int playback_switch,state;
static const char *fake_release="7.4.0-rc2-vf320-audio1";
static unsigned opens;
int fake_open(const char *path,int flags,...)
{
    (void)flags;
    opens++;
    if(!strcmp(path,"/dev/snd/controlC0"))return 100;
    assert(!strcmp(path,"/dev/snd/pcmC0D0p"));return 101;
}
int fake_close(int fd){assert(fd==100 || fd==101);closed++;return 0;}
int fake_uname(struct utsname *uts){memset(uts,0,sizeof(*uts));strcpy(uts->release,fake_release);return 0;}
unsigned fake_alarm(unsigned seconds){(void)seconds;return 0;}
int fake_clock_gettime(clockid_t id,struct timespec *t)
{
    assert(id==CLOCK_MONOTONIC);t->tv_sec=(time_t)(fake_ms/1000);t->tv_nsec=(long)(fake_ms%1000)*1000000;return 0;
}
int fake_nanosleep(const struct timespec *delay,struct timespec *remaining)
{
    (void)remaining;unsigned ms=(unsigned)(delay->tv_sec*1000+(delay->tv_nsec+999999)/1000000);
    if(ms>max_sleep)max_sleep=ms;
    fake_ms+=ms;return 0;
}
int fake_poll(struct pollfd *fds,nfds_t n,int timeout){(void)fds;(void)n;fake_ms+=(unsigned)timeout;return 0;}
int fake_ioctl(int fd,unsigned long request,...)
{
    void *argument=NULL;
    if(request!=SNDRV_PCM_IOCTL_DRAIN && request!=SNDRV_PCM_IOCTL_DROP && request!=SNDRV_PCM_IOCTL_PREPARE){
        va_list args;va_start(args,request);argument=va_arg(args,void *);va_end(args);
    }
    if(fd==100){
        if(request==SNDRV_CTL_IOCTL_CARD_INFO){
            struct snd_ctl_card_info *info=argument;memset(info,0,sizeof(*info));
            strcpy((char *)info->id,"VF320");strcpy((char *)info->driver,"snd-vf320");return 0;
        }
        assert(request==SNDRV_CTL_IOCTL_ELEM_READ || request==SNDRV_CTL_IOCTL_ELEM_WRITE);
        struct snd_ctl_elem_value *value=argument;
        if(!strcmp((char *)value->id.name,"PCM Playback Switch")){
            if(request==SNDRV_CTL_IOCTL_ELEM_READ)value->value.integer.value[0]=playback_switch;
            else playback_switch=(int)value->value.integer.value[0];
        }else{
            assert(!strcmp((char *)value->id.name,"PCM Playback Volume"));
            if(request==SNDRV_CTL_IOCTL_ELEM_READ)value->value.integer.value[0]=100;
        }
        return 0;
    }
    assert(fd==101);
    if(request==SNDRV_PCM_IOCTL_HW_PARAMS || request==SNDRV_PCM_IOCTL_SW_PARAMS)return 0;
    if(request==SNDRV_PCM_IOCTL_PREPARE){state=SNDRV_PCM_STATE_PREPARED;return 0;}
    if(request==SNDRV_PCM_IOCTL_DROP){drop_calls++;state=SNDRV_PCM_STATE_SETUP;return 0;}
    if(request==SNDRV_PCM_IOCTL_WRITEI_FRAMES){
        struct snd_xferi *x=argument;
        for(unsigned i=0;i<x->frames*2;i++)assert(((int16_t *)x->buf)[i]==0);
        submitted+=(unsigned)x->frames;x->result=(snd_pcm_sframes_t)x->frames;
        if(submitted>=512)state=SNDRV_PCM_STATE_RUNNING;
        return 0;
    }
    if(request==SNDRV_PCM_IOCTL_DRAIN){
        drains++;
        if(scenario==INITIAL_XRUN || scenario==XRUN_RACE){state=SNDRV_PCM_STATE_SETUP;errno=EAGAIN;return -1;}
        if(drains==1){state=SNDRV_PCM_STATE_DRAINING;errno=EAGAIN;return -1;}
        /* Actual ALSA update_state: empty DRAINING -> SETUP, return -EPIPE. */
        state=SNDRV_PCM_STATE_SETUP;errno=EPIPE;return -1;
    }
    assert(request==SNDRV_PCM_IOCTL_STATUS);
    struct snd_pcm_status *status=argument;memset(status,0,sizeof(*status));status_reads++;
    status->appl_ptr=submitted;
    if(!drains){
        status->state=scenario==INITIAL_XRUN ? SNDRV_PCM_STATE_XRUN : state;
        status->hw_ptr=scenario==INITIAL_XRUN ? submitted : submitted-768;
        return 0;
    }
    after_reads++;
    if(scenario==STATUS_ERROR){errno=EIO;return -1;}
    if(scenario==XRUN_RACE){status->state=state;status->hw_ptr=submitted;return 0;}
    if(after_reads==1 || scenario==STALLED){status->state=SNDRV_PCM_STATE_DRAINING;status->hw_ptr=submitted-200;return 0;}
    status->state=scenario==DRAIN_XRUN ? SNDRV_PCM_STATE_XRUN : SNDRV_PCM_STATE_SETUP;
    status->hw_ptr=submitted-(scenario==SHORT_SETUP ? 8 : 0);
    return 0;
}
static void run(enum scenario which,int expected)
{
    scenario=which;submitted=drains=status_reads=after_reads=drop_calls=closed=max_sleep=0;
    fake_ms=0;state=SNDRV_PCM_STATE_OPEN;playback_switch=0;interrupted=0;errno=0;
    char *arguments[]={"vf-audio-probe","--silence",NULL};
    int result=probe_main(2,arguments);
    assert(result==expected);
    assert(submitted==12000 && !playback_switch && drop_calls==1 && closed==2);
    assert(drains==(which==INITIAL_XRUN ? 0u : 1u));
    assert(max_sleep<=1);
    if(which==STALLED)assert(fake_ms>=1500 && fake_ms<=1501);
}
int main(void)
{
    fake_release="7.4.0-rc2-vf320-audio1-uart1";
    run(NORMAL,0);
    const char *bad[]={"", "7.4.0-rc2-vf320-audio", "7.4.0-rc2-vf320-audio1-uart2",
                      "7.4.0-rc2-vf320-audio1-extra", "7.4.0-rc2-vf320-audio1-uart1-extra"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){
        fake_release=bad[i];opens=0;
        char *args[]={"probe","--inspect",NULL};
        assert(probe_main(2,args)==2 && opens==0);
    }
    fake_release="7.4.0-rc2-vf320-audio1";
    run(NORMAL,0);
    run(INITIAL_XRUN,1);
    run(XRUN_RACE,1);
    run(DRAIN_XRUN,1);
    run(SHORT_SETUP,1);
    run(STALLED,1);
    run(STATUS_ERROR,1);
    puts("probe normal drain, XRUN/race rejection, exact pointers, deadline and cleanup: PASS");
    return 0;
}
