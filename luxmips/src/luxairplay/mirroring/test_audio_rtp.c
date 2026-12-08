/* Exercise upstream RTP with a synthetic negotiated key and the production audio callback.
 * Control pairing and video presentation are covered separately. Loopback namespace only. */
#define main supervisor_main
#include "receiver.c"
#undef main
#include "raop_rtp.h"

int main(void)
{
    unsigned char key[16], iv[16], ct = 8;
    for (int i=0; i<16; i++) { key[i] = i; iv[i] = 16+i; }
    unsigned short spf=480, remote=0, control=0, port=0;
    uint64_t fmt=0x1000000;
    bool screen=true, media_flag=true;
    raop_callbacks_t cb={.audio_process=audio, .audio_flush=audio_flush};
    ntp_global_init();
    logger_t *log=logger_init();
    logger_set_level(log, LOGGER_ERR);
    timing_protocol_t timing=TP_NONE;
    raop_ntp_t *ntp=raop_ntp_init(log,&cb,"127.0.0.1",4,0,&timing);
    raop_rtp_t *rtp=raop_rtp_init(log,&cb,ntp,"127.0.0.1",4,key,iv);
    if (!rtp || !ntp) return 1;
    media=STDOUT_FILENO;
    phase=PLAYING;
    screen_released=1;
    audio_format(NULL,&ct,&spf,&screen,&media_flag,&fmt);
    unsigned rate=44100;
    raop_rtp_start_audio(rtp,&remote,&control,&port,&ct,&rate);
    if (!port || !control) return 1;
    fprintf(stderr,"%u %u\n",control,port);
    for (int c; (c=getchar())!=EOF;) {
        if (c=='m') set_volume(NULL,-144);
        if (c=='v') set_volume(NULL,-6);
        if (c=='f') audio_flush(NULL);
        if (c=='x') { fmt=0x40000; audio_format(NULL,&ct,&spf,&screen,&media_flag,&fmt); }
        if (c=='r') { ct=8; fmt=0x1000000; audio_format(NULL,&ct,&spf,&screen,&media_flag,&fmt); }
        fputc(c,stderr); fflush(stderr);
    }
    raop_rtp_destroy(rtp);
    raop_ntp_destroy(ntp);
    logger_destroy(log);
    end_video(NULL);
    return !!stop;
}
