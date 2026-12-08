// SPDX-License-Identifier: GPL-2.0-only
/* luxstick: the system stick may go away and come back.
 *
 * LuxMIPS runs from a USB stick (boot files, swap, root). When the stick was pulled, or the USB
 * controller reset it at a bad moment, the root file system saw I/O errors and the projector
 * needed a power cycle. luxstick puts a device-mapper device with one multipath path and
 * queue_if_no_path over each of the stick's partitions: an error from a missing or reset device
 * fails the path and the I/O waits instead of reaching f2fs, swap or FAT. A guard, started from
 * the initramfs and living in RAM, looks at the paths once a second:
 *   - the device is still there (a reset, a timeout): read one block from it, reinstate the path;
 *   - the device is gone: when a disk whose third partition has the same f2fs UUID and whose
 *     partitions have the same sizes appears (as sdb, sdc, ...), load tables that point at it and
 *     resume. The waiting I/O then goes to the new device.
 * Nothing that needs the stick runs while it is away, and nothing fails: programs wait in the
 * kernel and continue. What is in RAM (and in zram swap) keeps running.
 * While the stick has been away for 2 s the guard puts a small sign in the top right corner of the
 * menu's 32-bit framebuffer (a USB stick with a blinking amber mark, no text, so no language), and
 * puts back what was under it when the stick returns: the menu itself may be frozen meanwhile.
 *
 *   luxstick start DISK [DIR]   set up lux-boot, lux-swap, lux-root over DISK's partitions 1-3,
 *                               make DIR/dev/lux/{boot,swap,root}, then stay as the guard.
 *                               DIR (default /) holds the guard's own dev/ and sys/ mounts.
 *                               Exit 0 once the devices exist; the guard goes to the background.
 *   luxstick status             one line per device: name, path device, state (ok/waiting)
 *   luxstick fail               test: mark every path failed, as an I/O error would; the guard
 *                               must bring them back within a second or two
 *
 * No libdevmapper: plain ioctls on /dev/mapper/control. The guard touches nothing on the stick. */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <linux/fb.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <linux/dm-ioctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PARTS 3
static const char *const dm_names[PARTS] = { "lux-boot", "lux-swap", "lux-root" };
static const char *const link_names[PARTS] = { "boot", "swap", "root" };

struct part {
	char dev[32];			/* current path device, e.g. sda3 */
	unsigned major, minor;		/* its numbers, as the table names them */
	unsigned long long sectors;
	unsigned dm_minor;
};
static struct part parts[PARTS];
static unsigned char root_uuid[16];
static char base[160] = "";		/* where the guard's dev/ and sys/ are mounted */
static int ctl = -1, klog = -1;

static void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	int n = snprintf(line, sizeof(line), "<6>luxstick: ");

	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
	line[n++] = '\n';
	if (klog >= 0 && write(klog, line, n) == n) return;
	if (write(2, line + 3, n - 3) < 0) {}
}

/* ---- device-mapper ioctls ---- */
union dmbuf { struct dm_ioctl io; char raw[1024]; };

static void dm_init(union dmbuf *b, const char *name)
{
	memset(b, 0, sizeof(*b));
	b->io.version[0] = DM_VERSION_MAJOR;
	b->io.data_size = sizeof(*b);
	b->io.data_start = sizeof(struct dm_ioctl);
	snprintf(b->io.name, sizeof(b->io.name), "%s", name);
}

static int dm_create(const char *name, unsigned *minor_out)
{
	union dmbuf b;

	dm_init(&b, name);
	if (ioctl(ctl, DM_DEV_CREATE, &b) < 0) return -1;
	*minor_out = minor(b.io.dev);		/* (the kernel's huge_encode_dev is glibc's dev_t layout) */
	return 0;
}

static int dm_load(const char *name, const struct part *p)
{
	union dmbuf b;
	struct dm_target_spec *spec;
	char *params;
	int n;

	dm_init(&b, name);
	b.io.target_count = 1;
	spec = (struct dm_target_spec *)(b.raw + b.io.data_start);
	spec->sector_start = 0;
	spec->length = p->sectors;
	strcpy(spec->target_type, "multipath");
	params = (char *)(spec + 1);
	/* features: wait while no path works, bio mode; no hardware handler; one group of one path */
	n = snprintf(params, sizeof(b) - b.io.data_start - sizeof(*spec),
		     "3 queue_if_no_path queue_mode bio 0 1 1 round-robin 0 1 1 %u:%u 1", p->major, p->minor);
	spec->next = (sizeof(*spec) + n + 1 + 7) & ~7u;
	return ioctl(ctl, DM_TABLE_LOAD, &b);
}

static int dm_suspend(const char *name, int suspend)
{
	union dmbuf b;

	dm_init(&b, name);
	/* never flush: the I/O that waits has nowhere to go until the new table is in */
	b.io.flags = suspend ? DM_SUSPEND_FLAG | DM_NOFLUSH_FLAG | DM_SKIP_LOCKFS_FLAG : 0;
	return ioctl(ctl, DM_DEV_SUSPEND, &b);
}

static int dm_message(const char *name, const char *text)
{
	union dmbuf b;
	struct dm_target_msg *m;

	dm_init(&b, name);
	m = (struct dm_target_msg *)(b.raw + b.io.data_start);
	m->sector = 0;
	snprintf(m->message, sizeof(b) - b.io.data_start - sizeof(*m), "%s", text);
	return ioctl(ctl, DM_TARGET_MSG, &b);
}

/* 1 = the path works, 0 = failed, -1 = no answer */
static int dm_path_ok(const char *name, const struct part *p)
{
	union dmbuf b;
	struct dm_target_spec *spec;
	char want[32], *at;

	dm_init(&b, name);
	if (ioctl(ctl, DM_TABLE_STATUS, &b) < 0 || !b.io.target_count) return -1;
	spec = (struct dm_target_spec *)(b.raw + b.io.data_start);
	b.raw[sizeof(b) - 1] = 0;
	snprintf(want, sizeof(want), " %u:%u ", p->major, p->minor);
	at = strstr((char *)(spec + 1), want);		/* "... 8:3 A 0 ..." or "... 8:3 F 3 ..." */
	if (!at) return -1;
	return at[strlen(want)] == 'A';
}

/* ---- the stick ---- */
static int read_file(const char *path, char *out, size_t cap)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC), n;

	if (fd < 0) return -1;
	n = read(fd, out, cap - 1);
	close(fd);
	if (n < 0) return -1;
	out[n] = 0;
	return n;
}

/* a partition by name: its numbers and size from sysfs */
static int part_info(const char *name, struct part *p)
{
	char path[256], text[64];

	snprintf(path, sizeof(path), "%s/sys/class/block/%s/dev", base, name);
	if (read_file(path, text, sizeof(text)) <= 0 || sscanf(text, "%u:%u", &p->major, &p->minor) != 2) return -1;
	snprintf(path, sizeof(path), "%s/sys/class/block/%s/size", base, name);
	if (read_file(path, text, sizeof(text)) <= 0) return -1;
	p->sectors = strtoull(text, NULL, 10);
	snprintf(p->dev, sizeof(p->dev), "%s", name);
	return p->sectors ? 0 : -1;
}

/* one aligned block straight from the device (no page cache): fills the f2fs UUID when asked */
static int probe(const char *name, unsigned char *uuid)
{
	static unsigned char block[4096] __attribute__((aligned(4096)));
	char path[256];
	int fd, ok;

	snprintf(path, sizeof(path), "%s/dev/%s", base, name);
	fd = open(path, O_RDONLY | O_DIRECT | O_CLOEXEC);
	if (fd < 0) return -1;
	ok = pread(fd, block, sizeof(block), 0) == (ssize_t)sizeof(block);
	close(fd);
	if (!ok) return -1;
	if (uuid) {
		/* f2fs super block at 1024: magic, then the UUID at offset 108 */
		if (block[1024] != 0x10 || block[1025] != 0x20 || block[1026] != 0xf5 || block[1027] != 0xf2) return -1;
		memcpy(uuid, block + 1024 + 108, 16);
	}
	return 0;
}

static void part_name(char *out, size_t cap, const char *disk, int n)
{
	size_t len = strlen(disk);

	/* sda -> sda3, mmcblk0 -> mmcblk0p3 */
	snprintf(out, cap, len && disk[len - 1] >= '0' && disk[len - 1] <= '9' ? "%sp%d" : "%s%d", disk, n);
}

/* the three partitions of DISK, checked against what was set up (sizes, the root's UUID) */
static int disk_matches(const char *disk, struct part found[PARTS])
{
	unsigned char uuid[16];
	char name[40];

	for (int i = 0; i < PARTS; i++) {
		part_name(name, sizeof(name), disk, i + 1);
		if (part_info(name, &found[i]) || found[i].sectors != parts[i].sectors) return 0;
	}
	return !probe(found[PARTS - 1].dev, uuid) && !memcmp(uuid, root_uuid, 16);
}

static int find_stick(struct part found[PARTS])
{
	char path[256];
	struct dirent *e;
	DIR *d;
	int hit = 0;

	snprintf(path, sizeof(path), "%s/sys/block", base);
	d = opendir(path);
	if (!d) return 0;
	while (!hit && (e = readdir(d)))
		if (e->d_name[0] != '.' && strncmp(e->d_name, "dm-", 3) && strncmp(e->d_name, "zram", 4) &&
		    strncmp(e->d_name, "loop", 4) && strncmp(e->d_name, "ram", 3) && strncmp(e->d_name, "mtd", 3))
			hit = disk_matches(e->d_name, found);
	closedir(d);
	return hit;
}

/* point all three devices at the partitions in found[] and let the waiting I/O go */
static int switch_to(const struct part found[PARTS])
{
	int rc = 0;

	for (int i = 0; i < PARTS; i++) {
		struct part next = found[i];

		next.dm_minor = parts[i].dm_minor;
		if (dm_suspend(dm_names[i], 1)) say("%s: suspend: %s", dm_names[i], strerror(errno));
		if (dm_load(dm_names[i], &next)) {
			say("%s: cannot use %s: %s", dm_names[i], next.dev, strerror(errno));
			rc = -1;
		} else {
			parts[i] = next;
		}
		if (dm_suspend(dm_names[i], 0)) { say("%s: resume: %s", dm_names[i], strerror(errno)); rc = -1; }
	}
	return rc;
}

/* ---- the sign on the screen ---- */
#define FB_W	1280
#define FB_H	720
#define SIGN_W	176
#define SIGN_H	96
#define SIGN_X	(FB_W - 40 - SIGN_W)	/* screen coordinates, top right */
#define SIGN_Y	36
static uint32_t *fbm, sign_saved[SIGN_W * SIGN_H];
static int sign_shown;

static uint32_t *fb_px(int x, int y)		/* the panel's rows are stored bottom-up (as luxvol) */
{
	return &fbm[(size_t)(FB_H - 1 - y) * FB_W + x];
}

/* coverage 0..16 of a rounded box [x0,x1)x[y0,y1) with radius r at pixel (x, y), 4x4 samples */
static int box_cover(int x, int y, int x0, int y0, int x1, int y1, int r)
{
	int n = 0;

	for (int sy = 0; sy < 4; sy++)
		for (int sx = 0; sx < 4; sx++) {
			int px = x * 4 + sx, py = y * 4 + sy, dx = 0, dy = 0;

			if (px < x0 * 4 || px >= x1 * 4 || py < y0 * 4 || py >= y1 * 4)
				continue;
			if (px < (x0 + r) * 4) dx = (x0 + r) * 4 - px;
			if (px >= (x1 - r) * 4) dx = px - (x1 - r) * 4 + 1;
			if (py < (y0 + r) * 4) dy = (y0 + r) * 4 - py;
			if (py >= (y1 - r) * 4) dy = py - (y1 - r) * 4 + 1;
			if (dx * dx + dy * dy <= r * r * 16)
				n++;
		}
	return n;
}

static uint32_t blend(uint32_t under, uint32_t rgb, int a)	/* a 0..256; result opaque-ish, straight */
{
	uint32_t ua = under >> 24, out = 0;

	for (int s = 0; s < 24; s += 8) {
		int u = (under >> s) & 255, c = (rgb >> s) & 255;

		out |= (uint32_t)((u * (256 - a) + c * a) >> 8) << s;
	}
	ua = ua + (((255 - ua) * (uint32_t)a) >> 8);
	return out | ua << 24;
}

/* the sign into buf (SIGN_W x SIGN_H, over a copy of what is under it); blink 0/1 */
static void sign_render(uint32_t *buf, int blink)
{
	for (int y = 0; y < SIGN_H; y++)
		for (int x = 0; x < SIGN_W; x++) {
			uint32_t *p = &buf[y * SIGN_W + x];
			int c;

			c = box_cover(x, y, 0, 0, SIGN_W, SIGN_H, 22);		/* dark card */
			if (c) *p = blend(*p, 0x0b0c10, c * 230 / 16);
			c = box_cover(x, y, 28, 34, 104, 66, 7);		/* the stick's body */
			if (c) *p = blend(*p, 0xe8e4dc, c * 16);
			c = box_cover(x, y, 104, 40, 126, 60, 3);		/* its connector */
			if (c) *p = blend(*p, 0x9a968e, c * 16);
			c = box_cover(x, y, 108, 45, 114, 49, 1) + box_cover(x, y, 116, 45, 122, 49, 1) +
			    box_cover(x, y, 108, 51, 114, 55, 1) + box_cover(x, y, 116, 51, 122, 55, 1);
			if (c) *p = blend(*p, 0x0b0c10, c * 16);
			c = box_cover(x, y, 132, 26, 160, 54, 14);		/* the amber mark: "away" */
			if (c && blink) *p = blend(*p, 0xf0a030, c * 16);
			c = box_cover(x, y, 144, 32, 148, 44, 2) + box_cover(x, y, 144, 47, 148, 51, 2);
			if (c && blink) *p = blend(*p, 0x0b0c10, c * 16);
		}
}

static int sign_fb(void)
{
	struct fb_var_screeninfo v;
	char path[256];
	int fd;

	if (fbm)
		return 1;
	snprintf(path, sizeof(path), "%s/dev/fb0", base);
	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || v.bits_per_pixel != 32 || v.xres != FB_W || v.yres != FB_H) {
		close(fd);		/* a game's 16-bit mode, or no menu: no sign */
		return 0;
	}
	fbm = mmap(NULL, (size_t)FB_W * FB_H * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (fbm == MAP_FAILED)
		fbm = NULL;
	return fbm != NULL;
}

static void sign_show(int blink)
{
	static uint32_t buf[SIGN_W * SIGN_H];

	if (!sign_fb())
		return;
	if (!sign_shown)
		for (int y = 0; y < SIGN_H; y++)
			memcpy(&sign_saved[y * SIGN_W], fb_px(SIGN_X, SIGN_Y + y), SIGN_W * 4);
	sign_shown = 1;
	memcpy(buf, sign_saved, sizeof(buf));
	sign_render(buf, blink);
	for (int y = 0; y < SIGN_H; y++)
		memcpy(fb_px(SIGN_X, SIGN_Y + y), &buf[y * SIGN_W], SIGN_W * 4);
}

static void sign_hide(void)
{
	if (sign_shown && fbm)
		for (int y = 0; y < SIGN_H; y++)
			memcpy(fb_px(SIGN_X, SIGN_Y + y), &sign_saved[y * SIGN_W], SIGN_W * 4);
	sign_shown = 0;
	if (fbm)
		munmap(fbm, (size_t)FB_W * FB_H * 4);	/* the mode is checked again next time */
	fbm = NULL;
}

static void guard(void)
{
	int waiting = 0;
	time_t since = 0;

	for (;;) {
		struct timespec nap = { waiting ? 0 : 1, waiting ? 300000000 : 0 };
		struct part found[PARTS];
		int failed = 0, present = 1;
		char path[256];

		nanosleep(&nap, NULL);
		for (int i = 0; i < PARTS; i++)
			if (dm_path_ok(dm_names[i], &parts[i]) == 0) failed++;
		if (!failed) {
			if (waiting) say("the stick is back after %ld s", (long)(time(NULL) - since));
			if (sign_shown) sign_hide();
			waiting = 0;
			continue;
		}
		if (waiting && time(NULL) - since >= 2) {
			static int blink;

			sign_show(blink ^= 1);
		}
		if (!waiting) {
			waiting = 1;
			since = time(NULL);
			say("the stick does not answer: I/O waits");
		}
		snprintf(path, sizeof(path), "%s/dev/%s", base, parts[PARTS - 1].dev);
		if (access(path, F_OK)) present = 0;
		if (present) {
			/* still attached (a reset, a timeout): one read decides */
			if (probe(parts[PARTS - 1].dev, NULL)) continue;
			for (int i = 0; i < PARTS; i++) {
				char msg[64];

				snprintf(msg, sizeof(msg), "reinstate_path %u:%u", parts[i].major, parts[i].minor);
				if (dm_path_ok(dm_names[i], &parts[i]) == 0 && dm_message(dm_names[i], msg))
					say("%s: reinstate: %s", dm_names[i], strerror(errno));
			}
		} else if (find_stick(found)) {
			say("the stick is %s now", found[PARTS - 1].dev);
			switch_to(found);
		}
	}
}

static int start(const char *disk)
{
	char name[40], path[256], target[32];

	for (int i = 0; i < PARTS; i++) {
		part_name(name, sizeof(name), disk, i + 1);
		if (part_info(name, &parts[i])) { say("no partition %s", name); return 1; }
	}
	if (probe(parts[PARTS - 1].dev, root_uuid)) { say("%s is not f2fs", parts[PARTS - 1].dev); return 1; }
	snprintf(path, sizeof(path), "%s/dev/mapper/control", base);
	ctl = open(path, O_RDWR | O_CLOEXEC);
	if (ctl < 0) { say("%s: %s (is dm-mod loaded?)", path, strerror(errno)); return 1; }
	for (int i = 0; i < PARTS; i++)
		if (dm_create(dm_names[i], &parts[i].dm_minor) || dm_load(dm_names[i], &parts[i]) || dm_suspend(dm_names[i], 0)) {
			say("%s over %s: %s", dm_names[i], parts[i].dev, strerror(errno));
			return 1;		/* (the caller boots from the plain partitions) */
		}
	snprintf(path, sizeof(path), "%s/dev/lux", base);
	mkdir(path, 0755);
	for (int i = 0; i < PARTS; i++) {
		snprintf(path, sizeof(path), "%s/dev/lux/%s", base, link_names[i]);
		snprintf(target, sizeof(target), "../dm-%u", parts[i].dm_minor);
		unlink(path);
		if (symlink(target, path)) { say("%s: %s", path, strerror(errno)); return 1; }
	}
	say("guarding %s (boot, swap, root)", disk);
	switch (fork()) {
	case -1: return 1;
	case 0: break;
	default: return 0;
	}
	setsid();
	signal(SIGHUP, SIG_IGN);
	signal(SIGTERM, SIG_IGN);		/* init's "kill everything" at shutdown must not take the guard first */
	if (mlockall(MCL_CURRENT | MCL_FUTURE)) say("mlockall: %s", strerror(errno));
	{
		int null = open("/dev/null", O_RDWR);
		char score[] = "-1000";
		int oom = open("/proc/self/oom_score_adj", O_WRONLY);

		if (oom >= 0) { if (write(oom, score, sizeof(score) - 1) < 0) {} close(oom); }
		if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); if (null > 2) close(null); }
	}
	guard();
	return 0;
}

static int status(void)
{
	union dmbuf b;

	ctl = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
	if (ctl < 0) { puts("off"); return 1; }
	for (int i = 0; i < PARTS; i++) {
		struct dm_target_spec *spec;
		char *text, *dev, *end;

		dm_init(&b, dm_names[i]);
		if (ioctl(ctl, DM_TABLE_STATUS, &b) < 0 || !b.io.target_count) { printf("%s absent\n", dm_names[i]); continue; }
		spec = (struct dm_target_spec *)(b.raw + b.io.data_start);
		b.raw[sizeof(b) - 1] = 0;
		text = (char *)(spec + 1);
		dev = strchr(text, ':');			/* the only MAJOR:MINOR in the line */
		if (!dev) { printf("%s ?\n", dm_names[i]); continue; }
		while (dev > text && dev[-1] != ' ') dev--;
		end = strchr(dev, ' ');
		printf("%s %.*s %s\n", dm_names[i], end ? (int)(end - dev) : (int)strlen(dev), dev,
		       end && end[1] == 'A' ? "ok" : "waiting");
	}
	return 0;
}

/* what an I/O error does to a path, on purpose */
static int fail_all(void)
{
	union dmbuf b;
	int rc = 0;

	ctl = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
	if (ctl < 0) { perror("/dev/mapper/control"); return 1; }
	for (int i = 0; i < PARTS; i++) {
		struct dm_target_spec *spec;
		char *dev, *end, msg[64];

		dm_init(&b, dm_names[i]);
		if (ioctl(ctl, DM_TABLE_STATUS, &b) < 0 || !b.io.target_count) { rc = 1; continue; }
		spec = (struct dm_target_spec *)(b.raw + b.io.data_start);
		b.raw[sizeof(b) - 1] = 0;
		dev = strchr((char *)(spec + 1), ':');
		if (!dev) { rc = 1; continue; }
		while (dev > (char *)(spec + 1) && dev[-1] != ' ') dev--;
		end = strchr(dev, ' ');
		snprintf(msg, sizeof(msg), "fail_path %.*s", end ? (int)(end - dev) : (int)strlen(dev), dev);
		if (dm_message(dm_names[i], msg)) { perror(dm_names[i]); rc = 1; }
	}
	return rc;
}

int main(int argc, char **argv)
{
	if (argc >= 3 && !strcmp(argv[1], "start")) {
		if (argc > 3) snprintf(base, sizeof(base), "%s", argv[3]);
		if (!strcmp(base, "/")) base[0] = 0;
		klog = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
		return start(argv[2]);
	}
	if (argc == 2 && !strcmp(argv[1], "status")) return status();
	if (argc == 2 && !strcmp(argv[1], "fail")) return fail_all();
	if (argc == 3 && !strcmp(argv[1], "sign-ppm")) {	/* test: the sign over grey, as a PPM */
		static uint32_t buf[SIGN_W * SIGN_H];
		FILE *f = fopen(argv[2], "wb");

		for (int i = 0; i < SIGN_W * SIGN_H; i++) buf[i] = 0xff505050;
		sign_render(buf, 1);
		if (!f) return 1;
		fprintf(f, "P6 %d %d 255\n", SIGN_W, SIGN_H);
		for (int i = 0; i < SIGN_W * SIGN_H; i++) {
			unsigned char rgb[3] = { buf[i] >> 16 & 255, buf[i] >> 8 & 255, buf[i] & 255 };
			fwrite(rgb, 1, 3, f);
		}
		return fclose(f) != 0;
	}
	fprintf(stderr, "usage: luxstick start DISK [DIR] | status | fail\n");
	return 2;
}
