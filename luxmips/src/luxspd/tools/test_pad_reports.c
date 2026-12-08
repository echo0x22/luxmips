/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Feed completed evdev reports through the same drain loop the game uses. */
#include "../ls_input.c"
#undef NDEBUG			/* the checks below are the test: they must never compile away */
#include <assert.h>

int ls_standin = 1;
volatile int ls_quiet;
int ls_ctx = -1, ls_ctx_pad;	/* ls_panel.c: no game context yet, as at the start */
uint32_t ls_now_ms(void) { return 1200; }
void ls_legend_reset(void) {}
void ls_display_flush(void) {}
void ls_panel_draw(int sel, int level, int muted)
{
	(void)sel;
	(void)level;
	(void)muted;
}

static void send_event(int fd, int type, int code, int value)
{
	struct input_event ev = { .type = type, .code = code, .value = value };
	assert(write(fd, &ev, sizeof(ev)) == sizeof(ev));
}

static void hat_report(int fd, int x, int y)
{
	send_event(fd, EV_ABS, ABS_HAT0X, x);
	send_event(fd, EV_ABS, ABS_HAT0Y, y);
	send_event(fd, EV_SYN, SYN_REPORT, 0);
}

static void expect_button(int code, int value)
{
	int32_t ev[4];
	assert(ls_poll(ev) == 1);
	assert(ev[0] == LS_EV_PAD_BUTTON && ev[1] == code && ev[2] == value);
}

static void test_batched_hat(void)
{
	int ends[2];
	int32_t ev[4];
	assert(pipe(ends) == 0);
	assert(fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0);
	devs[0] = (struct dev){ .fd = ends[0], .kind = DEV_PAD };
	ndev = use_devices = 1;
	last_scan = ls_now_ms();
	pad.dev = 0;
	pad.hx = ABS_HAT0X;
	pad.hy = ABS_HAT0Y;
	pad.code[PB_CROSS] = BTN_SOUTH;

	/* One game poll sees a diagonal, a held report, a reversal and release. */
	hat_report(ends[1], -1, -1);
	hat_report(ends[1], -1, -1);
	hat_report(ends[1], 1, 1);
	send_event(ends[1], EV_KEY, BTN_SOUTH, 1);
	hat_report(ends[1], 0, 0);
	send_event(ends[1], EV_KEY, BTN_SOUTH, 0);
	send_event(ends[1], EV_SYN, SYN_REPORT, 0);
	expect_button(PB_DLEFT, 1);
	expect_button(PB_DUP, 1);
	expect_button(PB_DLEFT, 0);
	expect_button(PB_DRIGHT, 1);
	expect_button(PB_DUP, 0);
	expect_button(PB_DDOWN, 1);
	expect_button(PB_CROSS, 1);
	expect_button(PB_DRIGHT, 0);
	expect_button(PB_DDOWN, 0);
	expect_button(PB_CROSS, 0);
	assert(ls_poll(ev) == 0);
	close(ends[0]);
	close(ends[1]);
	puts("SPD input: all four D-pad directions and Cross survive a single game poll");
}

/* Read capabilities and calibration from a connected hid-playstation gamepad.
 * The report stream is a pipe. No grabs, injected kernel events or output reports. */
static void test_dualsense(const char *path)
{
	static const struct { int evcode, logical; } buttons[] = {
		{BTN_SOUTH, PB_CROSS}, {BTN_EAST, PB_CIRCLE}, {BTN_WEST, PB_SQUARE},
		{BTN_NORTH, PB_TRIANGLE}, {BTN_TL, PB_L1}, {BTN_TR, PB_R1},
		{BTN_TL2, PB_L2}, {BTN_TR2, PB_R2}, {BTN_START, PB_OPTIONS},
		{BTN_SELECT, PB_CREATE}, {BTN_THUMBL, PB_L3}, {BTN_THUMBR, PB_R3}
	};
	static const int sticks[] = {ABS_X, ABS_Y, ABS_RX, ABS_RY};
	unsigned char keys[KEY_CNT / 8 + 1] = {0};
	char driver[32];
	struct input_id id;
	int ends[2], fd = open(path, O_RDONLY | O_NONBLOCK);
	int32_t ev[4];
	size_t i;

	if (fd < 0) { perror(path); exit(1); }
	assert(ioctl(fd, EVIOCGID, &id) >= 0 && id.vendor == 0x054c);
	luxpad_driver(fd, driver, sizeof(driver));
	assert(!strcmp(driver, "playstation") && luxpad_is_gamepad(fd));
	assert(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) >= 0);
	assert(pipe(ends) == 0 && fcntl(ends[0], F_SETFL, O_NONBLOCK) == 0);
	devs[0] = (struct dev){ .fd = ends[0], .kind = DEV_PAD };
	ndev = use_devices = 1;
	last_scan = ls_now_ms();
	pad_open(fd, 0);
	close(fd);

	/* Start replay at neutral wherever the physical sticks happen to rest. */
	for (i = 0; i < sizeof(sticks) / sizeof(sticks[0]); i++) {
		int code = sticks[i];
		assert(pad.max[code] > pad.min[code]);
		pad.val[code] = (pad.min[code] + pad.max[code] + 1) / 2;
	}
	pad.val[ABS_HAT0X] = pad.val[ABS_HAT0Y] = 0;
	assert(ls_poll(ev) && ev[0] == LS_EV_PAD_CONNECT && ev[2] == 1);
	assert(!ls_poll(ev));
	for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) {
		int code = buttons[i].evcode;
		assert(LUXPAD_BIT(keys, code));
		send_event(ends[1], EV_KEY, code, 1);
		send_event(ends[1], EV_SYN, SYN_REPORT, 0);
		send_event(ends[1], EV_KEY, code, 0);
		send_event(ends[1], EV_SYN, SYN_REPORT, 0);
		expect_button(buttons[i].logical, 1);
		expect_button(buttons[i].logical, 0);
		assert(!ls_poll(ev));
	}
	for (i = 0; i < sizeof(sticks) / sizeof(sticks[0]); i++) {
		int code = sticks[i], center = (pad.min[code] + pad.max[code] + 1) / 2;
		const int raw[] = {pad.min[code], pad.max[code], center};
		const int expected[] = {-1000, 1000, 0};
		for (int j = 0; j < 3; j++) {
			send_event(ends[1], EV_ABS, code, raw[j]);
			send_event(ends[1], EV_SYN, SYN_REPORT, 0);
			assert(ls_poll(ev) && ev[0] == LS_EV_PAD_AXIS && ev[1] == (int)i && ev[2] == expected[j]);
			assert(!ls_poll(ev));
		}
	}
	assert(pad.min[ABS_HAT0X] == -1 && pad.max[ABS_HAT0X] == 1);
	assert(pad.min[ABS_HAT0Y] == -1 && pad.max[ABS_HAT0Y] == 1);
	hat_report(ends[1], -1, 1);
	hat_report(ends[1], 1, -1);
	hat_report(ends[1], 0, 0);
	expect_button(PB_DLEFT, 1);
	expect_button(PB_DDOWN, 1);
	expect_button(PB_DLEFT, 0);
	expect_button(PB_DRIGHT, 1);
	expect_button(PB_DDOWN, 0);
	expect_button(PB_DUP, 1);
	expect_button(PB_DRIGHT, 0);
	expect_button(PB_DUP, 0);
	assert(!ls_poll(ev));
	assert(LUXPAD_BIT(keys, BTN_MODE));
	send_event(ends[1], EV_KEY, BTN_MODE, 1);
	send_event(ends[1], EV_SYN, SYN_REPORT, 0);
	poll_devices(ls_now_ms());
	assert(panel_request);
	panel_request = 0;
	close(ends[0]);
	close(ends[1]);
	puts("SPD: connected gamepad capabilities + replay: 12 buttons, four directions, four stick axes and PS passed");
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--dualsense")) test_dualsense(argv[2]);
	else if (argc == 1) test_batched_hat();
	else { fprintf(stderr, "usage: %s [--dualsense GAMEPAD_EVENT_NODE]\n", argv[0]); return 2; }
	return 0;
}
