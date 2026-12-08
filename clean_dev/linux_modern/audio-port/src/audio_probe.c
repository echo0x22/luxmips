/* SPDX-License-Identifier: GPL-2.0-only */
/* Target-only bounded ALSA smoke test; no UART, networking or /dev/mem. */
#define _POSIX_C_SOURCE 200809L
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <sound/asound.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "vfaudio_hw.h"

static volatile sig_atomic_t interrupted;
static void stop(int sig) { (void)sig; interrupted = 1; }
static uint64_t milliseconds(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec*1000 + (uint64_t)t.tv_nsec/1000000;
}
static int control(int fd, const char *name, long *value, int write_it)
{
    struct snd_ctl_elem_value e;
    memset(&e,0,sizeof(e)); e.id.iface=SNDRV_CTL_ELEM_IFACE_MIXER;
    snprintf((char *)e.id.name,sizeof(e.id.name),"%s",name);
    if (write_it) e.value.integer.value[0]=*value;
    if (ioctl(fd,write_it?SNDRV_CTL_IOCTL_ELEM_WRITE:SNDRV_CTL_IOCTL_ELEM_READ,&e))
        return -1;
    if (!write_it) *value=e.value.integer.value[0];
    return 0;
}
static void mask(struct snd_pcm_hw_params *p, int key, unsigned value)
{
    struct snd_mask *m=&p->masks[key-SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m,0,sizeof(*m)); m->bits[value/32]=1u<<(value%32);
}
static void interval(struct snd_pcm_hw_params *p, int key, unsigned value)
{
    struct snd_interval *i=&p->intervals[key-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    i->min=i->max=value; i->integer=1;
}
static int configure(int fd)
{
    struct snd_pcm_hw_params p;
    struct snd_pcm_sw_params sw;
    memset(&p,0,sizeof(p));
    for (unsigned i=0;i<sizeof(p.masks)/sizeof(p.masks[0]);i++)
        memset(&p.masks[i],0xff,sizeof(p.masks[i]));
    for (unsigned i=0;i<sizeof(p.intervals)/sizeof(p.intervals[0]);i++)
        p.intervals[i].max=UINT_MAX;
    mask(&p,SNDRV_PCM_HW_PARAM_ACCESS,SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask(&p,SNDRV_PCM_HW_PARAM_FORMAT,SNDRV_PCM_FORMAT_S16_LE);
    mask(&p,SNDRV_PCM_HW_PARAM_SUBFORMAT,SNDRV_PCM_SUBFORMAT_STD);
    interval(&p,SNDRV_PCM_HW_PARAM_SAMPLE_BITS,16);
    interval(&p,SNDRV_PCM_HW_PARAM_FRAME_BITS,32);
    interval(&p,SNDRV_PCM_HW_PARAM_CHANNELS,2);
    interval(&p,SNDRV_PCM_HW_PARAM_RATE,48000);
    interval(&p,SNDRV_PCM_HW_PARAM_PERIOD_SIZE,256);
    interval(&p,SNDRV_PCM_HW_PARAM_PERIOD_BYTES,1024);
    interval(&p,SNDRV_PCM_HW_PARAM_PERIODS,4);
    interval(&p,SNDRV_PCM_HW_PARAM_BUFFER_SIZE,1024);
    interval(&p,SNDRV_PCM_HW_PARAM_BUFFER_BYTES,4096);
    p.rmask=UINT_MAX;
    if (ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,&p)) return -1;
    memset(&sw,0,sizeof(sw));
    sw.period_step=1; sw.avail_min=256; sw.xfer_align=8;
    sw.start_threshold=512; sw.stop_threshold=1024; sw.boundary=1024;
    while (sw.boundary <= ((unsigned long)LONG_MAX-1024)/2) sw.boundary*=2;
    if (ioctl(fd,SNDRV_PCM_IOCTL_SW_PARAMS,&sw)) return -1;
    return ioctl(fd,SNDRV_PCM_IOCTL_PREPARE);
}
struct drain_observation {
    struct snd_pcm_status status;
    int valid, saw_draining, initial_errno;
};
static int read_status(int fd, struct drain_observation *observation)
{
    struct snd_pcm_status status;
    memset(&status,0,sizeof(status));
    if (ioctl(fd,SNDRV_PCM_IOCTL_STATUS,&status)) return -1;
    observation->status=status;
    observation->valid=1;
    return 0;
}
static int drain_pcm(int fd, unsigned frames, uint64_t deadline,
                     struct drain_observation *observation)
{
    memset(observation,0,sizeof(*observation));
    if (read_status(fd,observation)) return -1;
    if (observation->status.state==SNDRV_PCM_STATE_XRUN) {errno=EPIPE;return -1;}
    if (observation->status.state!=SNDRV_PCM_STATE_RUNNING) {errno=EBADFD;return -1;}
    if (observation->status.appl_ptr!=frames || observation->status.hw_ptr>=frames) {
        errno=EIO;return -1;
    }
    /* O_NONBLOCK DRAIN returns EAGAIN even after SETUP. Repeating DRAIN can
     * return EPIPE for normal completion, or silently turn XRUN into SETUP.
     * Initiate it once, then observe state/pointers without reissuing it. */
    if (interrupted || milliseconds()>=deadline) {errno=ETIMEDOUT;return -1;}
    if (ioctl(fd,SNDRV_PCM_IOCTL_DRAIN)) {
        observation->initial_errno=errno;
        if (errno!=EAGAIN && errno!=EPIPE && errno!=EINTR) return -1;
    }
    while (!interrupted && milliseconds()<deadline) {
        if (read_status(fd,observation)) {
            if (errno==EINTR) continue;
            return -1;
        }
        struct snd_pcm_status *status=&observation->status;
        if (status->state==SNDRV_PCM_STATE_XRUN) {errno=EPIPE;return -1;}
        if (status->state==SNDRV_PCM_STATE_SETUP) {
            /* Without a DRAINING witness, initial XRUN->SETUP is ambiguous.
             * Never pass that case merely because all counters happen to match. */
            if (!observation->saw_draining) {errno=EPROTO;return -1;}
            if (status->hw_ptr!=frames || status->appl_ptr!=frames) {errno=EIO;return -1;}
            return 0;
        }
        if (status->state!=SNDRV_PCM_STATE_DRAINING) {errno=EBADFD;return -1;}
        observation->saw_draining=1;
        if (status->appl_ptr!=frames || status->hw_ptr>frames) {errno=EIO;return -1;}
        /* Stay well below snd-vf320's 10 ms stalled-DMA bound for a partial tail. */
        struct timespec delay={.tv_nsec=1000000};
        (void)nanosleep(&delay,NULL);
    }
    errno=interrupted ? EINTR : ETIMEDOUT;
    return -1;
}
static int16_t sample(unsigned frame)
{
    unsigned phase=(frame*997u)%48000u;
    /* Input is pre-scaled for snd-vf320's compulsory /256 limiter.
     * Actual DMA triangle amplitude remains <=127; no bypass path exists. */
    int value=phase<24000 ? (int)(phase*254u/24000u)-127 :
                          127-(int)((phase-24000)*254u/24000u);
    return (int16_t)(value*256);
}
static int selftest(void)
{
    for (unsigned i=0;i<12000;i++) {
        int out=vf_audio_limit(sample(i),100,1);
        if (out < -127 || out > 127) return 1;
    }
    puts("probe waveform after compulsory driver limiter: <=127, 997Hz, 250ms");
    return 0;
}
int main(int argc, char **argv)
{
    struct snd_ctl_card_info info;
    struct utsname uts;
    long volume=0, enabled=0, zero=0, full=100;
    int ctl=-1, pcm=-1, result=1, changed=0;
    unsigned written=0;
    struct drain_observation drain={0};
    const char *stage="inspect";
    uint64_t deadline;
    int quiet;
    if (argc!=2 || (strcmp(argv[1],"--inspect") && strcmp(argv[1],"--silence") &&
                    strcmp(argv[1],"--quiet") && strcmp(argv[1],"--selftest"))) {
        fprintf(stderr,"usage: vf-audio-probe --inspect|--silence|--quiet|--selftest\n");
        return 2;
    }
    if (!strcmp(argv[1],"--selftest")) return selftest();
    if (uname(&uts) || (strcmp(uts.release,"7.4.0-rc2-vf320-audio1") &&
                       strcmp(uts.release,"7.4.0-rc2-vf320-audio1-uart1"))) {
        fprintf(stderr,"requires matching audio1 kernel\n"); return 2;
    }
    ctl=open("/dev/snd/controlC0",O_RDWR|O_CLOEXEC);
    if (ctl<0 || ioctl(ctl,SNDRV_CTL_IOCTL_CARD_INFO,&info)) goto out;
    if (strcmp((const char *)info.id,"VF320") || strcmp((const char *)info.driver,"snd-vf320")) {
        fprintf(stderr,"card0 is not snd-vf320; no changes\n"); goto out;
    }
    if (control(ctl,"PCM Playback Volume",&volume,0) ||
        control(ctl,"PCM Playback Switch",&enabled,0)) goto out;
    printf("card=VF320 volume=%ld switch=%ld\n",volume,enabled);
    if (!strcmp(argv[1],"--inspect")) {result=0;goto out;}
    quiet=!strcmp(argv[1],"--quiet");
    signal(SIGINT,stop);signal(SIGTERM,stop);signal(SIGALRM,stop);
    alarm(2); deadline=milliseconds()+1500;
    changed=1;
    if (control(ctl,"PCM Playback Switch",&zero,1) ||
        control(ctl,"PCM Playback Volume",&full,1)) goto out;
    pcm=open("/dev/snd/pcmC0D0p",O_WRONLY|O_NONBLOCK|O_CLOEXEC);
    stage="configure";
    if (pcm<0 || configure(pcm)) goto out;
    if (quiet) {long one=1;if(control(ctl,"PCM Playback Switch",&one,1))goto out;}
    stage="write";
    while (written<12000 && !interrupted && milliseconds()<deadline) {
        int16_t buf[512];
        unsigned n=12000-written<256 ? 12000-written : 256;
        struct snd_xferi x={.buf=buf,.frames=n};
        for (unsigned i=0;i<n;i++) buf[i*2]=buf[i*2+1]=quiet?sample(written+i):0;
        int rc=ioctl(pcm,SNDRV_PCM_IOCTL_WRITEI_FRAMES,&x);
        if (rc<0 && errno!=EAGAIN && errno!=EINTR) goto out;
        if (rc==0) {
            if (x.result<0 || (unsigned long)x.result>n || (x.result&7)) {errno=EIO;goto out;}
            written+=(unsigned)x.result;
        }
        if (rc<0 || !x.result) {
            struct pollfd p={pcm,POLLOUT,0};
            if (poll(&p,1,50)<0 && errno!=EINTR) goto out;
        }
    }
    if (written!=12000) {errno=ETIMEDOUT;goto out;}
    stage="drain";
    if (!drain_pcm(pcm,written,deadline,&drain)) result=0;
out:
    if (result && errno) perror("vf-audio-probe");
    if (changed && drain.valid)
        printf("drain state=%d hw_ptr=%lu appl_ptr=%lu observed_draining=%d initial_errno=%d\n",
               drain.status.state,(unsigned long)drain.status.hw_ptr,
               (unsigned long)drain.status.appl_ptr,drain.saw_draining,drain.initial_errno);
    if (pcm>=0) { (void)ioctl(pcm,SNDRV_PCM_IOCTL_DROP); close(pcm); }
    if (changed) {
        if (control(ctl,"PCM Playback Switch",&zero,1)) result=1;
        if (control(ctl,"PCM Playback Volume",&volume,1)) result=1;
    }
    if (ctl>=0) close(ctl);
    if (changed) printf("frames=%u result=%d stage=%s; PCM closed, Playback Switch off\n",written,result,stage);
    return result;
}
