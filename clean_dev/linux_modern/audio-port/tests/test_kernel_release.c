/* Execute both production companion release gates; all open attempts stop at
 * the fake boundary. No device, procfs, sysfs or runtime file is touched. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>
static int fake_uname(struct utsname *);
static int fake_open(const char *,int,...);
static uid_t fake_geteuid(void);
#define uname fake_uname
#define open fake_open
#define geteuid fake_geteuid
#define main daemon_main
#include "../src/companion_daemon.c"
#undef main
#include "../src/companion_platform.c"
#undef uname
#undef open
#undef geteuid
static const char *release;
static unsigned opens;
static int uname_error;
static int fake_uname(struct utsname *uts)
{
    if(uname_error){errno=EIO;return -1;}
    memset(uts,0,sizeof(*uts));strcpy(uts->release,release);return 0;
}
static uid_t fake_geteuid(void){return 0;}
static int fake_open(const char *path,int flags,...)
{
    (void)flags;
    assert(!strcmp(path,"/sys/firmware/devicetree/base/aliases/serial1") ||
           !strcmp(path,"/dev/snd/controlC0"));
    opens++;errno=EACCES;return -1;
}
int main(void)
{
    static const struct {const char *release;int allowed;} cases[]={
        {"7.4.0-rc2-vf320-audio1",1}, {"7.4.0-rc2-vf320-audio1-uart1",1},
        {"",0}, {"7.4.0-rc2-vf320-audio",0}, {"7.4.0-rc2-vf320-audio1-uart2",0},
        {"7.4.0-rc2-vf320-audio1-extra",0}, {"7.4.0-rc2-vf320-audio1-uart1-extra",0},
    };
    for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
        dev_t device=0;release=cases[i].release;opens=0;
        assert(platform_identity(&device)==-ENODEV);
        assert(opens==(unsigned)cases[i].allowed);
        opens=0;
        assert(vfco_alsa_mute(NULL)==(cases[i].allowed ? -EACCES : -ENODEV));
        assert(opens==(unsigned)cases[i].allowed);
    }
    uname_error=1;opens=0;dev_t device=0;
    assert(platform_identity(&device)==-EIO && vfco_alsa_mute(NULL)==-EIO && !opens);
    puts("PASS companion exact two-release gates, rejected lookalikes and uname failure; zero real I/O");
    return 0;
}
