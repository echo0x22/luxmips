/* SPDX-License-Identifier: GPL-2.0-only */
/* Simulate DE shadow + active banks independently; never map hardware. */
#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int fake_ioctl(int, unsigned long, ...);
static void (*on_sleep)(void);
static unsigned sleeps;
static int fake_usleep(useconds_t us) { (void)us; sleeps++; if (on_sleep) on_sleep(); return 0; }
#define ioctl fake_ioctl
#define usleep fake_usleep
#define main viewer_main
#include "luxhdmi.c"
#undef main
#undef ioctl
#undef usleep

static uint32_t regs[1024];
static struct hrx_present_frame offered;
static struct hrx_present_done completion;
static int done_errno, frame_errno, enable_errno;
static unsigned enable_calls;
static unsigned done_calls, frame_calls;

static int fake_ioctl(int fd, unsigned long cmd, ...)
{
	assert(fd == 9);
	va_list ap;
	va_start(ap, cmd);
	int error;
	if (cmd == HRX_PRESENT_ENABLE) {
		assert(va_arg(ap, int) == 0);
		enable_calls++;
		error = enable_errno;
	} else if (cmd == HRX_PRESENT_FRAME) {
		frame_calls++;
		struct hrx_present_frame *f = va_arg(ap, struct hrx_present_frame *);
		*f = offered;
		error = frame_errno;
	} else {
		assert(cmd == HRX_PRESENT_DONE);
		done_calls++;
		completion = *va_arg(ap, struct hrx_present_done *);
		error = done_errno;
	}
	va_end(ap);
	errno = error;
	return error ? -1 : 0;
}

static void latch(void)
{
	for (unsigned r = 0x164; r <= 0x190; r += 4) VP_WR(r + 0x800, VP_RD(r));
}

static void mode(int w, int h)
{
	struct hdmi_status status = { .state = "locked", .format = "tile0-422", .vin = 1, .w = w, .h = h };
	struct hdmi_sharpness sharpness = { .grade = -1, .saved = -1 };
	struct fenced_present p = {0};
	unsigned width = w, stride = w * ((h + 15) & ~15);
	int shown = 0;

	memset(regs, 0, sizeof(regs));
	done_calls = frame_calls = 0;
	frame_errno = EAGAIN;
	offered = (struct hrx_present_frame){100, HRX_PRESENT_BASE, HRX_PRESENT_BASE + stride, w, h};
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && !shown && !p.frame.token);
	frame_errno = 0;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && shown && !done_calls);
	/* Do not release the other page just because the top luma address changed. */
	VP_WR(0x990, HDMI_PLANE_ON);
	VP_WR(0x964, offered.y);
	VP_WR(0x968, offered.y);
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && !done_calls);
	VP_WR(0x96c, offered.c);
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && !done_calls);
	latch();
	done_errno = EAGAIN;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && done_calls == 1 && p.frame.token == 100);
	done_errno = 0;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 1 && frame_calls == 2 && !p.frame.token);
	assert(completion.token == 100 && completion.active_y == offered.y && completion.active_c == offered.c && p.displayed == 1);
	/* Next capture goes to the second slot. Do not ACK if the source dies
	 * between the shadow submission and its active latch. */
	offered.y += HRX_PRESENT_SLOT_BYTES;
	offered.c += HRX_PRESENT_SLOT_BYTES;
	offered.token++;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && VP_RD(0x164) == offered.y);
	status.vin = 0;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && !shown && done_calls == 2);
	assert(!plane_idle());
	latch();
	assert(plane_idle());
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 1 && p.hidden == 1);
	assert(completion.token == 101 && !completion.active_y && !completion.active_c);

	/* Mode change/explicit hide both retire the old ticket with the plane
	 * confirmed off. Kernel-side rejection never increments the ACK count. */
	offered.token++;
	status.vin = 1;
	status.w = 640;
	done_errno = ESTALE;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && !p.frame.token && p.hidden == 1);
	done_errno = 0;
	status.w = w;
	assert(fenced_frame(9, &p, &status, 0, &shown, &width, &sharpness) == 1 && !shown);
	offered.token++;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 0 && shown);
	latch();
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == 1 && p.displayed == 2);
	assert(completion.active_y == HRX_PRESENT_BASE + HRX_PRESENT_SLOT_BYTES);

	frame_errno = ENOTTY;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == -1 && errno == ENOTTY);
	frame_errno = 0;
	offered.c++;
	assert(fenced_frame(9, &p, &status, 1, &shown, &width, &sharpness) == -1 && errno == EPROTO);
	offered.c--;
	offered.y++;
	assert(!valid_frame(&offered));
	offered.y--;
	offered.width = 2048;
	assert(!valid_frame(&offered));
}

/* fenced_round(): the DE latch arrives while it spins, never, or with a failing ACK. */
static unsigned latch_after;
static int fail_ack;
static void latch_later(void)
{
	if (!latch_after || --latch_after) return;
	latch();
	frame_errno = EAGAIN; /* no further capture is ready yet */
	if (fail_ack) done_errno = EIO;
}

static void rounds(void)
{
	struct hdmi_status status = { .state = "locked", .format = "tile0-422", .vin = 1, .w = 1280, .h = 720 };
	struct hdmi_sharpness sharpness = { .grade = -1, .saved = -1 };
	struct fenced_present p = {0};
	unsigned width = 1280;
	int shown = 0;

	memset(regs, 0, sizeof(regs));
	done_calls = frame_calls = 0;
	done_errno = frame_errno = 0;
	offered = (struct hrx_present_frame){200, HRX_PRESENT_BASE, HRX_PRESENT_BASE + 1280 * 720, 1280, 720};
	on_sleep = latch_later;
	latch_after = 3;
	sleeps = 0;
	assert(fenced_round(9, &p, &status, 1, &shown, &width, &sharpness) == 1);
	assert(sleeps == 3 && shown && done_calls == 1 && frame_calls == 2 && p.displayed == 1 && !p.frame.token);
	assert(completion.token == 200 && completion.active_y == offered.y);

	offered.token++;
	offered.y += HRX_PRESENT_SLOT_BYTES;
	offered.c += HRX_PRESENT_SLOT_BYTES;
	frame_errno = 0;
	latch_after = 0;
	sleeps = 0;
	assert(fenced_round(9, &p, &status, 1, &shown, &width, &sharpness) == 0);
	assert(sleeps == 45 && done_calls == 1 && p.frame.token == 201 && p.queued == 1 && VP_RD(0x164) == offered.y);

	latch_after = 2;
	fail_ack = 1;
	sleeps = 0;
	assert(fenced_round(9, &p, &status, 1, &shown, &width, &sharpness) == -1 && errno == EIO);
	assert(sleeps == 2 && done_calls == 2 && p.displayed == 1);
	on_sleep = NULL;
	fail_ack = 0;
	done_errno = frame_errno = 0;
}

static void negotiation(void)
{
	assert(buffer_mode(0, NULL) == BUFFER_OFF && buffer_mode(0, "1") == BUFFER_OFF);
	assert(buffer_mode(1, NULL) == BUFFER_AUTO && buffer_mode(1, "") == BUFFER_AUTO);
	assert(buffer_mode(1, "1") == BUFFER_REQUIRED && buffer_mode(1, "0") == BUFFER_OFF);
	assert(negotiate_frames(9, BUFFER_OFF) == 0 && enable_calls == 0);
	assert(negotiate_frames(9, BUFFER_AUTO) == 1 && enable_calls == 1);
	assert(negotiate_frames(9, BUFFER_REQUIRED) == 1 && enable_calls == 2);
	enable_errno = ENOTTY;
	assert(negotiate_frames(9, BUFFER_AUTO) == 0);
	assert(negotiate_frames(9, BUFFER_REQUIRED) == -1 && errno == ENOTTY);
	enable_errno = EBUSY;
	assert(negotiate_frames(9, BUFFER_AUTO) == -1 && errno == EBUSY);
	enable_errno = EIO;
	assert(negotiate_frames(9, BUFFER_AUTO) == -1 && errno == EIO);
}

int main(void)
{
	negotiation();
	vp_de = regs;
	mode(1920, 1080);
	mode(1280, 720);
	rounds();
	puts("1080/720 simulated DE handoff: default negotiation, old-driver fallback, latch, loss, hide, stale tokens and invalid tickets passed");
	return 0;
}
