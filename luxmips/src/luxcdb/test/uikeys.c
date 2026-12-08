/* SPDX-License-Identifier: GPL-2.0-only */
/* uikeys: scripted keys for device tests of LuxMenu (DESIGN-content.md 17.4), through a temporary
 * uinput device that LuxMenu reads like any other input device.
 *   uikeys [--pad] [--delay MS] KEY...    KEY: up down left right ok back play menu home
 *                                         hold-ok (2.5 s), wait (1 s), wait5 (5 s)
 * Without --pad the device is a remote/keyboard (KEY_UP.., KEY_OK, KEY_BACK, KEY_PLAY, KEY_COMPOSE,
 * KEY_HOMEPAGE); with --pad a DualSense-like gamepad (D-pad hat, cross, circle, triangle, options,
 * PS, two sticks), so the controller path (luxpadmap.h, triangle = PLAY) is the one exercised. */
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fd;

static void emit(int type, int code, int value)
{
	struct input_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.type = (unsigned short)type;
	ev.code = (unsigned short)code;
	ev.value = value;
	if (write(fd, &ev, sizeof(ev)) != (ssize_t)sizeof(ev))
		perror("uikeys: write");
}

static void syn(void)
{
	emit(EV_SYN, SYN_REPORT, 0);
}

static void ms(int n)
{
	struct timespec t = { n / 1000, (long)(n % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static void press(int code, int hold)
{
	emit(EV_KEY, code, 1);
	syn();
	ms(hold);
	emit(EV_KEY, code, 0);
	syn();
}

static void hat(int axis, int v)
{
	emit(EV_ABS, axis, v);
	syn();
	ms(90);
	emit(EV_ABS, axis, 0);
	syn();
}

int main(int argc, char **argv)
{
	struct uinput_setup us;
	int pad = 0, delay = 400, i = 1;
	static const int keys[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK, KEY_ENTER, KEY_BACK, KEY_PLAY,
				    KEY_COMPOSE, KEY_HOMEPAGE };
	static const int btns[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_START, BTN_MODE };

	for (; i < argc && argv[i][0] == '-'; i++) {
		if (!strcmp(argv[i], "--pad"))
			pad = 1;
		else if (!strcmp(argv[i], "--delay") && i + 1 < argc)
			delay = atoi(argv[++i]);
	}
	fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		perror("uikeys: /dev/uinput");
		return 1;
	}
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	if (pad) {
		struct uinput_abs_setup a;
		static const int axes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_HAT0X, ABS_HAT0Y };

		ioctl(fd, UI_SET_EVBIT, EV_ABS);
		for (size_t k = 0; k < sizeof(btns) / sizeof(btns[0]); k++)
			ioctl(fd, UI_SET_KEYBIT, btns[k]);
		for (size_t k = 0; k < sizeof(axes) / sizeof(axes[0]); k++) {
			memset(&a, 0, sizeof(a));
			a.code = (unsigned short)axes[k];
			a.absinfo.minimum = axes[k] >= ABS_HAT0X ? -1 : 0;
			a.absinfo.maximum = axes[k] >= ABS_HAT0X ? 1 : 255;
			a.absinfo.value = axes[k] >= ABS_HAT0X ? 0 : 128;
			ioctl(fd, UI_SET_ABSBIT, axes[k]);
			ioctl(fd, UI_ABS_SETUP, &a);
		}
	} else {
		for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
			ioctl(fd, UI_SET_KEYBIT, keys[k]);
	}
	memset(&us, 0, sizeof(us));
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor = pad ? 0x054c : 0x1209;
	us.id.product = pad ? 0x0ce6 : 0x4c58;
	snprintf(us.name, sizeof(us.name), "%s", pad ? "uikeys test pad" : "uikeys test remote");
	if (ioctl(fd, UI_DEV_SETUP, &us) || ioctl(fd, UI_DEV_CREATE)) {
		perror("uikeys: create");
		return 1;
	}
	ms(1500);	/* LuxMenu finds the new device through inotify */
	for (; i < argc; i++) {
		const char *k = argv[i];

		if (!strcmp(k, "wait"))
			ms(1000);
		else if (!strcmp(k, "wait5"))
			ms(5000);
		else if (pad) {
			if (!strcmp(k, "up")) hat(ABS_HAT0Y, -1);
			else if (!strcmp(k, "down")) hat(ABS_HAT0Y, 1);
			else if (!strcmp(k, "left")) hat(ABS_HAT0X, -1);
			else if (!strcmp(k, "right")) hat(ABS_HAT0X, 1);
			else if (!strcmp(k, "ok")) press(BTN_SOUTH, 90);
			else if (!strcmp(k, "hold-ok")) press(BTN_SOUTH, 2500);
			else if (!strcmp(k, "back")) press(BTN_EAST, 90);
			else if (!strcmp(k, "play")) press(BTN_NORTH, 90);
			else if (!strcmp(k, "menu")) press(BTN_START, 90);
			else if (!strcmp(k, "home")) press(BTN_MODE, 90);
			else fprintf(stderr, "uikeys: unknown key %s\n", k);
		} else {
			if (!strcmp(k, "up")) press(KEY_UP, 90);
			else if (!strcmp(k, "down")) press(KEY_DOWN, 90);
			else if (!strcmp(k, "left")) press(KEY_LEFT, 90);
			else if (!strcmp(k, "right")) press(KEY_RIGHT, 90);
			else if (!strcmp(k, "ok")) press(KEY_OK, 90);
			else if (!strcmp(k, "hold-ok")) press(KEY_OK, 2500);
			else if (!strcmp(k, "back")) press(KEY_BACK, 90);
			else if (!strcmp(k, "play")) press(KEY_PLAY, 90);
			else if (!strcmp(k, "menu")) press(KEY_COMPOSE, 90);
			else if (!strcmp(k, "home")) press(KEY_HOMEPAGE, 90);
			else fprintf(stderr, "uikeys: unknown key %s\n", k);
		}
		ms(delay);
	}
	ms(300);
	ioctl(fd, UI_DEV_DESTROY);
	close(fd);
	return 0;
}
