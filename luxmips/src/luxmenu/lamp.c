/* SPDX-License-Identifier: GPL-2.0-only */
/* Lamp brightness (Settings > Display): the backlight PWM, saved to /var/lib/luxmips/lamp
 * by lamp_tick() 500 ms after the last change (at once when forced). Adopt the D3100 loader's 20 kHz backlight
 * waveform. Only channel 0's high/low counter pair is written; both edges move in one
 * aligned store. */
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <sys/mman.h>
#include "lamp.h"
#include "settings_file.h"

#define PERIOD 1351u
#define PREF "/var/lib/luxmips/lamp"
#define PWM_CTRL (0x410 / 4)
#define PWM_DUTY (0x41c / 4)

static volatile uint32_t *soc, *apb;
static uint32_t last, changed;
static int available, level, saved;

/* DT compatible is a list of NUL-terminated strings. */
#if !defined(LUXMENU_SIM) || defined(LAMP_TEST)
static int d3100_compatible(FILE *f)
{
	const char expected[] = "hichip,hc16xx-d3100";
	char *entry = NULL;
	size_t capacity = 0;
	ssize_t n;
	int matched = 0;
	while ((n = getdelim(&entry, &capacity, '\0', f)) > 0) {
		if ((size_t)n == sizeof(expected) && !memcmp(entry, expected, sizeof(expected))) {
			matched = 1;
			break;
		}
	}
	free(entry);
	return matched;
}
#endif

#ifdef LUXMENU_SIM
static uint32_t sim_soc[1024] = { [0x560/4] = 4 };
static uint32_t sim_apb[1024] = { [PWM_CTRL] = 0xc0010000, [0x414/4] = 0x80,
                                  [PWM_DUTY] = PERIOD << 16 };
static void map_registers(void) { soc = sim_soc; apb = sim_apb; }
#else
static void map_registers(void)
{
	if (soc && apb) return;
	FILE *compat = fopen("/proc/device-tree/compatible", "re");
	if (!compat) return;
	int matched = d3100_compatible(compat);
	fclose(compat);
	if (!matched) return;

	/* A kernel PWM driver takes precedence on a newer kernel. */
	DIR *chips = opendir("/sys/class/pwm");
	if (chips) {
		struct dirent *entry;
		while ((entry = readdir(chips)))
			if (!strncmp(entry->d_name, "pwmchip", 7)) { closedir(chips); return; }
		closedir(chips);
	} else if (errno != ENOENT) return;
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) return;
	void *s = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x18800000);
	void *a = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18818000);
	close(fd);
	if (s != MAP_FAILED && a != MAP_FAILED) { soc = s; apb = a; return; }
	if (s != MAP_FAILED) munmap(s, 4096);
	if (a != MAP_FAILED) munmap(a, 4096);
}
#endif

static int routed(void)
{
	return soc && apb && !(soc[0x60/4] & (1u << 28)) &&
	       (((volatile uint8_t *)soc)[0x560] & 15) == 4 &&
	       (apb[PWM_CTRL] >> 16) == 0xc001 &&
	       (((volatile uint8_t *)apb)[0x414] & 0x90) == 0x80;
}

static uint32_t duty(int percent)
{
	unsigned hi = (PERIOD * percent + 50) / 100;
	return (hi << 16) | (PERIOD - hi);
}

static int valid(int value) { return value >= LAMP_MIN && value <= 100 && value % LAMP_STEP == 0; }

static int apply(int value)
{
	if (!routed() || apb[PWM_DUTY] != last) return -1;
	uint32_t next = duty(value);
	if (next != last) {
		apb[PWM_DUTY] = next;
		if (apb[PWM_DUTY] != next) return -1;
		last = next;
	}
	return 0;
}

static void flush(void) { lamp_tick(now_ms(), 1); }

void lamp_init(void)
{
	static int registered;
	map_registers();
	available = 0;
	if (!routed()) return;
	last = apb[PWM_DUTY];
	/* Recognise our exact grid after an interrupted preview, or the factory
	 * setting after boot. Leave a custom waveform under its owner's control. */
	unsigned hi = last >> 16;
	int observed = (hi * 100 + PERIOD / 2) / PERIOD;
	if (!valid(observed) || last != duty(observed)) return;
	saved = observed;
	FILE *f = fopen(sys_path(PREF), "r");
	if (f) {
		char line[24], extra;
		int v;
		int ok = fgets(line, sizeof(line), f) && sscanf(line, "%d %c", &v, &extra) == 1 && valid(v);
		fclose(f);
		if (!ok) return;
		saved = v;
	} else if (errno != ENOENT) return;
	if (apply(saved) < 0) return;
	level = saved;
	available = 1;
	if (!registered) { atexit(flush); registered = 1; }
}

int lamp_available(void) { return available; }
int lamp_level(void) { return level; }
int lamp_set(int value)
{
	if (!available || !valid(value)) return -1;
	if (apply(value) < 0) { available = 0; return -1; }
	if (value != level) { level = value; changed = now_ms(); }
	return 0;
}

int lamp_tick(uint32_t now, int force)
{
	if (!available || level == saved) return INT_MAX;
	uint32_t age = now - changed;
	if (!force && age < 500) return 500 - age;
	if (!routed() || apb[PWM_DUTY] != last) { available = 0; return -1; }
	char line[16];
	snprintf(line, sizeof(line), "%d\n", level);
	if (settings_save_text(PREF, line) < 0) {
		if (apply(saved) < 0) available = 0;
		level = saved;
		return -1;
	}
	saved = level;
	return INT_MAX;
}
