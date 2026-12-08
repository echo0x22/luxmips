/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LUXPADMAP_H
#define LUXPADMAP_H
/* Which evdev code is which control of a USB game controller: one place for the menu and the
 * games. Three sources, the first that applies wins per control:
 *
 *  1. luxpad's map file /var/lib/luxmips/pad-VVVV-PPPP.map, lines "name key|abs code sign"
 *     (recorded on hid-generic; a controller bound to another driver reads
 *     pad-VVVV-PPPP.<driver>.map, so a map recorded on one driver never applies to another)
 *  2. a Sony controller (vendor 054c) on hid-generic: the DualSense layout as measured there
 *     (square 0x130, cross 0x131, circle 0x132, triangle 0x133, L1/R1 0x134/0x135,
 *     L2/R2 0x136/0x137, create 0x138, options 0x139, L3/R3 0x13a/0x13b, PS 0x13c, touchpad
 *     0x13d; right stick ABS_Z/ABS_RZ)
 *  3. anything else: the evdev gamepad convention, BTN_SOUTH.. and right stick ABS_RX/ABS_RY
 *     (ABS_Z/ABS_RZ when the device has no ABS_RX/ABS_RY pair). That is what a real gamepad
 *     driver (hid-playstation, ...) reports; for an unknown pad on hid-generic it is a guess
 *     that luxpad's map corrects. hid-playstation puts the touchpad click on its own
 *     "Touchpad" device as BTN_LEFT (luxpad_is_pad_touchpad) and adds a "Motion Sensors" device
 *     with ABS_X.. axes that is not a controller (luxpad_is_gamepad says no).
 */
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

enum {
	LUXPAD_CROSS, LUXPAD_CIRCLE, LUXPAD_SQUARE, LUXPAD_TRIANGLE, LUXPAD_L1, LUXPAD_R1, LUXPAD_L2, LUXPAD_R2,
	LUXPAD_OPTIONS, LUXPAD_CREATE, LUXPAD_PS, LUXPAD_TOUCHPAD, LUXPAD_L3, LUXPAD_R3, LUXPAD_NBTN
};

struct luxpad_map {
	int btn[LUXPAD_NBTN];		/* EV_KEY codes; 0 = this device has no such button */
	int lx, ly, rx, ry, hx, hy;	/* EV_ABS codes, all within 0..ABS_CNT-1 */
	unsigned short vendor, product;
	int from_file;			/* luxpad's map file was read */
	char driver[32];		/* kernel driver bound to the device, "" if none (uinput) */
};

#ifndef LUXPAD_MAP_DIR
#define LUXPAD_MAP_DIR		"/var/lib/luxmips"
#endif
#define LUXPAD_BIT(a, n)	(((a)[(n) / 8] >> ((n) % 8)) & 1)

/* the driver behind an evdev fd ("hid-generic", "playstation", ...); "" when there is none */
static inline void luxpad_driver(int fd, char *out, size_t cap)
{
#ifdef LUXPAD_TEST_DRIVER	/* test_luxpadmap.c: a virtual device has no driver to look up */
	(void)fd;
	snprintf(out, cap, "%s", LUXPAD_TEST_DRIVER);
#else
	char path[64], link[128];
	const char *base;
	struct stat st;
	ssize_t n;

	out[0] = 0;
	if (fstat(fd, &st) || !S_ISCHR(st.st_mode))
		return;
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/device/device/driver", major(st.st_rdev), minor(st.st_rdev));
	n = readlink(path, link, sizeof(link) - 1);
	if (n <= 0)
		return;
	link[n] = 0;
	base = strrchr(link, '/');
	snprintf(out, cap, "%.*s", (int)cap - 1, base ? base + 1 : link);
#endif
}

/* A controller: sticks and controller buttons. Not the accelerometer or the touchpad a
 * controller driver registers next to it, not a tablet, not a keyboard with a volume axis. */
static inline int luxpad_is_gamepad(int fd)
{
	unsigned char ev[EV_CNT / 8 + 1] = { 0 }, keys[KEY_CNT / 8 + 1] = { 0 }, axes[ABS_CNT / 8 + 1] = { 0 },
		      prop[INPUT_PROP_CNT / 8 + 1] = { 0 };
	int c;

	if (ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev) < 0 || !LUXPAD_BIT(ev, EV_KEY) || !LUXPAD_BIT(ev, EV_ABS))
		return 0;
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes);
	ioctl(fd, EVIOCGPROP(sizeof(prop)), prop);
	if (!LUXPAD_BIT(axes, ABS_X) || !LUXPAD_BIT(axes, ABS_Y) || LUXPAD_BIT(prop, INPUT_PROP_ACCELEROMETER) ||
	    LUXPAD_BIT(keys, BTN_TOUCH) || LUXPAD_BIT(keys, BTN_TOOL_FINGER) || LUXPAD_BIT(keys, BTN_TOOL_PEN))
		return 0;
	for (c = BTN_JOYSTICK; c < BTN_DIGI; c++)	/* joystick and gamepad button ranges */
		if (LUXPAD_BIT(keys, c))
			return 1;
	return 0;
}

/* The accelerometer/gyro device of a controller. It reports at the full USB rate and nothing
 * here uses it: readers that open every input device should close this one. */
static inline int luxpad_is_motion_sensor(int fd)
{
	unsigned char prop[INPUT_PROP_CNT / 8 + 1] = { 0 };

	ioctl(fd, EVIOCGPROP(sizeof(prop)), prop);
	return LUXPAD_BIT(prop, INPUT_PROP_ACCELEROMETER);
}

/* hid-playstation's "Touchpad" device: its BTN_LEFT is the controller's touchpad click */
static inline int luxpad_is_pad_touchpad(int fd)
{
	unsigned char keys[KEY_CNT / 8 + 1] = { 0 }, prop[INPUT_PROP_CNT / 8 + 1] = { 0 };
	char drv[32];

	luxpad_driver(fd, drv, sizeof(drv));
	if (strcmp(drv, "playstation"))
		return 0;
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	ioctl(fd, EVIOCGPROP(sizeof(prop)), prop);
	return LUXPAD_BIT(prop, INPUT_PROP_BUTTONPAD) && LUXPAD_BIT(keys, BTN_LEFT);
}

/* where luxpad's map for this controller lives (see the top of the file) */
static inline void luxpad_map_path(const struct luxpad_map *m, char *out, size_t cap)
{
	if (!m->driver[0] || !strcmp(m->driver, "hid-generic"))
		snprintf(out, cap, "%s/pad-%04x-%04x.map", LUXPAD_MAP_DIR, m->vendor, m->product);
	else
		snprintf(out, cap, "%s/pad-%04x-%04x.%s.map", LUXPAD_MAP_DIR, m->vendor, m->product, m->driver);
}

static inline void luxpad_map_load(int fd, struct luxpad_map *m)
{
	static const char *const names[LUXPAD_NBTN] = { "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
							"options", "create", "ps", "touchpad", "l3", "r3" };
	static const int generic[LUXPAD_NBTN] = { 0x131, 0x132, 0x130, 0x133, 0x134, 0x135, 0x136, 0x137,
						  0x139, 0x138, 0x13c, 0x13d, 0x13a, 0x13b };
	static const int gamepad[LUXPAD_NBTN] = { BTN_SOUTH, BTN_EAST, BTN_WEST, BTN_NORTH, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
						  BTN_START, BTN_SELECT, BTN_MODE, 0, BTN_THUMBL, BTN_THUMBR };
	unsigned char axes[ABS_CNT / 8 + 1] = { 0 };
	unsigned short id[4] = { 0 };
	char path[128], name[32], kind[8];
	int i, code, sign, measured;
	FILE *f;

	memset(m, 0, sizeof(*m));
	ioctl(fd, EVIOCGID, id);
	m->vendor = id[1];
	m->product = id[2];
	luxpad_driver(fd, m->driver, sizeof(m->driver));
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes);
	measured = !strcmp(m->driver, "hid-generic") && m->vendor == 0x054c;
	memcpy(m->btn, measured ? generic : gamepad, sizeof(m->btn));
	m->lx = ABS_X; m->ly = ABS_Y;
	if (measured || !LUXPAD_BIT(axes, ABS_RX) || !LUXPAD_BIT(axes, ABS_RY))
		m->rx = ABS_Z, m->ry = ABS_RZ;
	else
		m->rx = ABS_RX, m->ry = ABS_RY;
	m->hx = ABS_HAT0X; m->hy = ABS_HAT0Y;

	luxpad_map_path(m, path, sizeof(path));
	f = fopen(path, "r");
	if (!f)
		return;
	m->from_file = 1;
	while (fscanf(f, "%31s %7s %d %d", name, kind, &code, &sign) == 4) {
		if (!strcmp(kind, "key")) {
			if (code <= 0 || code >= KEY_CNT)
				continue;
			for (i = 0; i < LUXPAD_NBTN; i++)
				if (!strcmp(name, names[i]))
					m->btn[i] = code;
		} else if (!strcmp(kind, "abs")) {
			/* the file names one axis of a pair: code - 1 and code + 1 must be axes too */
			if (code < 1 || code >= ABS_CNT - 1)
				continue;
			if (!strcmp(name, "left_up"))
				m->ly = code, m->lx = code - 1;
			else if (!strcmp(name, "right_right"))
				m->rx = code, m->ry = code == ABS_Z ? ABS_RZ : code + 1;
			else if (!strcmp(name, "dpad_up"))
				m->hy = code, m->hx = code - 1;
		}
	}
	fclose(f);
}

#endif
