/* SPDX-License-Identifier: GPL-2.0-only */
/* luxremote and the screen: what the phone starts, it starts the way LuxMenu would.
 *
 * A VT of our own. To show a photo or run a fallback app for the phone, we switch to a
 * free virtual terminal (VT_OPENQRY) in KD_GRAPHICS and VT_PROCESS mode, exactly as LuxMenu and
 * luxtermd do: whoever had the screen gets its release signal and lets go (LuxMenu turns its
 * plane off and releases its input grabs while it is behind another VT; tty1 is simply hidden).
 * When we are done we switch back and the previous owner redraws itself. The kernel refuses to
 * leave a VT that is VT_AUTO and KD_GRAPHICS, so we leave in VT_PROCESS and acknowledge our own
 * release (luxterm's README, "VT pitfall").
 *
 * A photo closes when another VT owner takes the screen. A fallback app can keep running
 * behind another VT. For uploaded videos, luxplay takes and releases its own VT. LuxRemote
 * supervises that child and handles the phone and physical Home/Back controls.
 *
 * Photo: the phone decodes and scales the picture itself (any format the phone can show) and
 * sends 1280x720 RGB rows; they go straight into the framebuffer (rows bottom-up: the panel is
 * upside down), so nothing on this side decodes images and no frame-sized buffer exists.
 *
 * Now playing: luxplay (ours or one the menu started) has no status interface, so the position
 * is estimated: its start time, its duration (its first log line), and every pause/seek key it
 * can have seen (ours directly, the other input devices read without grabbing). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "lr.h"

#include "../luxpadmap.h"

void (*scr_changed)(void);

static int st = S_NONE, fg;
static int ttyfd = -1, our_vt, prev_vt = 1;
static int fbfd = -1;
static uint32_t *fbm = MAP_FAILED;
static pid_t child;
static int child_out = -1;
static char child_name[64], child_line[512];
static size_t child_len;
static uint32_t photo_since, term_at;
static char what[96];
static int dot_on;			/* the laser dot is drawn over our photo (scr_dot) */

static void changed(void)
{
	if (scr_changed)
		scr_changed();
}

int scr_state(void) { return st; }

const char *scr_what(void)
{
	if (st == S_PHOTO) return "photo";
	if (st == S_APP || st == S_VIDEO) {
		snprintf(what, sizeof(what), "%s:%s", st == S_VIDEO ? "video" : "app", child_name);
		return what;
	}
	return "";
}

/* ---------------------------------------------------------------- /proc */
static int read_file(const char *path, char *buf, size_t cap)
{
	int f = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (f < 0)
		return -1;
	n = read(f, buf, cap - 1);
	close(f);
	if (n < 0)
		return -1;
	buf[n] = 0;
	return (int)n;
}

/* /proc/PID/stat into buf; returns its ')' after the command name (") S PPID ..."), NULL if
 * the process is gone */
static char *proc_stat(pid_t pid, char *buf, size_t cap)
{
	char path[64];

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	return read_file(path, buf, cap) > 0 ? strrchr(buf, ')') : NULL;
}

static pid_t menu_pid(void)		/* 0: no menu */
{
	char buf[32];

	return read_file("/run/luxmenud.pid", buf, sizeof(buf)) > 0 ? (pid_t)atoi(buf) : 0;
}

/* the menu's running app (its child), and any luxplay */
static void proc_scan(pid_t *menu_child, char *mc_comm, size_t cap, pid_t *luxplay)
{
	char buf[512];
	pid_t menu = menu_pid();
	DIR *d;
	struct dirent *de;

	*menu_child = *luxplay = 0;
	if (mc_comm)
		mc_comm[0] = 0;
	d = opendir("/proc");
	while (d && (de = readdir(d))) {
		char *p, comm[32];
		pid_t pid = (pid_t)atoi(de->d_name), pp;

		if (pid <= 0 || !(p = proc_stat(pid, buf, sizeof(buf))))
			continue;
		{
			char *o = strchr(buf, '(');
			size_t n = o ? (size_t)(p - o - 1) : 0;

			snprintf(comm, sizeof(comm), "%.*s", (int)(n < sizeof(comm) - 1 ? n : sizeof(comm) - 1), o ? o + 1 : "");
		}
		pp = (pid_t)atoi(p + 4);		/* ") S PPID" */
		if (!strcmp(comm, "luxplay"))
			*luxplay = pid;
		if (menu && pp == menu && (!*menu_child || strcmp(comm, "sh"))) {
			*menu_child = pid;		/* the app (sh -c execs it), else the sh */
			if (mc_comm)
				snprintf(mc_comm, cap, "%s", comm);
		}
	}
	if (d)
		closedir(d);
}

static int pid_alive(pid_t p)
{
	return p > 0 && !kill(p, 0);
}

/* ---------------------------------------------------------------- VT */
static int active_vt(void)
{
	struct vt_stat vs;
	int t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC), v = -1;

	if (t0 >= 0) {
		if (!ioctl(t0, VT_GETSTATE, &vs))
			v = vs.v_active;
		close(t0);
	}
	return v;
}

static int wait_vt(int n, int ms)
{
	uint32_t t0 = now_ms();

	while (active_vt() != n) {
		if ((int)(now_ms() - t0) > ms)
			return -1;
		usleep(10000);
	}
	return 0;
}

static int fb_mode(void)
{
	struct fb_var_screeninfo v;

	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &v))
		return -1;
	if (v.xres == SW && v.yres == SH && v.bits_per_pixel == 32 && !v.yoffset)
		return 0;
	v.xres = v.xres_virtual = SW;
	v.yres = v.yres_virtual = SH;
	v.xoffset = v.yoffset = 0;
	v.bits_per_pixel = 32;
	v.red = (struct fb_bitfield){ 16, 8, 0 };
	v.green = (struct fb_bitfield){ 8, 8, 0 };
	v.blue = (struct fb_bitfield){ 0, 8, 0 };
	v.transp = (struct fb_bitfield){ 24, 8, 0 };
	v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	return ioctl(fbfd, FBIOPUT_VSCREENINFO, &v);
}

static int fb_map(void)
{
	if (fbm != MAP_FAILED)
		return 0;
	if (fbfd < 0)
		fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || fb_mode() < 0)
		return -1;
	fbm = mmap(NULL, (size_t)SW * SH * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	return fbm == MAP_FAILED ? -1 : 0;
}

static void fb_unmap(void)
{
	if (fbm != MAP_FAILED)
		munmap(fbm, (size_t)SW * SH * 4);
	fbm = MAP_FAILED;
	if (fbfd >= 0)
		close(fbfd);
	fbfd = -1;
}

static void fb_fill(uint32_t argb)
{
	size_t i;

	for (i = 0; i < (size_t)SW * SH; i++)
		fbm[i] = argb;
}

/* our VT back to VT_AUTO and KD_TEXT (before it is closed or left the way LuxMenu leaves) */
static void vt_auto_text(void)
{
	struct vt_mode m;

	memset(&m, 0, sizeof(m));
	m.mode = VT_AUTO;
	ioctl(ttyfd, VT_SETMODE, &m);
	ioctl(ttyfd, KDSETMODE, KD_TEXT);
}

static int vt_take(char *err, size_t cap)
{
	struct vt_mode m;
	char path[32];
	int t0, n = -1;

	if (ttyfd >= 0) {			/* already ours */
		if (!fg) {
			ioctl(ttyfd, VT_ACTIVATE, our_vt);
			if (wait_vt(our_vt, 3000))
				return snprintf(err, cap, "the screen's owner did not let go"), -1;
		}
		return 0;
	}
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 < 0)
		return snprintf(err, cap, "/dev/tty0: %s", strerror(errno)), -1;
	prev_vt = active_vt();
	if (ioctl(t0, VT_OPENQRY, &n) || n < 2) {
		close(t0);
		return snprintf(err, cap, "no free virtual terminal"), -1;
	}
	close(t0);
	snprintf(path, sizeof(path), "/dev/tty%d", n);
	ttyfd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (ttyfd < 0)
		return snprintf(err, cap, "%s: %s", path, strerror(errno)), -1;
	ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);		/* before it is shown: fbcon never draws it */
	memset(&m, 0, sizeof(m));
	m.mode = VT_PROCESS; m.relsig = SIGUSR1; m.acqsig = SIGUSR2;
	ioctl(ttyfd, VT_SETMODE, &m);
	our_vt = n;
	ioctl(ttyfd, VT_ACTIVATE, n);
	if (wait_vt(n, 3000)) {
		vt_auto_text();
		close(ttyfd);
		ttyfd = -1;
		our_vt = 0;
		return snprintf(err, cap, "the screen's owner (VT %d) did not let go", prev_vt), -1;
	}
	fg = 1;
	logf_("screen: VT %d (was %d)", n, prev_vt);
	return 0;
}

/* our VT is in the background now (or about to be): back to auto/text, deallocate */
static void vt_free(void)
{
	int t0, v = our_vt;

	if (ttyfd < 0)
		return;
	vt_auto_text();
	close(ttyfd);
	ttyfd = -1;
	our_vt = 0;
	fg = 0;
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 >= 0) {
		ioctl(t0, VT_DISALLOCATE, v);
		close(t0);
	}
}

/* give the screen back to whoever had it before us */
static void vt_give(void)
{
	int back = prev_vt > 0 && prev_vt != our_vt ? prev_vt : 1;
	uint32_t t0;

	if (ttyfd < 0)
		return;
	if (fg) {
		ioctl(ttyfd, VT_ACTIVATE, back);
		t0 = now_ms();
		while (active_vt() != back && now_ms() - t0 < 1500) {
			ioctl(ttyfd, VT_RELDISP, 1);	/* EINVAL until the kernel has asked */
			usleep(5000);
		}
		if (active_vt() != back) {		/* as LuxMenu leaves: text mode first */
			vt_auto_text();
			ioctl(ttyfd, VT_ACTIVATE, back);
			wait_vt(back, 1500);
		}
	}
	logf_("screen: back to VT %d (active %d)", back, active_vt());
	vt_free();
}

#ifdef LR_HOST
/* the laptop: no VT switching; the framebuffer is memory, saved as a PPM (LR_SHOT=file) when a
 * photo goes off the screen and whenever the laser dot over it changes, so the photo path can be
 * checked end to end */
#define vt_take host_vt_take
#define vt_free host_vt_free
#define vt_give host_vt_give
#define fb_map host_fb_map
#define fb_unmap host_fb_unmap
static int host_vt_take(char *err, size_t cap) { (void)err; (void)cap; ttyfd = 1000; our_vt = 9; fg = 1; return 0; }
static void host_vt_free(void) { ttyfd = -1; our_vt = 0; fg = 0; }
static void host_vt_give(void) { logf_("screen: back (host)"); host_vt_free(); }
static int host_fb_map(void)
{
	if (fbm == MAP_FAILED)
		fbm = malloc((size_t)SW * SH * 4);
	return fbm ? 0 : (fbm = MAP_FAILED, -1);
}
static void host_shot(void)
{
	const char *shot = getenv("LR_SHOT");
	FILE *f = shot && fbm != MAP_FAILED ? fopen(shot, "wb") : NULL;
	int y, x;

	if (f) {
		fprintf(f, "P6\n%d %d\n255\n", SW, SH);
		for (y = 0; y < SH; y++)
			for (x = 0; x < SW; x++) {
				uint32_t v = fbm[(size_t)(SH - 1 - y) * SW + x];

				fputc((int)(v >> 16 & 255), f); fputc((int)(v >> 8 & 255), f); fputc((int)(v & 255), f);
			}
		fclose(f);
	}
}
static void host_fb_unmap(void)
{
	host_shot();
	if (fbm != MAP_FAILED)
		free(fbm);
	fbm = MAP_FAILED;
}
#else
static void host_shot(void) {}
#endif

void scr_signal(int sig)
{
	if (ttyfd < 0)
		return;
	if (sig == SIGUSR2) {				/* we are in front again */
		ioctl(ttyfd, VT_RELDISP, VT_ACKACQ);
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
		fg = 1;
		return;
	}
	/* SIGUSR1: someone switches away from our VT */
	ioctl(ttyfd, VT_RELDISP, 1);
	fg = 0;
	if (st == S_PHOTO) {
		dot_on = 0;
		fb_unmap();
		vt_free();
		st = S_NONE;
		logf_("screen: photo closed (screen wanted elsewhere)");
		changed();
	}
}

/* ---------------------------------------------------------------- input watch (not grabbed) */
#define NWATCH 8
static int wfd[NWATCH], nw = -1;

static void watch_open(void)
{
	DIR *d;
	struct dirent *de;

	if (nw >= 0)
		return;
	nw = 0;
	d = opendir("/dev/input");
	while (d && (de = readdir(d)) && nw < NWATCH) {
		char path[300], name[64] = "";
		int f;

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		f = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (f < 0)
			continue;
		ioctl(f, EVIOCGNAME(sizeof(name)), name);
		if (!strncmp(name, "LuxRemote", 9) ||	/* our own: seen directly (uin_hook) */
		    luxpad_is_motion_sensor(f)) {	/* a controller's accelerometer: a flood of events for nobody */
			close(f);
			continue;
		}
		wfd[nw++] = f;
	}
	if (d)
		closedir(d);
}

static void watch_close(void)
{
	while (nw > 0)
		close(wfd[--nw]);
	nw = -1;
}

int scr_watch_fds(int *fds, int max)
{
	int i, n = 0;

	for (i = 0; i < nw && n < max; i++)
		fds[n++] = wfd[i];
	return n;
}

void scr_watch_read(int fd)
{
	struct input_event ev;
	ssize_t n;
	int i;

	while ((n = read(fd, &ev, sizeof(ev))) == sizeof(ev))
		if (ev.type == EV_KEY)
			scr_key_seen(ev.code, ev.value);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	/* the device is gone (a pad unplugged, a daemon's uinput device removed): its fd polls
	 * as readable for ever, so stop watching it */
	for (i = 0; i < nw; i++)
		if (wfd[i] == fd) {
			close(fd);
			wfd[i] = wfd[--nw];
			break;
		}
}

/* ---------------------------------------------------------------- now playing */
static struct np np;
static uint32_t np_mark;		/* np.pos_ms was true at this moment */

static int32_t np_pos(void)
{
	int64_t p = np.pos_ms + (np.paused ? 0 : (int32_t)(now_ms() - np_mark));

	if (p < 0)
		p = 0;
	if (np.dur_s > 0 && p > (int64_t)np.dur_s * 1000)
		p = (int64_t)np.dur_s * 1000;
	return (int32_t)p;
}

void np_get(struct np *out)
{
	*out = np;
	out->pos_ms = np.on ? np_pos() : 0;
}

/* "luxplay: FILE: 1280x720, 750 frames, 30 s, audio AAC" */
static int parse_dur(const char *line, const char *file)
{
	const char *p = strstr(line, "luxplay: "), *q;
	long long s;

	if (!p || (file && strncmp(p + 9, file, strlen(file))))
		return -1;
	q = strstr(p, " frames, ");
	if (!q || sscanf(q + 9, "%lld s", &s) != 1)
		return -1;
	return (int)s;
}

static int dur_from_menu_log(const char *file)
{
	char buf[4096], *line, *save = NULL;
	int f = open("/run/luxmenu-app.log", O_RDONLY | O_CLOEXEC), d = -1;
	off_t end;
	ssize_t n;

	if (f < 0)
		return -1;
	end = lseek(f, 0, SEEK_END);
	lseek(f, end > (off_t)sizeof(buf) - 1 ? end - (off_t)sizeof(buf) + 1 : 0, SEEK_SET);
	n = read(f, buf, sizeof(buf) - 1);
	close(f);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		int v = parse_dur(line, file);

		if (v >= 0)
			d = v;
	}
	return d;
}

/* how long the process has run, from /proc/PID/stat starttime and /proc/uptime */
static int32_t proc_age_ms(pid_t pid)
{
	char buf[512], *p;
	unsigned long long start = 0, up_s = 0, up_c = 0;
	int i;
	long hz = sysconf(_SC_CLK_TCK);

	if (!(p = proc_stat(pid, buf, sizeof(buf))))
		return 0;
	p += 2;
	for (i = 3; i < 22 && p; i++) {		/* field 22: starttime */
		p = strchr(p, ' ');
		if (p)
			p++;
	}
	if (!p)
		return 0;
	start = strtoull(p, NULL, 10);
	if (read_file("/proc/uptime", buf, sizeof(buf)) <= 0 || sscanf(buf, "%llu.%2llu", &up_s, &up_c) < 1)
		return 0;
	if (hz <= 0)
		hz = 100;
	return (int32_t)((up_s * 1000 + up_c * 10) - start * 1000 / (unsigned long long)hz);
}

void np_poll(void)
{
	pid_t mc, lp;
	char buf[400];

	proc_scan(&mc, NULL, 0, &lp);
	if (!lp) {
		if (np.on) {
			np.on = 0;
			if (st != S_PHOTO)
				watch_close();
			changed();
		}
		return;
	}
	if (np.on && np.pid == lp)
		return;
	memset(&np, 0, sizeof(np));
	np.on = 1;
	np.pid = lp;
	np.ours = lp == child && st == S_VIDEO;
	snprintf(buf, sizeof(buf), "/proc/%d/cmdline", (int)lp);
	{
		int n = read_file(buf, buf, sizeof(buf));
		const char *f = n > 0 ? buf + strlen(buf) + 1 : "";

		lr_field(np.file, sizeof(np.file), n > 0 && f < buf + n ? f : "");
	}
	np.dur_s = np.ours ? -1 : dur_from_menu_log(np.file);
	np.pos_ms = proc_age_ms(lp);
	np.pos_ms = np.pos_ms > 300 ? np.pos_ms - 300 : 0;	/* opening the file and the decoder */
	np_mark = now_ms();
	watch_open();
	logf_("now playing: %s (%d s, %s)", np.file, np.dur_s, np.ours ? "ours" : "the menu's");
	changed();
}

/* every key luxplay (and the photo view) may have seen */
void scr_key_seen(int code, int value)
{
	if (value != 1)
		return;
	if (st == S_PHOTO && photo_since && (code == KEY_EXIT || code == KEY_BACK || code == KEY_ESC || code == KEY_OK ||
			     code == KEY_ENTER || code == KEY_BACKSPACE || code == KEY_HOME || code == KEY_MENU ||
			     code == KEY_SWITCHVIDEOMODE || code == KEY_SETUP)) {
		scr_close();
		return;
	}
	if (st == S_VIDEO && (code == KEY_HOME || code == KEY_MENU || code == KEY_SWITCHVIDEOMODE ||
			      code == KEY_EXIT || code == KEY_BACK || code == KEY_ESC)) {
		if (!term_at && child > 0) {
			kill(child, SIGTERM);
			term_at = now_ms();
		}
		return;
	}
	if (!np.on)
		return;
	if (code == KEY_OK || code == KEY_PLAY || code == KEY_PLAYPAUSE || code == KEY_SPACE) {
		np.pos_ms = np_pos();
		np_mark = now_ms();
		np.paused = !np.paused;
		changed();
	} else if (code == KEY_LEFT || code == KEY_RIGHT) {
		np.pos_ms = np_pos() + (code == KEY_RIGHT ? 10000 : -10000);
		if (np.pos_ms < 0)
			np.pos_ms = 0;
		np_mark = now_ms();
		changed();
	}
}

/* ---------------------------------------------------------------- what may we take over? */
static int screen_free(char *err, size_t cap)
{
	pid_t mc, lp;
	char comm[32];
	uint32_t t0;

	proc_scan(&mc, comm, sizeof(comm), &lp);
	if (mc && strcmp(comm, "luxplay") && strcmp(comm, "sh"))	/* sh: a short helper of the menu */
		return snprintf(err, cap, "%s is open on the projector; leave it first", comm), -1;
	if (lp && lp != child) {		/* a video the menu (or someone) plays: stop it */
		kill(lp, SIGTERM);
		t0 = now_ms();
		while (pid_alive(lp) && now_ms() - t0 < 2500)
			usleep(20000);
		if (pid_alive(lp))
			kill(lp, SIGKILL);
		usleep(400000);			/* the menu takes the screen back and redraws */
	}
	return 0;
}

static void stop_child(void)
{
	uint32_t t0;
	int status = 0;

	if (!pid_alive(child))
		return;
	if (kill(-child, SIGTERM) && errno == ESRCH) kill(child, SIGTERM);
	t0 = now_ms();
	while (waitpid(child, &status, WNOHANG) != child) {
		if (now_ms() - t0 > (st == S_VIDEO ? 5000u : 2000u)) {
			if (kill(-child, SIGKILL) && errno == ESRCH) kill(child, SIGKILL);
			waitpid(child, &status, 0);
			break;
		}
		usleep(20000);
	}
	scr_child_exit(child, status);
}

/* the menu's running app (pid, its name), 0 if none; the VT in front */
pid_t scr_menu_app(char *comm, size_t cap)
{
	pid_t mc, lp;
	char c[32];

	proc_scan(&mc, c, sizeof(c), &lp);
	if (!mc || !strcmp(c, "sh"))
		mc = lp;				/* a video the menu plays */
	if (comm)
		snprintf(comm, cap, "%s", mc == lp && lp ? "luxplay" : c);
	return mc;
}

int scr_active_vt(void) { return active_vt(); }

/* is pid a child of the menu (or its app's session)? only then may the phone end it */
int scr_menu_owns(pid_t pid)
{
	char buf[512], *p;
	pid_t menu;

	if (pid <= 1)
		return 0;
	menu = menu_pid();
	if (!menu || !(p = proc_stat(pid, buf, sizeof(buf))))
		return 0;
	return (pid_t)atoi(p + 4) == menu || getsid(pid) == pid;
}

/* nothing would be interrupted: no photo, app or video of ours, no app or video of the menu */
int scr_idle(void)
{
	pid_t mc, lp;
	char comm[32];

	if (st != S_NONE)
		return 0;
	proc_scan(&mc, comm, sizeof(comm), &lp);
	return !lp && (!mc || !strcmp(comm, "sh"));
}

static uint32_t photo_ttl = 30 * 60 * 1000;

void scr_photo_ttl(uint32_t ms) { photo_ttl = ms; }

/* ---------------------------------------------------------------- photo */
int scr_photo_begin(char *err, size_t cap)
{
	if (st == S_APP || st == S_VIDEO)
		stop_child();
	if (st != S_PHOTO) {
		if (screen_free(err, cap) || vt_take(err, cap))
			return -1;
		if (fb_map()) {
			snprintf(err, cap, "cannot map /dev/fb0");
			vt_give();
			return -1;
		}
	}
	fb_fill(0xff0c0e10);				/* Ashen Ember background */
	st = S_PHOTO;
	photo_ttl = 30 * 60 * 1000;
	photo_since = 0;
	dot_on = 0;					/* what the dot covered is gone with the old picture */
	watch_open();
	changed();
	return 0;
}

void scr_photo_rows(const uint8_t *rgb, int y0, int rows)
{
	int y, x;

	if (st != S_PHOTO || fbm == MAP_FAILED)
		return;
	for (y = y0; y < y0 + rows && y < SH; y++) {
		uint32_t *d = fbm + (size_t)(SH - 1 - y) * SW;	/* bottom-up */
		const uint8_t *s = rgb + (size_t)(y - y0) * SW * 3;

		for (x = 0; x < SW; x++, s += 3)
			d[x] = 0xff000000u | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
	}
}

void scr_photo_end(int ok)
{
	if (st != S_PHOTO)
		return;
	if (!ok) {
		scr_close();
		return;
	}
	photo_since = now_ms();
	logf_("screen: picture shown");
}

/* ---------------------------------------------------------------- the laser dot over our photo
 * luxremote.c's laser dot while our photo (or the code) is on the wall, in the menu's look: a
 * red core (5 px), a light rim (1 px) and a red halo, DOT_R px around the point, drawn straight
 * into the framebuffer. What it covers is kept and put back before each move and when it goes.
 * A new picture or the view closing drops what was kept (it is never written back over new
 * pixels), and no dot is drawn while the rows of a picture are still arriving. */
#define DOT_R 12
#define DOT_RED 0xff2e24u
#define DOT_RIM 0xfff0e2u
static uint32_t dot_under[4 * DOT_R * DOT_R];
static int dot_x0, dot_y0, dot_w, dot_h, dot_cx, dot_cy;	/* the kept block (picture rows, top-down); the point, 1/16 px */

static void dot_restore(void)
{
	int y;

	if (dot_on && st == S_PHOTO && fbm != MAP_FAILED)
		for (y = 0; y < dot_h; y++)
			memcpy(fbm + (size_t)(SH - 1 - (dot_y0 + y)) * SW + dot_x0, dot_under + y * dot_w, (size_t)dot_w * 4);
	dot_on = 0;
}

static uint32_t dot_over(uint32_t p, uint32_t c, int a)	/* a: 0..255 */
{
	uint32_t o = 0xff000000u;
	int s;

	for (s = 0; s < 24; s += 8)
		o |= (uint32_t)(((int)(p >> s & 255) * (255 - a) + (int)(c >> s & 255) * a + 127) / 255) << s;
	return o;
}

void scr_dot(int on, int x, int y)
{
	int cx = x * SW * 16 / 10000, cy = y * SH * 16 / 10000, px, py;

	if (st != S_PHOTO || fbm == MAP_FAILED || !photo_since) {
		dot_on = 0;				/* nothing of ours on a picture that is shown */
		return;
	}
	if (on && dot_on && cx == dot_cx && cy == dot_cy)
		return;
	dot_restore();
	if (on) {
		dot_cx = cx;
		dot_cy = cy;
		dot_x0 = (cx >> 4) - DOT_R;
		dot_y0 = (cy >> 4) - DOT_R;
		dot_w = dot_h = 2 * DOT_R;
		if (dot_x0 < 0) dot_w += dot_x0, dot_x0 = 0;
		if (dot_y0 < 0) dot_h += dot_y0, dot_y0 = 0;
		if (dot_x0 + dot_w > SW) dot_w = SW - dot_x0;
		if (dot_y0 + dot_h > SH) dot_h = SH - dot_y0;
		if (dot_w > 0 && dot_h > 0) {
			for (py = 0; py < dot_h; py++) {
				uint32_t *row = fbm + (size_t)(SH - 1 - (dot_y0 + py)) * SW + dot_x0;

				memcpy(dot_under + py * dot_w, row, (size_t)dot_w * 4);
				for (px = 0; px < dot_w; px++) {
					int dx = (dot_x0 + px) * 16 + 8 - cx, dy = (dot_y0 + py) * 16 + 8 - cy;
					int d = lr_isqrt((uint32_t)(dx * dx + dy * dy));	/* 1/16 px */
					int k = 256 - d * 256 / (DOT_R * 16), core, rim;

					core = 5 * 16 + 8 - d;			/* coverage in 1/16, as the menu's g_disc */
					core = core < 0 ? 0 : core > 16 ? 16 : core;
					rim = 6 * 16 + 8 - d;
					rim = (rim < 0 ? 0 : rim > 16 ? 16 : rim) - core;
					if (k > 0)
						row[px] = dot_over(row[px], DOT_RED, 150 * k * k >> 16);
					if (rim > 0)
						row[px] = dot_over(row[px], DOT_RIM, 230 * rim / 16);
					if (core > 0)
						row[px] = dot_over(row[px], DOT_RED, 255 * core / 16);
				}
			}
			dot_on = 1;
		}
	}
	host_shot();
}

/* ---------------------------------------------------------------- apps and videos */
int scr_console(void)
{
	int t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);

	if (st != S_NONE)
		scr_close();
	if (t0 < 0)
		return -1;
	ioctl(t0, VT_ACTIVATE, 1);
	close(t0);
	return 0;
}

int scr_launch(const char *exec, const char *name, int video, char *err, size_t cap)
{
	int p[2];
	pid_t pid;

	if (st == S_PHOTO)
		scr_close();
	if (st == S_APP || st == S_VIDEO)
		stop_child();
	/* luxplay owns and returns its own VT. Taking another VT here would
	 * turn the player's VT_ACTIVATE into a release request to its parent. */
	if (screen_free(err, cap) || (!video && vt_take(err, cap)))
		return -1;
	if (!video && !fb_map()) {
		fb_fill(0);
		fb_unmap();
	}
	if (pipe2(p, O_CLOEXEC)) {
		if (!video) vt_give();
		return snprintf(err, cap, "pipe: %s", strerror(errno)), -1;
	}
	pid = fork();
	if (pid < 0) {
		close(p[0]); close(p[1]);
		if (!video) vt_give();
		return snprintf(err, cap, "fork: %s", strerror(errno)), -1;
	}
	if (!pid) {
		int nul = open("/dev/null", O_RDONLY);
		sigset_t none;

		setsid();
		dup2(nul, 0);
		dup2(p[1], 1);
		dup2(p[1], 2);
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		signal(SIGPIPE, SIG_DFL); signal(SIGUSR1, SIG_DFL); signal(SIGUSR2, SIG_DFL);
		signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL); signal(SIGCHLD, SIG_DFL);
		setenv("HOME", "/root", 1);
		setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
		if (chdir("/root"))
			(void)!chdir("/");
		if (video)
			execl("/usr/local/bin/luxplay", "luxplay", exec, (char *)NULL);
		else
			execl("/bin/sh", "sh", "-c", exec, (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	child = pid;
	child_out = p[0];
	fcntl(child_out, F_SETFL, O_NONBLOCK);
	child_len = 0;
	lr_field(child_name, sizeof(child_name), name);
	st = video ? S_VIDEO : S_APP;
	term_at = 0;
	logf_("started %s (pid %d): %s", name, (int)pid, exec);
	if (video) {
		np.on = 0;				/* np_poll() picks it up as ours */
		watch_open();
	}
	np_poll();
	changed();
	return 0;
}

int scr_child_fd(void) { return child_out; }

void scr_child_read(void)
{
	char buf[1024];
	ssize_t n;

	while ((n = read(child_out, buf, sizeof(buf))) > 0) {
		ssize_t i;

		for (i = 0; i < n; i++) {
			int d;

			if (buf[i] != '\n' && child_len < sizeof(child_line) - 1) {
				child_line[child_len++] = buf[i];
				continue;
			}
			child_line[child_len] = 0;		/* a line, or the first part of a long one */
			logf_("%s: %s", child_name, child_line);
			if (st == S_VIDEO && (d = parse_dur(child_line, NULL)) >= 0 && np.on && np.ours) {
				np.dur_s = d;
				changed();
			}
			child_len = 0;
			if (buf[i] != '\n')
				child_line[child_len++] = buf[i];
		}
	}
	if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
		close(child_out);
		child_out = -1;
	}
}

void scr_child_exit(pid_t pid, int status)
{
	if (pid != child || !child)
		return;
	logf_("%s ended (%s %d)", child_name, WIFEXITED(status) ? "status" : "signal",
	      WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
	if (child_out >= 0) {
		scr_child_read();
		if (child_out >= 0)
			close(child_out);
		child_out = -1;
	}
	child = 0;
	if (ttyfd >= 0 && fg) {
		vt_give();
	} else if (ttyfd >= 0) {
		/* an app with a VT of its own (the Terminal: luxtermd) had the screen; it gives it
		 * back to us when its app ends: wait for that, then hand it on to the menu. If the
		 * menu took it back itself (INPUT), just let ours go. */
		uint32_t t0 = now_ms();
		int a;

		while ((a = active_vt()) != our_vt && a != prev_vt && now_ms() - t0 < 2500)
			usleep(20000);
		if (active_vt() == our_vt) {
			fg = 1;
			vt_give();
		} else {
			vt_free();
		}
	}
	st = S_NONE;
	np_poll();
	changed();
}

void scr_close(void)
{
	if (st == S_PHOTO) {
		dot_on = 0;
		fb_unmap();
		vt_give();
		st = S_NONE;
		photo_since = 0;
		if (!np.on)
			watch_close();
		logf_("screen: photo closed");
		changed();
	} else if (st == S_APP || st == S_VIDEO) {
		stop_child();
	}
}

void scr_tick(void)
{
	if (st == S_PHOTO && photo_since && now_ms() - photo_since > photo_ttl)
		scr_close();				/* nobody closed it: 30 min (the code screen: 90 s) */
	if (st == S_VIDEO && term_at && pid_alive(child) && now_ms() - term_at > 5000)
		kill(-child, SIGKILL);
}

void scr_shutdown(void)
{
	scr_close();
	watch_close();
}
