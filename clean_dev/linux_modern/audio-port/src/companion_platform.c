/* Platform side of vf-companiond: the private runtime directory and its lock file, raw
 * termios on ttyS1, and the local mute through the ALSA "PCM Playback Switch". */
#define _GNU_SOURCE
#include "vfcompanion_owner.h"
#include <errno.h>
#include <fcntl.h>
#include <sound/asound.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>

int vfco_open_runtime(const char *path)
{
    struct stat st;
    if (mkdir(path, 0700) && errno != EEXIST) return -errno;
    int fd = open(path, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -errno;
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 0777) != 0700) {
        close(fd); return -EPERM;
    }
    return fd;
}
int vfco_lock_runtime(int directory_fd)
{
    struct stat st;
    int fd = openat(directory_fd, "owner.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -errno;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 0777) != 0600) {
        close(fd); return -EPERM;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) {int error=-errno;close(fd);return error;}
    return fd;
}
int vfco_configure_uart(int fd)
{
    struct termios term, actual;
    if (tcgetattr(fd, &term)) return -errno;
    /* Never transition through B0 and never issue modem-control ioctls. */
    if (cfgetospeed(&term) == B0) return -EINVAL;
    cfmakeraw(&term);
    term.c_iflag = 0; /* cfmakeraw may retain IXOFF/IXANY/IUTF8 from old owners. */
    term.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS | HUPCL);
    term.c_cflag |= CS8 | CLOCAL | CREAD;
    term.c_cc[VMIN] = 1; term.c_cc[VTIME] = 0;
    if (cfsetispeed(&term, B115200) || cfsetospeed(&term, B115200) ||
        tcsetattr(fd, TCSANOW, &term) || tcgetattr(fd, &actual)) return -errno;
    if (cfgetispeed(&actual) != B115200 || cfgetospeed(&actual) != B115200 ||
        (actual.c_cflag & (CSIZE | PARENB | CSTOPB | CRTSCTS | HUPCL)) != CS8 ||
        (actual.c_cflag & (CLOCAL | CREAD)) != (CLOCAL | CREAD) ||
        actual.c_iflag || actual.c_oflag & OPOST ||
        actual.c_lflag & (ECHO | ECHONL | ICANON | ISIG | IEXTEN) ||
        actual.c_cc[VMIN] != 1 || actual.c_cc[VTIME] != 0) return -EIO;
    return 0;
}
int vfco_alsa_mute(void *unused)
{
    struct utsname uts;
    struct snd_ctl_card_info info;
    struct snd_ctl_elem_value value;
    int result = 0;
    (void)unused;
    if (uname(&uts)) return -errno;
    if (strcmp(uts.release, "7.4.0-rc2-vf320-audio1") &&
        strcmp(uts.release, "7.4.0-rc2-vf320-audio1-uart1")) return -ENODEV;
    int fd = open("/dev/snd/controlC0", O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -errno;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, &info)) {result=-errno;goto done;}
    if (strcmp((char *)info.id, "VF320") || strcmp((char *)info.driver, "snd-vf320")) {
        result=-ENODEV;goto done;
    }
    memset(&value, 0, sizeof(value));
    value.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    snprintf((char *)value.id.name, sizeof(value.id.name), "PCM Playback Switch");
    value.value.integer.value[0] = 0;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &value) ||
        ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &value)) result=-errno;
    else if (value.value.integer.value[0]) result=-EIO;
done:
    close(fd);
    return result;
}
