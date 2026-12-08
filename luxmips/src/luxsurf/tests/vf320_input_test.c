/* SPDX-License-Identifier: MIT */
/* luxsurf: laptop test of the vf320 surface's input-device handling (nsfb/vf320.c). The file is
 * included whole; opendir/readdir/open/read/ioctl/close are redirected to a table of fake evdev
 * devices backed by real nonblocking pipes, so poll() works as on the projector. Checks that a
 * device that goes away (read fails with ENODEV) leads to one rescan that closes every old
 * descriptor and reopens the devices still present: no descriptor may leak. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/input.h>

#define NFAKE 3
static struct fake {
	int present;		/* listed in /dev/input and openable */
	int gone;		/* reads fail with ENODEV (the device was unplugged) */
	int r[8], w[8], nfd;	/* every pipe handed out for this device */
	int open[8];		/* the read end has not been closed yet */
} fake[NFAKE];
static DIR *real_dir;
static struct dirent fake_de;
static int fake_next;

static DIR *t_opendir(const char *name)
{
	(void)name;
	fake_next = 0;
	real_dir = opendir("/");	/* any valid DIR for closedir() */
	return real_dir;
}

static struct dirent *t_readdir(DIR *d)
{
	(void)d;
	while (fake_next < NFAKE && !fake[fake_next].present)
		fake_next++;
	if (fake_next >= NFAKE)
		return NULL;
	snprintf(fake_de.d_name, sizeof(fake_de.d_name), "event%d", fake_next++);
	return &fake_de;
}

static int t_open(const char *path, int flags, ...)
{
	int i, p[2];

	if (sscanf(path, "/dev/input/event%d", &i) != 1)
		return open(path, flags);
	if (i < 0 || i >= NFAKE || !fake[i].present || fake[i].nfd >= 8 || pipe2(p, O_NONBLOCK | O_CLOEXEC))
		return -1;
	fake[i].r[fake[i].nfd] = p[0];
	fake[i].open[fake[i].nfd] = 1;
	fake[i].w[fake[i].nfd++] = p[1];
	return p[0];
}

/* the device whose open read end is fd; *slot = which of its pipes */
static struct fake *fake_slot(int fd, int *slot)
{
	for (int i = 0; i < NFAKE; i++)
		for (int k = 0; k < fake[i].nfd; k++)
			if (fake[i].open[k] && fake[i].r[k] == fd) {
				*slot = k;
				return &fake[i];
			}
	return NULL;
}

static struct fake *fake_of(int fd)
{
	int k;

	return fake_slot(fd, &k);
}

static int t_close(int fd)
{
	int k;
	struct fake *f = fake_slot(fd, &k);

	if (f) {
		f->open[k] = 0;
		close(f->w[k]);
	}
	return close(fd);
}

static ssize_t t_read(int fd, void *buf, size_t n)
{
	struct fake *f = fake_of(fd);

	if (f && f->gone) {
		errno = ENODEV;
		return -1;
	}
	return read(fd, buf, n);
}

/* every fake device is a keyboard */
static int t_ioctl(int fd, unsigned long req, ...)
{
	va_list ap;
	unsigned char *bits;
	unsigned size = _IOC_SIZE(req);

	va_start(ap, req);
	bits = va_arg(ap, unsigned char *);
	va_end(ap);
	if (!fake_of(fd))
		return -1;
	if (_IOC_TYPE(req) != 'E')
		return -1;
	memset(bits, 0, size);
	if (_IOC_NR(req) == _IOC_NR(EVIOCGBIT(0, 0)))
		bits[EV_KEY / 8] |= 1 << (EV_KEY % 8);
	else if (_IOC_NR(req) == _IOC_NR(EVIOCGBIT(EV_KEY, 0)))
		bits[KEY_A / 8] |= 1 << (KEY_A % 8);
	else if (_IOC_NR(req) == _IOC_NR(EVIOCGNAME(0)))
		snprintf((char *)bits, size, "fake keyboard");
	return 0;
}

#define opendir t_opendir
#define readdir t_readdir
#define open t_open
#define read t_read
#define ioctl t_ioctl
#define close t_close
#include "../nsfb/vf320.c"
#undef opendir
#undef readdir
#undef open
#undef read
#undef ioctl
#undef close

/* libnsfb functions vf320.c refers to; not used by the input path */
bool select_plotters(nsfb_t *nsfb) { (void)nsfb; return true; }
bool nsfb_cursor_plot(nsfb_t *nsfb, struct nsfb_cursor_s *c) { (void)nsfb; (void)c; return true; }
bool nsfb_cursor_clear(nsfb_t *nsfb, struct nsfb_cursor_s *c) { (void)nsfb; (void)c; return true; }
bool nsfb_plot_bbox_intersect(const nsfb_bbox_t *a, const nsfb_bbox_t *b) { (void)a; (void)b; return false; }
void _nsfb_register_surface(const enum nsfb_type_e type, const nsfb_surface_rtns_t *rtns, const char *name)
{
	(void)type; (void)rtns; (void)name;
}

static int open_fake_fds(void)
{
	int n = 0;

	for (int i = 0; i < NFAKE; i++)
		for (int k = 0; k < fake[i].nfd; k++)
			n += fake[i].open[k];
	return n;
}

static int failures;

static void expect(const char *what, int got, int want)
{
	printf("%s %s: %d (want %d)\n", got == want ? "ok  " : "FAIL", what, got, want);
	failures += got != want;
}

int main(void)
{
	struct vf *v = calloc(1, sizeof(*v));	/* vf_finalise() frees it */
	nsfb_t nsfb = { .surface_priv = v };
	nsfb_event_t ev;

	if (!v)
		return 2;
	v->fbfd = v->ino = -1;
	setvbuf(stdout, NULL, _IOLBF, 0);

	for (int i = 0; i < NFAKE; i++)
		fake[i].present = 1;
	dev_scan(v);
	expect("devices after the first scan", v->ndev, 3);
	expect("descriptors open", open_fake_fds(), 3);

	/* a key on device 0 arrives as a key event */
	struct input_event ie[2] = { { .type = EV_KEY, .code = KEY_A, .value = 1 }, { .type = EV_SYN } };
	if (write(fake[0].w[0], ie, sizeof(ie)) != (ssize_t)sizeof(ie))
		return 2;
	expect("key event read", vf_input(&nsfb, &ev, 0) && ev.type == NSFB_EVENT_KEY_DOWN, 1);

	/* device 1 is unplugged: poll reports it, its read fails, the others stay */
	fake[1].gone = 1;
	fake[1].present = 0;
	if (write(fake[1].w[0], "x", 1) != 1)
		return 2;
	vf_input(&nsfb, &ev, 0);
	expect("devices after the removal", v->ndev, 2);
	expect("descriptors open after the removal", open_fake_fds(), 2);

	/* and a second removal */
	fake[2].gone = 1;
	fake[2].present = 0;
	if (write(fake[2].w[1], "x", 1) != 1)
		return 2;
	vf_input(&nsfb, &ev, 0);
	expect("devices after the second removal", v->ndev, 1);
	expect("descriptors open after the second removal", open_fake_fds(), 1);

	vf_finalise(&nsfb);
	expect("descriptors open after finalise", open_fake_fds(), 0);
	printf("%s\n", failures ? "vf320 input test: FAILED" : "vf320 input test: all passed");
	return failures != 0;
}
