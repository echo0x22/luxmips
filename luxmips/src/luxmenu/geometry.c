/* SPDX-License-Identifier: GPL-2.0-only */
/* Keystone (Settings > Display): the display engine's (DE) first and last line widths,
 * written through /dev/mem: shown at once, saved to /var/lib/luxmips/keystone by
 * geometry_tick() 500 ms after the last change (at once when forced). Golden DIS_SET_KEYSTONE_PARAM updates the DE output at a
 * frame boundary. Widths apply to the mixed video/graphics output. See KEYSTONE_SCALER.md. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mman.h>
#include "geometry.h"
#include "settings_file.h"

#define PREF "/var/lib/luxmips/keystone"
#define BOOT_BASE "/run/luxmenu-keystone-base"
#define WIDTHS (0xf0 / 4)
#define HOLD (1u << 2)
#define ENABLE (1u << 31)

static volatile uint32_t *soc, *de;
static uint32_t neutral, last, changed_at, pending_reg;
static int available, step, saved, vblank_defer, reg_dirty;

#ifdef LUXMENU_SIM
static uint32_t sim_soc[1024];
static uint32_t sim_de[1024] = { [0] = 0x15, [0xf4/4] = 0x04080200 };
static void map_registers(void) { soc = sim_soc; de = sim_de; }
#else
static void map_registers(void)
{
	if (soc && de) return;
	const char compat[] = "hichip,hc16xx-d3100";
	char actual[sizeof(compat)];
	int fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	ssize_t n = read(fd, actual, sizeof(actual));
	close(fd);
	if (n != sizeof(actual) || memcmp(actual, compat, sizeof(actual))) return;

	fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) return;
	soc = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x18800000);
	de = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18808000);
	close(fd);
	if (soc == MAP_FAILED) soc = NULL;
	if (de == MAP_FAILED) de = NULL;
}
#endif

static int live(void)
{
	/* 0x64 bits 0 and 2 gate VOUT HD and DE. Never open a gated register bank. */
	return soc && de && !(soc[0x64 / 4] & 5) && (de[0] & (HOLD | 1)) == (HOLD | 1);
}

static int valid(int value) { return value >= -KEYSTONE_LIMIT && value <= KEYSTONE_LIMIT; }

static uint32_t widths(int value)
{
	if (!value) return neutral;
	int first = SW - (value > 0 ? value * 8 : 0);
	int last_line = SW + (value < 0 ? value * 8 : 0);
	return ENABLE | (neutral & 0x70000000u) | ((uint32_t)first << 16) | (uint32_t)last_line;
}

static int write_reg_now(uint32_t next)
{
	if (!live() || de[WIDTHS] != last) return -1;
	if (next == last) return 0;
	de[0] &= ~HOLD;
	de[WIDTHS] = next;
	de[0] |= HOLD;
	if (de[WIDTHS] != next) return -1;
	last = next;
	return 0;
}

static int apply(int value)
{
	uint32_t next = widths(value);
	if (!live() || de[WIDTHS] != last) return -1;
	if (vblank_defer) {
		pending_reg = next;
		reg_dirty = (next != last);
		return 0;
	}
	if (next == last) return 0;
	disp_frame_wait(NULL, 0);
	return write_reg_now(next);
}

void geometry_flush_vblank(void)
{
	if (reg_dirty) {
		reg_dirty = 0;
		if (write_reg_now(pending_reg) < 0) available = 0;
	}
}

void geometry_set_vblank_defer(int on)
{
	vblank_defer = on;
	if (!on && reg_dirty) {
		disp_frame_wait(NULL, 0);
		geometry_flush_vblank();
	}
}

static void flush(void) { geometry_tick(now_ms(), 1); }

void geometry_init(void)
{
	static int registered;
	char line[60], extra;
	unsigned int word, before, pending;
	map_registers();
	available = 0;
	if (!live()) return;
	last = de[WIDTHS];
	FILE *f = fopen(sys_path(BOOT_BASE), "r");
	if (f) {
		int ok = fgets(line, sizeof(line), f) && sscanf(line, "%8x %8x %8x %c", &word, &before, &pending, &extra) == 3;
		fclose(f);
		if (!ok || (word & ENABLE)) return;
		neutral = word;
	} else {
		/* A pre-existing active correction belongs to another display client. */
		if (errno != ENOENT || (last & ENABLE)) return;
		neutral = before = pending = last;
		snprintf(line, sizeof(line), "%08x %08x %08x\n", neutral, before, pending);
		if (settings_save_text(BOOT_BASE, line) < 0) return;
	}
	saved = 0;
	f = fopen(sys_path(PREF), "r");
	if (f) {
		int value;
		int ok = fgets(line, sizeof(line), f) && sscanf(line, "%d %c", &value, &extra) == 1 && valid(value);
		fclose(f);
		if (ok) saved = value;
	} else if (errno != ENOENT) return;
	if (last != neutral && last != widths(saved) && last != before && last != pending) return;
	if (apply(saved) < 0) return;
	step = saved;
	available = 1;
	if (!registered) { atexit(flush); registered = 1; }
}

int geometry_available(void) { return available; }
int geometry_keystone(void) { return step; }

int geometry_set(int value)
{
	if (!available || !valid(value)) return -1;
	if (!live() || de[WIDTHS] != last) { available = 0; return -1; }
	if (value == step) return 0;
	/* tmpfs identifies both sides of an interrupted preview when the menu restarts. */
	char line[60];
	snprintf(line, sizeof(line), "%08x %08x %08x\n", neutral, last, widths(value));
	if (settings_save_text(BOOT_BASE, line) < 0) return -1;
	if (apply(value) < 0) { available = 0; return -1; }
	step = value;
	changed_at = now_ms();
	return 0;
}

int geometry_tick(uint32_t now, int force)
{
	if (force && reg_dirty) {
		disp_frame_wait(NULL, 0);
		geometry_flush_vblank();
	}
	if (!available || step == saved) return INT_MAX;
	uint32_t age = now - changed_at;
	if (!force && age < 500) return 500 - age;
	char line[20];
	snprintf(line, sizeof(line), "%d\n", step);
	if (settings_save_text(PREF, line) < 0) {
		if (apply(saved) < 0) available = 0;
		step = saved;
		return -1;
	}
	saved = step;
	return INT_MAX;
}
