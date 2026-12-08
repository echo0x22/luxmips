/* SPDX-License-Identifier: GPL-2.0-only */
/* Host check of luxpadmap.h: map file parsing and bounds, file naming per driver, the two built-in
 * layouts, and device classification on virtual evdev devices (uinput) shaped like a DualSense on
 * hid-generic and on hid-playstation (controller + "Motion Sensors" + "Touchpad").
 *
 *   cc -O2 -Wall -Wextra -o /tmp/test_luxpadmap test_luxpadmap.c && /tmp/test_luxpadmap
 *
 * The uinput part needs write access to /dev/uinput (group input) and is skipped without it. The
 * virtual devices never send an event and live for a few milliseconds. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdlib.h>

static char test_dir[64], test_driver[32];
#define LUXPAD_MAP_DIR		test_dir
#define LUXPAD_TEST_DRIVER	test_driver
#include "luxpadmap.h"

static int failed;
#define CHECK(c)	do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed = 1; } } while (0)

static void write_map(const char *name, const char *text)
{
	char path[128];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", test_dir, name);
	f = fopen(path, "w");
	if (!f) {
		perror(path);
		exit(2);
	}
	fputs(text, f);
	fclose(f);
}

static void test_layouts_and_files(void)
{
	struct luxpad_map m, n;
	char path[128];
	int fd = open("/dev/null", O_RDONLY);	/* no evdev: id 0000:0000 */

	/* no file, not a Sony controller, no axes at all: the gamepad convention, right stick on
	 * ABS_Z/ABS_RZ for want of an ABS_RX/ABS_RY pair; the same whatever the driver */
	strcpy(test_driver, "hid-generic");
	luxpad_map_load(fd, &m);
	CHECK(!m.from_file && m.btn[LUXPAD_CROSS] == BTN_SOUTH && m.btn[LUXPAD_CIRCLE] == BTN_EAST);
	CHECK(m.btn[LUXPAD_SQUARE] == BTN_WEST && m.btn[LUXPAD_TRIANGLE] == BTN_NORTH && m.btn[LUXPAD_PS] == BTN_MODE);
	CHECK(m.btn[LUXPAD_OPTIONS] == BTN_START && m.btn[LUXPAD_CREATE] == BTN_SELECT && m.btn[LUXPAD_TOUCHPAD] == 0);
	CHECK(m.lx == ABS_X && m.ly == ABS_Y && m.rx == ABS_Z && m.ry == ABS_RZ && m.hx == ABS_HAT0X && m.hy == ABS_HAT0Y);
	test_driver[0] = 0;			/* uinput and the like */
	luxpad_map_load(fd, &n);
	CHECK(!memcmp(m.btn, n.btn, sizeof(m.btn)) && n.rx == ABS_Z);

	/* file names: a map recorded on hid-generic never applies to another driver */
	memset(&m, 0, sizeof(m));
	m.vendor = 0x054c; m.product = 0x0ce6;
	strcpy(m.driver, "hid-generic");
	luxpad_map_path(&m, path, sizeof(path));
	CHECK(!strcmp(path + strlen(test_dir), "/pad-054c-0ce6.map"));
	strcpy(m.driver, "playstation");
	luxpad_map_path(&m, path, sizeof(path));
	CHECK(!strcmp(path + strlen(test_dir), "/pad-054c-0ce6.playstation.map"));

	/* a recorded map wins per control; lines that would index outside the axis tables,
	 * unknown names and impossible key codes are skipped */
	write_map("pad-0000-0000.map",
		  "cross key 304 0\n" "circle key 99999 0\n" "square key -4 0\n" "bogus key 310 0\n"
		  "left_up abs 5 -1\n" "right_right abs 2 1\n" "dpad_up abs 5000 -1\n" "dpad_up abs 0 -1\n"
		  "l3 key 317 0\n" "left_up abs -3 -1\n" "right_right abs 63 1\n");
	strcpy(test_driver, "hid-generic");
	luxpad_map_load(fd, &m);
	CHECK(m.from_file && m.btn[LUXPAD_CROSS] == 304 && m.btn[LUXPAD_CIRCLE] == BTN_EAST && m.btn[LUXPAD_SQUARE] == BTN_WEST);
	CHECK(m.btn[LUXPAD_L3] == 317 && m.ly == 5 && m.lx == 4 && m.rx == ABS_Z && m.ry == ABS_RZ);
	CHECK(m.hx == ABS_HAT0X && m.hy == ABS_HAT0Y);
	strcpy(test_driver, "playstation");	/* that file is for hid-generic */
	luxpad_map_load(fd, &m);
	CHECK(!m.from_file && m.btn[LUXPAD_CROSS] == BTN_SOUTH && m.ly == ABS_Y);
	write_map("pad-0000-0000.playstation.map", "cross key 305 0\n" "right_right abs 9 1\n");
	luxpad_map_load(fd, &m);
	CHECK(m.from_file && m.btn[LUXPAD_CROSS] == 305 && m.rx == 9 && m.ry == 10);
	CHECK(m.lx >= 0 && m.ly < ABS_CNT && m.rx < ABS_CNT && m.ry < ABS_CNT && m.hx >= 0 && m.hy < ABS_CNT);
	close(fd);
}

/* ---- virtual devices -------------------------------------------------------------------- */
struct shape {
	const char *name;
	unsigned short vendor;
	int key_from, key_to;		/* inclusive range, 0 = none */
	int keys[8];			/* and single keys, 0-terminated */
	int abs[16];			/* -1-terminated */
	int props[4];			/* -1-terminated */
};

static int make_device(const struct shape *s, int *ui_out)
{
	struct uinput_setup us;
	char sysname[64] = "", path[128], node[300] = "";
	int ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC), i, fd = -1;
	FILE *p;

	if (ui < 0)
		return -1;
	ioctl(ui, UI_SET_EVBIT, EV_KEY);
	for (i = s->key_from; s->key_from && i <= s->key_to; i++)
		ioctl(ui, UI_SET_KEYBIT, i);
	for (i = 0; s->keys[i]; i++)
		ioctl(ui, UI_SET_KEYBIT, s->keys[i]);
	for (i = 0; s->abs[i] >= 0; i++) {
		struct uinput_abs_setup a = { .code = (unsigned short)s->abs[i], .absinfo = { .minimum = 0, .maximum = 255, .value = 128 } };

		ioctl(ui, UI_SET_EVBIT, EV_ABS);
		ioctl(ui, UI_ABS_SETUP, &a);
	}
	for (i = 0; s->props[i] >= 0; i++)
		ioctl(ui, UI_SET_PROPBIT, s->props[i]);
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor = s->vendor;
	us.id.product = 0x0ce6;
	snprintf(us.name, sizeof(us.name), "luxpadmap test %s", s->name);
	if (ioctl(ui, UI_DEV_SETUP, &us) || ioctl(ui, UI_DEV_CREATE) || ioctl(ui, UI_GET_SYSNAME(sizeof(sysname)), sysname) < 0) {
		close(ui);
		return -1;
	}
	snprintf(path, sizeof(path), "ls /sys/devices/virtual/input/%s 2>/dev/null | grep '^event'", sysname);
	p = popen(path, "r");
	if (p) {
		if (fscanf(p, "%63s", sysname) == 1)
			snprintf(node, sizeof(node), "/dev/input/%s", sysname);
		pclose(p);
	}
	for (i = 0; i < 100 && node[0] && fd < 0; i++) {	/* udev sets the group a moment later */
		fd = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			usleep(20000);
	}
	*ui_out = ui;
	return fd;
}

static void drop_device(int fd, int ui)
{
	if (fd >= 0)
		close(fd);
	ioctl(ui, UI_DEV_DESTROY);
	close(ui);
}

static int test_classification(void)
{
	static const struct shape ds_generic = { "DualSense hid-generic", 0x054c, 0x130, 0x13e, { 0 },
		{ ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y, -1 }, { -1 } };
	static const struct shape ds_pad = { "DualSense", 0x054c, 0, 0,
		{ BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_MODE, 0 },
		{ ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y, -1 }, { -1 } };
	static const struct shape ds_sensors = { "DualSense Motion Sensors", 0x054c, 0, 0, { 0 },
		{ ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, -1 }, { INPUT_PROP_ACCELEROMETER, -1 } };
	static const struct shape ds_touchpad = { "DualSense Touchpad", 0x054c, 0, 0, { BTN_LEFT, BTN_TOUCH, BTN_TOOL_FINGER, 0 },
		{ ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y, -1 }, { INPUT_PROP_POINTER, INPUT_PROP_BUTTONPAD, -1 } };
	static const struct shape keyboard = { "keyboard with a volume axis", 0x1234, KEY_ESC, KEY_F12, { 0 }, { ABS_VOLUME, -1 }, { -1 } };
	static const struct shape remote = { "remote", 0x1234, 0, 0, { KEY_OK, KEY_MENU, KEY_HOME, KEY_UP, 0 }, { -1 }, { -1 } };
	static const struct shape old_joystick = { "joystick", 0x1234, BTN_TRIGGER, BTN_BASE4, { 0 }, { ABS_X, ABS_Y, -1 }, { -1 } };
	/* another maker's pad on hid-generic: buttons from 0x130 up, right stick on ABS_Z/ABS_RZ or,
	 * when it has that pair, ABS_RX/ABS_RY */
	static const struct shape other_z = { "pad with Z/RZ", 0x0079, 0x130, 0x13b, { 0 },
		{ ABS_X, ABS_Y, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y, -1 }, { -1 } };
	static const struct shape other_rx = { "pad with RX/RY", 0x0079, 0x130, 0x13b, { 0 },
		{ ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y, -1 }, { -1 } };
	/* cross and right-stick x expected without a map file */
	static const struct { const struct shape *s; const char *driver; int pad, sensor, touch, cross, rx; } cases[] = {
		{ &ds_generic, "hid-generic", 1, 0, 0, 0x131, ABS_Z }, { &ds_pad, "playstation", 1, 0, 0, BTN_SOUTH, ABS_RX },
		{ &ds_sensors, "playstation", 0, 1, 0, 0, 0 }, { &ds_touchpad, "playstation", 0, 0, 1, 0, 0 },
		{ &ds_touchpad, "hid-generic", 0, 0, 0, 0, 0 },	/* some other touchpad: not a controller's */
		{ &keyboard, "hid-generic", 0, 0, 0, 0, 0 }, { &remote, "", 0, 0, 0, 0, 0 },
		{ &old_joystick, "hid-generic", 1, 0, 0, BTN_SOUTH, ABS_Z },
		{ &other_z, "hid-generic", 1, 0, 0, BTN_SOUTH, ABS_Z }, { &other_rx, "hid-generic", 1, 0, 0, BTN_SOUTH, ABS_RX },
	};
	unsigned i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct luxpad_map m;
		int ui = -1, fd = make_device(cases[i].s, &ui);

		if (fd < 0) {
			if (ui >= 0)
				drop_device(-1, ui);
			return -1;
		}
		strcpy(test_driver, cases[i].driver);
		if (luxpad_is_gamepad(fd) != cases[i].pad || luxpad_is_motion_sensor(fd) != cases[i].sensor ||
		    luxpad_is_pad_touchpad(fd) != cases[i].touch) {
			printf("FAIL classification of \"%s\" on %s: gamepad %d sensor %d touchpad %d\n", cases[i].s->name,
			       cases[i].driver, luxpad_is_gamepad(fd), luxpad_is_motion_sensor(fd), luxpad_is_pad_touchpad(fd));
			failed = 1;
		}
		luxpad_map_load(fd, &m);
		CHECK(m.vendor == cases[i].s->vendor && m.product == 0x0ce6 && !strcmp(m.driver, cases[i].driver));
		if (cases[i].pad && (m.btn[LUXPAD_CROSS] != cases[i].cross || m.rx != cases[i].rx)) {
			printf("FAIL layout of \"%s\" on %s: cross 0x%x right stick x %d\n", cases[i].s->name, cases[i].driver,
			       m.btn[LUXPAD_CROSS], m.rx);
			failed = 1;
		}
		drop_device(fd, ui);
	}
	return 0;
}

int main(void)
{
	char cmd[96];
	int skipped;

	strcpy(test_dir, "/tmp/luxpadmap-test-XXXXXX");
	if (!mkdtemp(test_dir)) {
		perror("mkdtemp");
		return 2;
	}
	test_layouts_and_files();
	skipped = test_classification();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", test_dir);
	if (system(cmd))
		failed = 1;
	if (failed)
		return 1;
	printf("PASS layouts per driver, map file bounds and naming%s\n",
	       skipped ? "; virtual devices SKIPPED (no access to /dev/uinput)" : ", controller/sensors/touchpad classification");
	return 0;
}
