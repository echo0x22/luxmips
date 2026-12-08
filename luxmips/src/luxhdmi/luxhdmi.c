/* SPDX-License-Identifier: GPL-2.0-only */
/* luxhdmi: HDMI input control for LuxMIPS (driver: clean_dev/linux_modern/hdmi-rx).
 *
 *   luxhdmi status          driver state as key=value (for the menu's HDMI screen)
 *   luxhdmi connect         offer display modes over DDC; prints one result line
 *   luxhdmi watch           foreground picture, with pixel rows corrected for the panel
 *   luxhdmi watch --source-vflip  direct scanout when the source already mirrors rows
 *   luxhdmi start           enable the receiver (module must be loaded, ddc=1 for a real source)
 *   luxhdmi show            put the captured frame on the DE video plane, full screen
 *   luxhdmi hide | stop     plane off | plane off and receiver off
 *
 * The VIN writes tile mode 0 (32x16 tiles) Y + CbCr planes, 4:2:2 by default, straight into
 * physical memory. The display takes a separate complete presentation page.
 * Watch flips the two tiled planes into a back page before the DE latches it at vsync.
 * Build with make in this directory.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include "../../../clean_dev/linux_modern/hdmi-rx/hdmirx_present.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include "hdmi_status.h"
#include "hdmi_audio.h"
#include "tile_flip.h"
#include "../../../clean_dev/linux_modern/vfrt/vfrt_hdmi_client.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../luxplay/vplane.h"
#include "../luxplay/vplane_coef.h"
#include "hdmi_sharpness.h"
#include "hdmi_sharpness_hw.h"

#include "hdmi_1080_filter.h"
#include "../luxcast/vplane_coef_sharp.h"

#define COEF_PHYS 0x067ff000u
#define COEF_1080_PHYS (COEF_PHYS - 0x1000u)
#define HDMI_FHD_PLANE (1920u * 1088u)
_Static_assert(HDMI_POOL + 2 * HDMI_FHD_PLANE < COEF_1080_PHYS, "direct capture overlaps coefficients");
_Static_assert(HRX_PRESENT_BASE == HDMI_POOL &&
	       HRX_PRESENT_BASE + HRX_PRESENT_SLOTS * HRX_PRESENT_SLOT_BYTES <= COEF_1080_PHYS,
	       "capture slots overlap coefficient tables");
static const struct sockaddr_un control = { .sun_family = AF_UNIX, .sun_path = HDMI_CONTROL_PATH };
static void load_sharpness(struct hdmi_sharpness *sharpness)
{
	FILE *f = fopen(HDMI_SHARPNESS_PATH, "r");
	if (!f) return;
	int grade = hdmi_sharpness_grade(f);
	fclose(f);
	if (grade >= 0) sharpness->grade = grade;
	else fprintf(stderr, "HDMI sharpness: invalid saved grade\n");
}

static volatile sig_atomic_t interrupted;

static void interrupt(int sig)
{
	(void)sig;
	interrupted = 1;
}

/* Each qualified mode has its own table page, so a signal change can latch
 * new geometry and coefficients together without updating an on-screen table. */
static int map_de(unsigned width, unsigned height)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) return -1;
	if (!vp_de) {
		void *de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, VP_DE_PHYS);
		if (de == MAP_FAILED) { close(fd); return -1; }
		vp_de = de;
	}
	if (!width) { close(fd); return 0; }
	unsigned page = width == 1920 ? COEF_1080_PHYS : COEF_PHYS;
	uint8_t *coeff = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, page);
	close(fd);
	if (coeff == MAP_FAILED) return -1;
	memcpy(coeff, vplane_coef, sizeof(vplane_coef));
	if (vp_coef_sharp_on())	/* 4:2:2: the chroma has every row */
		vp_coef_scaler(coeff, width, height, 1280, 720, 1);
	else if (width == 1920)
		memcpy(coeff, hdmi_1080_filter, sizeof(hdmi_1080_filter));
	__sync_synchronize();
	munmap(coeff, 0x1000);
	return 0;
}

/* vp_show() of vplane.h for tile mode 0 and 4:2:2 (C vertical increment = Y increment) */
static void show(uint32_t y, uint32_t c, unsigned sw, unsigned sh)
{
	unsigned dx = 0, dy = 0, dw = 1280, dh = 720;
	uint32_t ctrl, yh = ((uint64_t)sw << 16) / dw, yv = ((uint64_t)sh << 12) / dh;
	unsigned stride = (sw + 31) >> 5, mbw = (sw + 15) >> 4;

	ctrl = VP_RD(0x190);
	VP_WR(0x190, ctrl | 1);
	VP_WR(0x160, 0);
	VP_WR(0x164, y); VP_WR(0x168, y);
	VP_WR(0x16c, c); VP_WR(0x170, c);
	VP_WR(0x178, (VP_RD(0x178) & 0xfe00ffff) | (stride << 16));
	VP_WR(0x1e0, 0);
	VP_WR(0x194, VP_RD(0x194) & ~1u);
	VP_WR(0x110, vp_pack_h(yh));
	VP_WR(0x114, vp_pack_v((int32_t)yv));
	VP_WR(0x118, vp_pack_h((((uint64_t)(sw / 2)) << 16) / dw));
	VP_WR(0x11c, vp_pack_v((int32_t)yv));
	VP_WR(0x100, 0); VP_WR(0x108, 0);
	VP_WR(0x104, 0); VP_WR(0x1c8, 0);
	VP_WR(0x10c, 0); VP_WR(0x1cc, 0);
	VP_WR(0x134, (dx + dw - 1) << 16); VP_WR(0x138, (dx + dw - 1) << 16);
	VP_WR(0x13c, 0); VP_WR(0x140, 0); VP_WR(0x144, 1); VP_WR(0x148, 1);
	VP_WR(0x174, 0);
	VP_WR(0x17c, (sh << 16) | sw);
	VP_WR(0x178, (VP_RD(0x178) & ~0x1ffu) | mbw);
	VP_WR(0x180, (dx << 16) | (dx + dw - 1));
	VP_WR(0x184, (dy << 16) | (dy + dh - 1));
	VP_WR(0x1bc, VP_RD(0x1bc) & ~1u);
	VP_WR(0x1e4, sw == 1920 ? COEF_1080_PHYS : COEF_PHYS);
	ctrl &= ~((7u << 1) | (1u << 4) | (3u << 6) | (3u << 9) | (1u << 14) | (1u << 15) | (1u << 16) |
		  (3u << 17) | (1u << 24) | (1u << 26) | (1u << 28));
	/* tile mode 0, 4:2:2, full range (VIN converts RGB to full-range YCbCr), frame fetch */
	ctrl |= (2u << 9) | (1u << 17) | (1u << 21) | (1u << 29);
	VP_WR(0x190, ctrl | 1);
	VP_WR(0x190, ctrl & ~1u);
}

_Static_assert(HDMI_OUTPUT0 == VFRT_HDMI_DST0 && HDMI_OUTPUT1 == VFRT_HDMI_DST1 &&
	       HDMI_POOL == VFRT_HDMI_SRC0 && HDMI_FRAME_BYTES == VFRT_HDMI_FRAME, "VFRT layout mismatch");
_Static_assert(HDMI_OUTPUT1 + HDMI_FRAME_BYTES <= COEF_PHYS, "HDMI output crosses scaler coefficients");
_Static_assert(HDMI_W % 32 == 0 && HDMI_H % 16 == 0, "nonintegral VIN tile grid");

struct presentation {
	const uint32_t *source;
	uint32_t *output;
	int queued; /* Last output submitted; its shadow address may not be active yet. */
	struct vfhdmi scpu;
	int scpu_late;
	unsigned copied, accelerated;
	unsigned long long copy_us, first_page, last_page;
};

static int supported(const struct hdmi_status *s, int source_vflip)
{
	unsigned plane;
	if (s->w == HDMI_W && s->h == HDMI_H)
		plane = HDMI_PLANE_BYTES;
	else if (source_vflip && s->w == 1920 && s->h == 1080)
		plane = HDMI_FHD_PLANE;
	else
		return 0;
	return !strcmp(s->format, "tile0-422") && s->y == HDMI_POOL &&
		s->plane == plane && s->c == s->y + plane;
}

static unsigned long long micros(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int presentation_open(struct presentation *p)
{
	/* /dev/mem O_SYNC maps this reserved DDR uncached on MIPS. The source
	 * mapping is read-only. These mappings cover neither VIN's spare slot
	 * nor the DE coefficient page. No cached aliases or writeback needed. */
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) return -1;
	p->source = mmap(NULL, HDMI_FRAME_BYTES, PROT_READ, MAP_SHARED, fd, HDMI_POOL);
	if (p->source != MAP_FAILED)
		p->output = mmap(NULL, 2u * HDMI_FRAME_BYTES, PROT_READ | PROT_WRITE,
				 MAP_SHARED, fd, HDMI_OUTPUT0);
	close(fd);
	if (p->source == MAP_FAILED || !p->output || p->output == MAP_FAILED) return -1;
	const char *policy = getenv("LUXHDMI_SCPU");
	if (!policy || strcmp(policy, "0"))
		vfhdmi_open(&p->scpu); /* A runtime without this opcode leaves the CPU path active. */
	fprintf(stderr, "HDMI upright: %s\n", p->scpu.open ? "SCPU tile flip" : "CPU tile flip");
	return 0;
}

/* Return 1 when a new page was queued, 0 when the DE still owns it. */
static int present(struct presentation *p, int shown)
{
	if (p->scpu_late) {
		/* A submitted writer may finish after a timeout. Never overwrite or
		 * display that partially written destination. Drop it and use the CPU. */
		if (!vfhdmi_idle(&p->scpu)) return 0;
		vfhdmi_close(&p->scpu);
		p->scpu_late = 0;
	}
	unsigned slot = p->queued < 0 ? 0u : (unsigned)(1 - p->queued);
	uint32_t addr = slot ? HDMI_OUTPUT1 : HDMI_OUTPUT0;
	if (vp_active_y() == addr) {
		if (p->queued >= 0) return 0;
		slot ^= 1;
		addr = slot ? HDMI_OUTPUT1 : HDMI_OUTPUT0;
	}
	uint32_t *dst = p->output + slot * (HDMI_FRAME_BYTES / sizeof(uint32_t));
	unsigned long long start = micros();
	int accelerated = p->scpu.open ? vfhdmi_flip(&p->scpu, HDMI_POOL, addr, HDMI_W, HDMI_H) : -1;
	if (accelerated == -2) {
		p->scpu_late = 1;
		fprintf(stderr, "HDMI tile flip timed out; deferring the output page until the job finishes\n");
		return 0;
	}
	if (!accelerated) {
		p->accelerated++;
	} else {
		for (unsigned plane = 0; plane < 2; plane++) {
			unsigned offset = plane * (HDMI_PLANE_BYTES / sizeof(uint32_t));
			hdmi_flip_plane(dst + offset, p->source + offset);
		}
	}
	__sync_synchronize(); /* All uncached pixel stores precede the DE register writes. */
	p->last_page = micros();
	p->copy_us += p->last_page - start;
	if (!p->copied) p->first_page = p->last_page;
	p->copied++;
	if (shown) vp_flip(addr, addr + HDMI_PLANE_BYTES);
	else {
		show(addr, addr + HDMI_PLANE_BYTES, HDMI_W, HDMI_H);
		vp_graphics(0);
	}
	p->queued = (int)slot;
	return 1;
}

static void presentation_close(struct presentation *p)
{
	vfhdmi_close(&p->scpu); /* Keep the video-pool lease until any late writer has retired. */
	if (p->source && p->source != MAP_FAILED) munmap((void *)p->source, HDMI_FRAME_BYTES);
	if (p->output && p->output != MAP_FAILED) munmap(p->output, 2u * HDMI_FRAME_BYTES);
	if (p->copied) {
		unsigned long long elapsed = p->last_page - p->first_page;
		unsigned long long fps10 = elapsed ? (unsigned long long)(p->copied - 1) * 10000000 / elapsed : 0;
		fprintf(stderr, "HDMI upright: %u pages (%u SCPU), %llu.%llu queued fps, mean flip %llu us\n",
			p->copied, p->accelerated, fps10 / 10, fps10 % 10, p->copy_us / p->copied);
	}
}

static time_t seconds(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

#define HDMI_DIAGNOSTIC "/sys/devices/platform/hc16xx-hdmirx/diagnostic"
#define HDMI_EVENTS "/sys/devices/platform/hc16xx-hdmirx/events"

static int lock_output(void)
{
	int fd = open("/run/lxrx.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);

	if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) {
		int error = errno;
		close(fd);
		errno = error;
		return -1;
	}
	return fd;
}

/* A completed sysfs write runs exactly one bounded HPD/DDC transaction. Read
 * its counters under the same userspace ownership as the other video clients. */
static const char *offer_modes(void)
{
	const char command[] = "edid-poll\n";
	struct hdmi_status s;
	char line[512];
	unsigned polls, restored;
	unsigned long stops, bytes;
	int rc, fd;
	FILE *f;

	if (hdmi_read_status(HDMI_STATUS, &s) || s.stream || access(HDMI_EVENTS, R_OK))
		return "unavailable";
	if (!s.plugged) return "no-source";
	if (strcmp(s.state, "off")) return "busy";
	f = fopen("/run/luxmenu.front", "r");
	if (f) {
		int menu = fgets(line, sizeof(line), f) && !strcmp(line, "state=menu\n");
		fclose(f);
		if (!menu) return "busy";
	} else if (errno != ENOENT) {
		return "unavailable";
	}
	fd = open(HDMI_DIAGNOSTIC, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return "unavailable";
	ssize_t n = write(fd, command, sizeof(command) - 1);
	int error = errno;
	close(fd);
	if (n != sizeof(command) - 1) {
		if (n < 0 && error == EBUSY) return "busy";
		if (n < 0 && error == ENOLINK) return "no-source";
		return "failed";
	}

	f = fopen(HDMI_DIAGNOSTIC, "r");
	if (!f) return "failed";
	int valid = fgets(line, sizeof(line), f) &&
		sscanf(line, "edid-poll rc=%d polls=%u read_stops=%lu fifo_bytes=%lu restored=%u",
		       &rc, &polls, &stops, &bytes, &restored) == 5 && rc == 0 && restored == 1;
	fclose(f);
	if (!valid) return "failed";
	/* The polled driver queues data only for a source read address. These
	 * counters establish a request, not that the host accepted every byte. */
	if (stops || bytes) return "requested";
	if (!polls) return "no-request";

	/* Address selection itself can be observed even without a queued byte or
	 * STOP. The driver's trace is bounded; unobserved callbacks are inconclusive. */
	f = fopen(HDMI_EVENTS, "r");
	if (!f) return "failed";
	unsigned captured = 0, addr;
	int requested = 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%*u %x", &addr) != 1) continue;
		captured++;
		if (addr == 0xa1) requested = 1;
	}
	int complete = !ferror(f) && captured == polls;
	fclose(f);
	return requested ? "requested" : complete ? "no-request" : "unknown";
}

static int connect_source(void)
{
	int lock = lock_output();
	const char *result;

	if (lock < 0) {
		result = errno == EWOULDBLOCK ? "busy" : "failed";
	} else {
		result = offer_modes();
		close(lock);
	}
	puts(result);
	return strcmp(result, "requested") && strcmp(result, "no-request");
}

/* A ticket pins a completed capture until the actual DE fetch addresses have
 * changed. The kernel checks these registers independently before accepting it. */
struct fenced_present {
	struct hrx_present_frame frame;
	int queued;
	unsigned displayed, hidden;
};

#define HDMI_PLANE_ON (1u << 21)

static int plane_idle(void)
{
	return !(VP_RD(0x190) & (HDMI_PLANE_ON | 1)) && !(VP_RD(0x990) & HDMI_PLANE_ON);
}

/* Video plane off and graphics back, once the sharpness port is restored. */
static int hide_plane(struct hdmi_sharpness *sharpness)
{
	if (hdmi_sharpness_restore(sharpness)) return -1;
	vp_off();
	vp_graphics(1);
	return 0;
}

static int valid_frame(const struct hrx_present_frame *f)
{
	if (!f->token || !hrx_present_page(f->y) || ((f->y - HRX_PRESENT_BASE) % HRX_PRESENT_SLOT_BYTES))
		return 0;
	if (!((f->width == 1920 && f->height == 1080) || (f->width == HDMI_W && f->height == HDMI_H)))
		return 0;
	return f->c == f->y + f->width * ((f->height + 15u) & ~15u);
}

/* Returns one for an accepted ticket, zero while waiting, -1 on failure.
 * On loss or hide, drain even an old-mode ticket while the plane is off. */
static int fenced_frame(int fd, struct fenced_present *p, const struct hdmi_status *s, int visible,
			int *shown, unsigned *width, struct hdmi_sharpness *sharpness)
{
	struct hrx_present_frame *f = &p->frame;
	if (!f->token) {
		struct hrx_present_frame next = {0};
		if (ioctl(fd, HRX_PRESENT_FRAME, &next) < 0) {
			if (errno == EAGAIN || errno == ESTALE || errno == EINTR) return 0;
			return -1;
		}
		if (!valid_frame(&next)) { errno = EPROTO; return -1; }
		*f = next;
		p->queued = 0;
	}
	int display = visible && s->vin && !strcmp(s->state, "locked") &&
		!strcmp(s->format, "tile0-422") && s->w == f->width && s->h == f->height;
	struct hrx_present_done done = { .token = f->token };
	if (display) {
		if (!p->queued) {
			int mode_change = *width != f->width;
			if (mode_change && map_de(f->width, f->height)) return -1;
			if (!*shown || mode_change) {
				show(f->y, f->c, f->width, f->height);
				vp_graphics(0);
				if (!*shown) hdmi_sharpness_apply(sharpness);
			} else {
				vp_flip(f->y, f->c);
			}
			*width = f->width;
			*shown = p->queued = 1;
		}
		done.active_y = VP_RD(0x964);
		done.active_c = VP_RD(0x96c);
		if (!(VP_RD(0x990) & HDMI_PLANE_ON) || done.active_y != f->y || done.active_c != f->c ||
		    VP_RD(0x968) != f->y || VP_RD(0x970) != f->c)
			return 0;
	} else {
		if (*shown) {
			if (hide_plane(sharpness)) { errno = EIO; return -1; }
			*shown = 0;
		}
		p->queued = 0;
		if (!plane_idle()) return 0;
	}
	if (ioctl(fd, HRX_PRESENT_DONE, &done) < 0) {
		if (errno == EAGAIN || errno == EINTR) return 0;
		if (errno != ESTALE) return -1;
		f->token = 0;
		return 0;
	}
	f->token = 0;
	if (display) p->displayed++;
	else p->hidden++;
	return 1;
}

/* One poll round of the completed-frame path: handle the current ticket, spin
 * briefly while the DE latches a queued page, then take the next ticket at once.
 * Same return values as fenced_frame(). */
static int fenced_round(int fd, struct fenced_present *p, const struct hdmi_status *s, int visible,
			int *shown, unsigned *width, struct hdmi_sharpness *sharpness)
{
	int accepted = fenced_frame(fd, p, s, visible, shown, width, sharpness);
	if (accepted < 0) return -1;
	if (!accepted && p->queued) {
		for (int spin = 0; spin < 45 && !interrupted; spin++) {
			usleep(350);
			accepted = fenced_frame(fd, p, s, visible, shown, width, sharpness);
			if (accepted < 0) return -1;
			if (accepted > 0) break;
		}
	}
	if (accepted > 0 && !p->frame.token) {
		int next_accepted = fenced_frame(fd, p, s, visible, shown, width, sharpness);
		if (next_accepted < 0) return -1;
		if (next_accepted > 0) accepted = next_accepted;
	}
	return accepted;
}

/* Older modules do not provide the completed-frame ABI. Explicit trial
 * requests require the ABI so a qualification run cannot measure the fallback. */
enum buffer_mode { BUFFER_OFF, BUFFER_AUTO, BUFFER_REQUIRED };

static enum buffer_mode buffer_mode(int source_vflip, const char *setting)
{
	if (!source_vflip || (setting && !strcmp(setting, "0"))) return BUFFER_OFF;
	if (setting && !strcmp(setting, "1")) return BUFFER_REQUIRED;
	return BUFFER_AUTO;
}

static int negotiate_frames(int fd, enum buffer_mode mode)
{
	if (mode == BUFFER_OFF) return 0;
	if (ioctl(fd, HRX_PRESENT_ENABLE, 0) == 0) return 1;
	if (mode == BUFFER_AUTO && errno == ENOTTY) return 0;
	return -1;
}

static int receive(int visible, int ready, int source_vflip)
{
	int lock = -1, sock = -1, session = -1, bound = 0, shown = 0, rc = 1;
	struct hdmi_status s;
	struct presentation pages = { .queued = -1 };
	struct hdmi_audio audio = { .receiver_fd = -1 };
	struct hdmi_sharpness sharpness = { .grade = -1, .saved = -1 };
	unsigned last_seen = 0, last_shown = 0;
	int have_seen = 0, have_shown = 0;
	int frame_timeout = 22; /* Cold EDID discovery can precede PHY training by several seconds. */
	int direct_used = 0;
	enum buffer_mode mode = buffer_mode(source_vflip, getenv("LUXHDMI_BUFFERED"));
	int buffered = 0;
	struct fenced_present fence = {0};
	unsigned long long next_status = 0;
	unsigned mapped_width = 0;
	time_t last_frame = seconds();
	signal(SIGINT, interrupt);
	signal(SIGTERM, interrupt);
	signal(SIGHUP, interrupt);
	if (hdmi_read_status(HDMI_STATUS, &s)) {
		fprintf(stderr, "HDMI receiver unavailable\n");
		goto end;
	}
	if (!s.plugged) {
		fprintf(stderr, "No HDMI source connected\n");
		goto end;
	}
	lock = lock_output();
	if (lock < 0) {
		fprintf(stderr, "Video output is busy\n");
		goto end;
	}
	sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (sock < 0) goto end;
	unlink(HDMI_CONTROL_PATH); /* stale socket from a previous owner of lxrx.lock */
	if (bind(sock, (const struct sockaddr *)&control, sizeof(control))) goto end;
	bound = 1;
	if (chmod(HDMI_CONTROL_PATH, 0600)) goto end;
	/* Older kernels and the default module expose just the 720p endpoint.
	 * Only a source-flipped viewer may select the higher-bandwidth profile. */
	if (source_vflip)
		session = open("/dev/luxhdmi-1080", O_RDONLY | O_CLOEXEC);
	if (!source_vflip || (session < 0 && errno == ENOENT))
		session = open("/dev/luxhdmi", O_RDONLY | O_CLOEXEC);
	if (session < 0) {
		perror("HDMI input");
		goto end;
	}
	audio.receiver_fd = session;
	buffered = negotiate_frames(session, mode);
	if (buffered < 0) { perror("HDMI completed-frame negotiation"); goto end; }
	if (buffered) {
		prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
		if (map_de(0, 0)) { perror("HDMI display engine"); goto end; }
		/* ENABLE checks DE clock/reset through the kernel before it reads
		 * the display bank. Only now is it safe to inspect that bank here. */
		if (!(VP_RD(0) & 1) || !plane_idle()) {
			fprintf(stderr, "HDMI requires a running display with an idle video plane\n");
			goto end;
		}
		fprintf(stderr, "HDMI direct: completed frames with DE latch confirmation\n");
	}
	load_sharpness(&sharpness);
	if (ready >= 0) {
		if (write(ready, "1", 1) != 1) goto end;
		close(ready);
		ready = -1;
	}
	while (!interrupted) {
		struct pollfd p[] = { { .fd = sock, .events = POLLIN }, { .fd = session, .events = POLLIN } };
		if (!buffered || micros() >= next_status) {
			if (hdmi_read_status(HDMI_STATUS, &s)) goto end;
			next_status = micros() + 100000;
		}
		hdmi_audio_source(&audio, visible && hdmi_has_audio(&s));
		/* On this board driving HPD low also lowers the T21 cable sense. */
		if (!s.plugged && strcmp(s.state, "negotiating")) break;
		if (!strcmp(s.state, "no-signal")) break; /* Receiver finished its bounded recovery. */
		if (!strcmp(s.state, "ddc-error")) {
			fprintf(stderr, "HDMI source negotiation failed\n");
			goto end;
		}
		if (s.vin && !strcmp(s.state, "locked")) {
			if (!buffered && !supported(&s, source_vflip)) {
				fprintf(stderr, "Unsupported HDMI capture format\n");
				goto end;
			}
			if (!have_seen || last_seen != s.frame) {
				last_frame = seconds();
				frame_timeout = 15;
				last_seen = s.frame;
				have_seen = 1;
			}
			if (!buffered && visible && s.frame && (!have_shown || last_shown != s.frame || mapped_width != s.w)) {
				int new_mode = mapped_width != s.w;
				if (new_mode && (map_de(s.w, s.h) || (!source_vflip && presentation_open(&pages)))) {
					perror("HDMI display buffers");
					goto end;
				}
				mapped_width = s.w;
				if (source_vflip && (!shown || new_mode)) {
					show(s.y, s.c, s.w, s.h);
					vp_graphics(0);
					direct_used = 1;
					fprintf(stderr, "HDMI direct: scanning the source-flipped VIN buffer\n");
				}
				if (source_vflip || present(&pages, shown)) {
					if (!shown) hdmi_sharpness_apply(&sharpness);
					shown = have_shown = 1;
					last_shown = s.frame;
				}
			}
		} else {
			have_seen = have_shown = 0;
		}
		if (buffered) {
			int accepted = fenced_round(session, &fence, &s, visible, &shown, &mapped_width, &sharpness);
			if (accepted < 0) { perror("HDMI completed frame"); goto end; }
			if (shown) direct_used = 1;
			if (accepted > 0 && s.vin) last_frame = seconds();
		}
		if (seconds() - last_frame >= frame_timeout) {
			fprintf(stderr, "No new HDMI capture frame\n");
			goto end;
		}
		if (shown && (!visible || !s.vin || strcmp(s.state, "locked"))) {
			if (hide_plane(&sharpness)) goto end;
			shown = have_shown = 0;
		}
		int count = buffered && !fence.frame.token ? 2 : 1;
		int wait_ms = buffered ? (fence.frame.token ? 1 : 35) : (visible && s.vin && !source_vflip ? 4 : 200);
		int events = poll(p, count, wait_ms);
		if (events < 0 && errno != EINTR) { perror("HDMI poll"); goto end; }
		if (count == 2 && events > 0 && p[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fprintf(stderr, "HDMI completed-frame session ended\n");
			break;
		}
		if (events > 0 && (p[0].revents & POLLIN)) {
			char ch;
			if (recv(sock, &ch, 1, 0) == 1) {
				if (ch == 'x') break;
				if (ch == HDMI_RELOAD_SHARPNESS) {
					load_sharpness(&sharpness);
					if (shown) hdmi_sharpness_apply(&sharpness);
				}
				if (ch == 's' || ch == 'h') visible = ch == 's';
			}
		}
	}
	rc = 0;
end:
	if (hdmi_sharpness_restore(&sharpness)) rc = 1;
	if (shown) { vp_off(); vp_graphics(1); }
	if (direct_used || pages.queued >= 0 || (buffered && shown)) {
		unsigned long long limit = micros() + 100000;
		while ((VP_RD(0x990) & HDMI_PLANE_ON) && micros() < limit) usleep(1000);
		if (VP_RD(0x990) & HDMI_PLANE_ON) {
			fprintf(stderr, "HDMI video plane disable was not latched\n");
			rc = 1;
		}
	}
	if (fence.displayed || fence.hidden)
		fprintf(stderr, "HDMI completed frames: displayed=%u hidden=%u\n", fence.displayed, fence.hidden);
	presentation_close(&pages);
	if (vp_de) munmap((void *)vp_de, 0x1000);
	hdmi_audio_stop(&audio);
	if (session >= 0) close(session); /* stop VIN and restore DDC pads before releasing the shared pool */
	if (bound) unlink(HDMI_CONTROL_PATH);
	if (sock >= 0) close(sock);
	if (lock >= 0) close(lock);
	if (ready >= 0) close(ready);
	return rc;
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "status";
	if (argc > 2 && (argc != 3 || strcmp(cmd, "watch") || strcmp(argv[2], "--source-vflip")))
		goto usage;
	if (!strcmp(cmd, "status")) {
		char line[160];
		FILE *f = fopen(HDMI_STATUS, "r");
		if (!f) { perror("HDMI receiver"); return 1; }
		while (fgets(line, sizeof(line), f)) fputs(line, stdout);
		return fclose(f) != 0;
	}
	if (!strcmp(cmd, "connect")) return connect_source();
	if (!strcmp(cmd, "watch")) return receive(1, -1, argc == 3);
	if (!strcmp(cmd, "start")) {
		int fds[2];
		if (pipe(fds)) return 1;
		pid_t pid = fork();
		if (pid < 0) return 1;
		if (!pid) {
			close(fds[0]);
			if (setsid() < 0) return 1;
			int nullfd = open("/dev/null", O_RDWR);
			if (nullfd < 0) return 1;
			for (int i = 0; i <= 2; i++) dup2(nullfd, i);
			close(nullfd);
			return receive(0, fds[1], 0);
		}
		char reply;
		close(fds[1]);
		return read(fds[0], &reply, 1) != 1;
	}
	if (!strcmp(cmd, "show") || !strcmp(cmd, "hide") || !strcmp(cmd, "stop")) {
		char ch = !strcmp(cmd, "stop") ? 'x' : cmd[0];
		int sock = socket(AF_UNIX, SOCK_DGRAM, 0);
		if (sock < 0 || sendto(sock, &ch, 1, 0, (const struct sockaddr *)&control, sizeof(control)) != 1) {
			fprintf(stderr, "No HDMI session\n");
			return 1;
		}
		return 0;
	}
usage:
	fprintf(stderr, "usage: luxhdmi status|connect|watch [--source-vflip]|start|show|hide|stop\n");
	return 2;
}
