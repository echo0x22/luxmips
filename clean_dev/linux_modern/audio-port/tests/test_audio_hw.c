/* src/audio_hw.c against an in-memory register file: the configure/start/stop writes and an
 * exhaustive check of the PCM volume and limiter bounds. */
#include "vfaudio_hw.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static unsigned char mmio[0x20000];
static unsigned writes;
static vf_u32 rd(void *ctx, vf_u32 a)
{
    unsigned p = a - VF_AUDIO_SYS;
    (void)ctx; assert(p <= sizeof(mmio)-4 && !(p&3));
    return (vf_u32)mmio[p] | (vf_u32)mmio[p+1]<<8 |
           (vf_u32)mmio[p+2]<<16 | (vf_u32)mmio[p+3]<<24;
}
static void wr(void *ctx, vf_u32 a, vf_u32 v)
{
    unsigned p = a-VF_AUDIO_SYS;
    (void)ctx; assert(p <= sizeof(mmio)-4 && !(p&3));
    for (unsigned j=0;j<4;j++) mmio[p+j]=(unsigned char)(v>>(j*8));
    writes++;
}
static void wh(void *ctx, vf_u32 a, unsigned v)
{
    unsigned p=a-VF_AUDIO_SYS;
    (void)ctx; assert(p <= sizeof(mmio)-2 && !(p&1));
    mmio[p]=(unsigned char)v; mmio[p+1]=(unsigned char)(v>>8); writes++;
}
static void wb(void *ctx, vf_u32 a, unsigned v)
{
    (void)ctx; assert(a-VF_AUDIO_SYS < sizeof(mmio));
    mmio[a-VF_AUDIO_SYS]=(unsigned char)v; writes++;
}
int main(int argc, char **argv)
{
    const struct vf_audio_io io={0,rd,wr,wh,wb};
    assert(!vf_audio_poll_late(VF_AUDIO_FRAMES,9999999));
    assert(vf_audio_poll_late(VF_AUDIO_FRAMES,10000000));
    assert(vf_audio_poll_late(VF_AUDIO_FRAMES,31000000));
    assert(!vf_audio_poll_late(VF_HDMI_AUDIO_FRAMES,31000000));
    assert(!vf_audio_poll_late(VF_HDMI_AUDIO_FRAMES,39999999));
    assert(vf_audio_poll_late(VF_HDMI_AUDIO_FRAMES,40000000));
    vf_u32 fill=argc>1 ? (vf_u32)strtoul(argv[1],0,0) : 0;
    for (unsigned p=0;p<sizeof(mmio);p+=4) wr(0,VF_AUDIO_SYS+p,fill);
    writes=0;
    assert(vf_audio_configure(&io,0x20000001)<0);
    assert(vf_audio_configure(&io,0x20000000)<0);
    assert(vf_audio_configure(&io,0)<0);
    assert(vf_audio_configure(0,0x06200000)<0);
    assert(vf_audio_configure_ring(&io,0x06200000,2048)<0);
    assert(vf_audio_configure_ring(&io,0x1ffff000,VF_HDMI_AUDIO_FRAMES)<0);
    assert(writes==0);
    assert(vf_audio_configure(&io,0x06200000)==0);
    if (argc>1) {
        for (unsigned p=0;p<sizeof(mmio);p+=4) {
            vf_u32 value=rd(0,VF_AUDIO_SYS+p);
            if (value!=fill) printf("%08x %08x\n",VF_AUDIO_SYS+p,value);
        }
        return 0;
    }
    assert(rd(0,VF_AUDIO_SND+0x34)==0x0b110100);
    assert(!vf_audio_configure_ring(&io,0x06200000,VF_HDMI_AUDIO_FRAMES));
    assert(rd(0,VF_AUDIO_SND+0x34)==0x0b110400);
    assert((rd(0,VF_AUDIO_SND+0x5c)&0xffff)==VF_AUDIO_PERIOD);
    assert(rd(0,VF_AUDIO_SYS+0x148)==0x080000c0);
    vf_audio_gain(&io,1);
    assert(mmio[0xa092]==255 && mmio[0xa098]==1);
    vf_audio_start(&io);
    assert(rd(0,VF_AUDIO_SND+4)==0x00010303);
    assert((rd(0,VF_AUDIO_SND+8)&0x101)==0);
    vf_audio_stop(&io);
    vf_audio_gain(&io,0);
    assert(!(rd(0,VF_AUDIO_SND+4)&0x10000));
    assert(!mmio[0xa092]);
    for (int s=SHRT_MIN;s<=SHRT_MAX;s++) {
        int prev=0;
        for (unsigned v=0;v<=100;v++) {
            int q=vf_audio_limit((vf_s16)s,v,1);
            assert(q>=-VF_AUDIO_PCM_PEAK && q<=VF_AUDIO_PCM_PEAK);
            assert(q<=0 || s>0); assert(q>=0 || s<0);
            assert(abs(q)>=abs(prev)); prev=q;
            assert(vf_audio_limit((vf_s16)s,v,0)==0);
        }
        assert(vf_audio_limit((vf_s16)s,UINT_MAX,1)==vf_audio_limit((vf_s16)s,100,1));
    }
    puts("audio register model and exhaustive PCM bounds: PASS");
    return 0;
}
