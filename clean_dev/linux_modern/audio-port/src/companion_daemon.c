/* vf-companiond: checks the platform (root, an audio1 kernel release, the serial1 device-tree
 * alias, no other ttyS1 opener) before it takes ttyS1 and runs the control server. */
#define _GNU_SOURCE
#include "vfcompanion_owner.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/serial.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#define RUNTIME "/run/vf320-companion"
#define UART "/dev/ttyS1"
static int read_small(const char *path, char *buffer, size_t capacity)
{
    int fd=open(path,O_RDONLY | O_CLOEXEC);
    if (fd<0) return -errno;
    ssize_t n=read(fd,buffer,capacity);
    int result=n<0 ? -errno : n==(ssize_t)capacity ? -EOVERFLOW : (int)n;
    if (result>=0) buffer[result]=0;
    close(fd);return result;
}
static int platform_identity(dev_t *device)
{
    struct utsname uts;
    struct stat st;
    char alias[256], path[512], bytes[512];
    uint32_t reg[2];
    if (geteuid()!=0) return -EPERM;
    if (uname(&uts)) return -errno;
    if (strcmp(uts.release,"7.4.0-rc2-vf320-audio1") &&
        strcmp(uts.release,"7.4.0-rc2-vf320-audio1-uart1")) return -ENODEV;
    int n=read_small("/sys/firmware/devicetree/base/aliases/serial1",alias,sizeof(alias)-1);
    if (n<2 || alias[0]!='/' || alias[n-1] || strstr(alias,"..")) return -ENODEV;
    if (snprintf(path,sizeof(path),"/sys/firmware/devicetree/base%s/reg",alias)>=(int)sizeof(path)) return -ENAMETOOLONG;
    n=read_small(path,bytes,sizeof(bytes)-1);
    if (n!=8) return -ENODEV;
    memcpy(reg,bytes,8);
    if (ntohl(reg[0])!=0x18818600 || ntohl(reg[1])!=12) return -ENODEV;
    if (lstat(UART,&st)) return -errno;
    if (!S_ISCHR(st.st_mode) || major(st.st_rdev)!=4 || minor(st.st_rdev)!=65) return -ENODEV;
    *device=st.st_rdev;
    FILE *stream=fopen("/proc/consoles","re");
    if (!stream) return -errno;
    while (fgets(bytes,sizeof(bytes),stream)) {
        if (!strncmp(bytes,"ttyS1",5) && isspace((unsigned char)bytes[5])) {
            fclose(stream);return -EBUSY;
        }
    }
    int error=ferror(stream) ? -EIO : 0;
    fclose(stream);return error;
}
static int other_openers(dev_t device, int own_fd)
{
    DIR *processes=opendir("/proc");
    struct dirent *entry;
    unsigned pids=0, descriptors=0;
    int result=0;
    if (!processes) return -errno;
    while ((entry=readdir(processes))) {
        char *end;
        long pid=strtol(entry->d_name,&end,10);
        if (*end || pid<=0) continue;
        if (++pids>8192) {result=-E2BIG;break;}
        char path[128];
        snprintf(path,sizeof(path),"/proc/%ld/fd",pid);
        DIR *fds=opendir(path);
        if (!fds) {if(errno==ENOENT)continue;result=-errno;break;}
        struct dirent *descriptor;
        while ((descriptor=readdir(fds))) {
            struct stat st;
            long number=strtol(descriptor->d_name,&end,10);
            if (*end || number<0) continue;
            if (++descriptors>65536) {result=-E2BIG;break;}
            if (pid==getpid() && number==own_fd) continue;
            if (fstatat(dirfd(fds),descriptor->d_name,&st,0)) {
                if (errno==ENOENT) continue;
                result=-errno;break;
            }
            if (S_ISCHR(st.st_mode) && st.st_rdev==device) {result=-EBUSY;break;}
        }
        closedir(fds);
        if (result) break;
    }
    closedir(processes);return result;
}
int main(int argc, char **argv)
{
    if (argc!=2 || (strcmp(argv[1],"--foreground") && strcmp(argv[1],"--audit"))) {
        fprintf(stderr,"usage: vf-companiond --audit|--foreground\n"
            "audio1 ttyS1 owner; startup epoch unresolved, wire control disabled\n");
        return argc==2 && !strcmp(argv[1],"--help") ? 0 : 2;
    }
    dev_t device=0;
    int runtime=-1, lock=-1, fd=-1, exclusive=0;
    int result=platform_identity(&device);
    const char *phase="platform-identity";
    if (!result) {phase="existing-openers";result=other_openers(device,-1);}
    if (!strcmp(argv[1],"--audit")) {
        printf("{\"result\":%d,\"phase\":\"%s\",\"tty\":\"ttyS1\","
            "\"physical\":\"0x18818600\",\"epoch\":\"unresolved-hardware-epoch\","
            "\"tty_opened\":false,\"wire_tx_bytes\":0}\n",result,phase);
        return !!result;
    }
    if (result) goto done;
    phase="runtime-lock";
    runtime=vfco_open_runtime(RUNTIME);
    if (runtime<0) {result=runtime;goto done;}
    lock=vfco_lock_runtime(runtime);
    if (lock<0) {result=lock;goto done;}
    phase="exclusive-uart";
    fd=open(UART,O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd<0) {result=-errno;goto done;}
    if (ioctl(fd,TIOCEXCL)) {result=-errno;goto done;}
    exclusive=1;
    struct stat st;
    struct serial_struct serial={0};
    if (fstat(fd,&st) || ioctl(fd,TIOCGSERIAL,&serial)) {result=-errno;goto done;}
    if (!S_ISCHR(st.st_mode) || st.st_rdev!=device || serial.line!=1 ||
        serial.io_type!=SERIAL_IO_MEM || (uintptr_t)serial.iomem_base!=0x18818600 ||
        serial.iomem_reg_shift!=0) {result=-ENODEV;goto done;}
    result=other_openers(device,fd);
    if (result) goto done;
    phase="uart-115200-8n1";
    result=vfco_configure_uart(fd);
    if (result) goto done;
    phase="owner-server";
    const struct vfco_server_config config={
        .uart_fd=fd,.runtime_fd=runtime,.fresh_hardware_epoch=0,.allowed_uid=0,
        .socket_path=RUNTIME "/control.sock",.local_mute=vfco_alsa_mute,
    };
    /* No verified hardware reset/ordered barrier is known. Production remains
     * passive, with no flag/token/reopen path that could assert freshness. */
    result=vfco_server_run(&config);
done:
    if (fd>=0) {
        (void)vfco_alsa_mute(NULL);
        if (exclusive) (void)ioctl(fd,TIOCNXCL);
        close(fd);
    }
    if (lock>=0) close(lock);
    if (runtime>=0) close(runtime);
    if (result) fprintf(stderr,"vf-companiond: %s failed (%d); epoch not established\n",phase,result);
    return !!result;
}
