/* SPDX-License-Identifier: GPL-2.0-only */
/* --roundtrip uses /tmp for all preference files and leaves the active VT alone. */
#include "../geometry.c"
#include <assert.h>
#include <sys/stat.h>

static char root[] = "/tmp/luxgeometry.XXXXXX";
static uint32_t clock_ms;
const char *sys_path(const char *path)
{
	static char name[192];
	snprintf(name, sizeof(name), "%s/%s", root, strrchr(path, '/') + 1);
	return name;
}
uint32_t now_ms(void) { return clock_ms; }

int disp_frame_wait(const int *fds, int count)
{
#ifndef LUXMENU_SIM
	uint32_t first = de[1] & (1u << 19);
	for (int i = 0; i < 80 && (de[1] & (1u << 19)) == first; i++) usleep(400);
#endif
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 2 || strcmp(argv[1], "--roundtrip") || !mkdtemp(root)) return 2;
	geometry_init();
	if (!geometry_available()) { fputs("No idle D3100 geometry path\n", stderr); return 1; }
	uint32_t original = de[WIDTHS], control = de[0], background = de[0xf4 / 4];
	if (original & ENABLE) return 3;
	printf("before=%08x\n", original);
	fflush(stdout);
	int changed = geometry_set(2);
	uint32_t preview = de[WIDTHS];
	int restored = geometry_set(0);
	printf("preview=%08x restored=%08x control=%08x background=%08x\n",
	       preview, de[WIDTHS], de[0], de[0xf4 / 4]);
	assert(changed == 0 && restored == 0);
	assert(preview == ((original & 0x70000000u) | 0x84f00500u));
	assert(de[WIDTHS] == original && de[0] == control && de[0xf4/4] == background);
	assert(access(sys_path(PREF), F_OK) < 0);
#ifdef LUXMENU_SIM
	assert(geometry_set(46) < 0 && geometry_set(-46) < 0);
	assert(!geometry_set(-45) && de[WIDTHS] == 0x85000398);
	assert(!geometry_set(45) && de[WIDTHS] == 0x83980500);
	assert(geometry_tick(400, 0) == 100);
	assert(geometry_tick(500, 0) == INT_MAX);
	geometry_init();
	assert(geometry_available() && geometry_keystone() == 45);
	assert(!geometry_set(1)); /* interrupted preview returns to the persisted value */
	geometry_init();
	assert(geometry_available() && geometry_keystone() == 45 && de[WIDTHS] == 0x83980500);
	unlink(sys_path(BOOT_BASE)); de[WIDTHS] = original; /* cold start with previous setting */
	geometry_init();
	assert(geometry_available() && geometry_keystone() == 45 && de[WIDTHS] == 0x83980500);
	assert(!geometry_set(0)); geometry_tick(900, 0);
	unlink(sys_path(PREF)); assert(mkdir(sys_path(PREF), 0700) == 0);
	assert(!geometry_set(-2));
	assert(geometry_tick(900, 0) < 0 && de[WIDTHS] == original && geometry_keystone() == 0);
	rmdir(sys_path(PREF));
	sim_soc[0x64 / 4] = 4;
	assert(geometry_set(2) < 0 && de[WIDTHS] == original);
	sim_soc[0x64 / 4] = 0; geometry_init();
	de[WIDTHS] = 0x84000400;
	assert(geometry_set(2) < 0 && de[WIDTHS] == 0x84000400);
	geometry_init();
	assert(!geometry_available() && de[WIDTHS] == 0x84000400);
	unlink(sys_path(BOOT_BASE));
	geometry_init(); assert(!geometry_available() && de[WIDTHS] == 0x84000400);
	de[WIDTHS] = 0x05000500;
	geometry_init();
	assert(geometry_available() && geometry_set(1) == 0 && geometry_set(0) == 0 && de[WIDTHS] == 0x05000500);
	puts("PASS both limits, reset, frame latch, saved restart/cold start, interrupted preview, failed save, foreign owner, clock gate");
#endif
	unlink(sys_path(BOOT_BASE));
	rmdir(root);
	return 0;
}
