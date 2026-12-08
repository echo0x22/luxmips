/* SPDX-License-Identifier: GPL-2.0-only */
/* Standalone regression for the production driver; all preference I/O is isolated in /tmp. */
#include "../picture.c"
#include <assert.h>
#include <sys/stat.h>
#include <time.h>

static char test_root[] = "/tmp/luxpq.XXXXXX";
static uint32_t clock_ms;
const char *sys_path(const char *path)
{
#ifndef LUXMENU_SIM
	if (!strcmp(path, "/etc/luxmips/loader")) return path;
#endif
	static char name[192];
	snprintf(name, sizeof(name), "%s/%s", test_root, strrchr(path, '/') + 1);
	return name;
}
uint32_t now_ms(void) { return clock_ms; }
int disp_frame_wait(const int *fds, int count)
{
#ifndef LUXMENU_SIM
	/* Use the same DE field bit as disp_dev.c, with a bounded wait. */
	static volatile uint32_t *de;
	if (!de) {
		int fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
		if (fd >= 0) { de = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x18808000); close(fd); }
	}
	if (de && de != MAP_FAILED) {
		uint32_t start = de[1] & (1u << 19);
		for (int i = 0; i < 80 && (de[1] & (1u << 19)) == start; i++) usleep(400);
	}
#endif
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 2 || strcmp(argv[1], "--roundtrip")) return 2;
	if (!mkdtemp(test_root)) return 3;
#ifdef LUXMENU_SIM
	assert(!settings_save_text("/etc/luxmips/loader", "OmniBoot 2611171204 · DDR3-1066\n"));
	sim_pq[8] |= 0xa000c000; /* matrix reserved fields must survive adjustments */
	sim_pq[12] |= 0xa55a0000;
	sim_pq[GAIN] = 0xab908070; /* channels differ and the reserved byte is nonzero */
#endif
	picture_init();
	if (!picture_available()) { fprintf(stderr, "PQ path unavailable\n"); return 4; }
#ifdef LUXMENU_SIM
	/* Contrast needs the loader's standard gamma profile: every OmniBoot stamp from 2611171204
	 * on (YYMMDDhhmm, it only grows), nothing earlier and no other text; the registers decide
	 * the rest. A new loader must not hide the control again (2611231900 and later). */
	static const struct { const char *line; int ok; } stamps[] = {
		{ "OmniBoot 2611171204 \xc2\xb7 DDR3-1066\n", 1 },
		{ "OmniBoot 2611171205 \xc2\xb7 DDR3-1066\n", 1 },
		{ "OmniBoot 2611231900 \xc2\xb7 DDR3-1066\n", 1 },
		{ "OmniBoot 2611231901 \xc2\xb7 DDR3-1066\n", 1 },
		{ "OmniBoot 2611231902 \xc2\xb7 DDR3-1066\n", 1 },
		{ "OmniBoot 2701010000 \xc2\xb7 DDR3-1200\n", 1 },
		{ "OmniBoot 4294967295 \xc2\xb7 DDR3-?\n", 1 },
		{ "OmniBoot 2611171203 \xc2\xb7 DDR3-1066\n", 0 },	/* before the profile */
		{ "OmniBoot 2611162100 \xc2\xb7 DDR3-1066\n", 0 },
		{ "OmniBoot 261117120 \xc2\xb7 DDR3-1066\n", 0 },	/* nine digits */
		{ "OmniBoot 26111712050 \xc2\xb7 DDR3-1066\n", 0 },	/* eleven */
		{ "OmniBoot 2611171205\n", 0 },
		{ "OmniBoot  2611171205 \xc2\xb7 DDR3-1066\n", 0 },
		{ "OmniBoot -2611171205 \xc2\xb7 DDR3-1066\n", 0 },
		{ "omniboot 2611171205 \xc2\xb7 DDR3-1066\n", 0 },
		{ "HCRTOS 2611171205 \xc2\xb7 DDR3-1066\n", 0 },
		{ "", 0 },
	};
	for (unsigned i = 0; i < sizeof(stamps) / sizeof(stamps[0]); i++) {
		assert(!settings_save_text("/etc/luxmips/loader", stamps[i].line));
		assert(known_gamma_profile() == stamps[i].ok);
		init_contrast();
		assert(picture_contrast_available() == stamps[i].ok);
	}
	unlink(sys_path("/etc/luxmips/loader"));
	assert(!known_gamma_profile());
	assert(!settings_save_text("/etc/luxmips/loader", "OmniBoot 2611171204 \xc2\xb7 DDR3-1066\n"));
	init_contrast();
	assert(picture_contrast_available() && picture_contrast() == 50);
	puts("PASS loader stamps: every OmniBoot from 2611171204 on keeps Contrast, nothing else does");
#endif
	uint32_t original = pq[GAIN];
	printf("baseline=%08x\n", original);
	fflush(stdout);
	assert(!picture_set(55, PIC_NEUTRAL));
	uint32_t preview = pq[GAIN];
	int due = picture_tick(100, 0);
	int restored = picture_set(50, PIC_NEUTRAL);
	printf("preview_55=%08x\n", preview);
	assert(restored == 0 && pq[GAIN] == original);
	assert(preview == gain_for(55, PIC_NEUTRAL) && preview != original);
	assert(due == 400 && access(sys_path(PREF), F_OK) < 0);
	printf("restored=%08x\n", pq[GAIN]);
	assert(picture_saturation_available());
	uint32_t before[5], preview_sat[5];
	for (int i = 0; i < 5; i++) before[i] = pq[8+i];
	assert(!picture_set_saturation(45));
	for (int i = 0; i < 5; i++) preview_sat[i] = pq[8+i];
	assert(!picture_set_saturation(50)); /* restore before asserting on the preview */
	for (int i = 0; i < 5; i++) {
		uint32_t mask = i == 4 ? 0xffffe000u : 0xe000e000u;
		assert(pq[8+i] == before[i]);
		assert((before[i] & mask) == (preview_sat[i] & mask));
		printf("matrix[%d] before=%08x saturation45=%08x restored=%08x\n", i, before[i], preview_sat[i], pq[8+i]);
	}
	assert(memcmp(before, preview_sat, sizeof(before)) && pq[GAIN] == original);
	assert(picture_contrast_available() && picture_contrast() == 50);
	int contrast_rc = picture_set_contrast(55);
	int preview_grade = picture_contrast();
	int reset_rc = picture_set_contrast(50);
	printf("contrast neutral=50 preview=%d restored=%d; gamma port address acknowledgments %08x %08x %08x\n",
	       preview_grade, picture_contrast(), pq[28], pq[29], pq[30]);
	assert(!contrast_rc && !reset_rc && preview_grade == 55 && picture_contrast() == 50);
	assert(pq[GAIN] == original && matrix_matches(before));
#ifdef LUXMENU_SIM
	for (int grade = 0; grade <= 100; grade += 5) {
		assert(picture_set_contrast(grade) == 0);
		assert(gamma_code(33, grade) == 128);
		for (unsigned i = 0; i < 66; i++) for (int ch = 0; ch < 3; ch++)
			assert(sim_gamma[ch][i] == gamma_word(i, grade));
	}
	assert(!picture_set_contrast(60) && picture_tick(550, 0) == INT_MAX);
	picture_init();
	assert(picture_contrast_available() && picture_contrast() == 60);
	assert(!picture_set_contrast(50) && picture_tick(550, 0) == INT_MAX);
	for (unsigned i = 0; i < 131; i++) assert(gamma_code(i, 50) == standard_gamma[i]);
	unlink(sys_path(CONTRAST_PREF));
	assert(!mkdir(sys_path(CONTRAST_PREF), 0700));
	assert(!picture_set_contrast(70) && picture_tick(550, 0) < 0);
	assert(picture_contrast() == 50);
	rmdir(sys_path(CONTRAST_PREF));
	assert(!picture_set_saturation(0));
	for (int col = 0; col < 3; col++) {
		uint32_t channel = (pq[8 + col/2] >> ((col%2)*16)) & 0x1fff;
		for (int r = 1; r < 3; r++) {
			int i = 3*r+col;
			assert(((pq[8 + i/2] >> ((i%2)*16)) & 0x1fff) == channel);
		}
	}
	assert(!picture_set_saturation(75) && picture_tick(550, 0) == INT_MAX);
	picture_init();
	assert(picture_saturation() == 75);
	assert(!picture_set_saturation(50) && picture_tick(550, 0) == INT_MAX);
	unlink(sys_path(SAT_PREF));
	assert(!mkdir(sys_path(SAT_PREF), 0700));
	assert(!picture_set_saturation(55) && picture_tick(550, 0) < 0);
	assert(picture_saturation() == 50 && matrix_matches(before));
	rmdir(sys_path(SAT_PREF));
	sim_pq[8] ^= 1;
	assert(picture_set_saturation(45) < 0 && sim_pq[8] == (before[0] ^ 1));
	sim_pq[8] = before[0]; picture_init();
	assert(!picture_set(50, PIC_WARM) && pq[GAIN] == 0xab757870);
	assert(!picture_set(50, PIC_COOL) && pq[GAIN] == 0xab90785b);
	assert(!picture_set(0, PIC_NEUTRAL) && pq[GAIN] == 0xab24201c);
	assert(!picture_set(100, PIC_NEUTRAL) && pq[GAIN] == 0xabfce0c4);
	assert(picture_set(200, 0) < 0 && picture_set(45, 9) < 0);
	assert(!picture_set(60, PIC_WARM));
	uint32_t expected = pq[GAIN];
	assert(picture_tick(550, 0) == INT_MAX);
	picture_init();
	assert(pq[GAIN] == expected && picture_brightness() == 60 && picture_balance() == PIC_WARM);
	sim_pq[GAIN] = original; /* fresh boot with same loader calibration */
	unlink(sys_path(BOOT_BASE));
	picture_init();
	assert(pq[GAIN] == expected && picture_brightness() == 60);
	assert(!picture_set(50, PIC_NEUTRAL));
	assert(picture_tick(750, 0) == INT_MAX);
	unlink(sys_path(PREF));
	assert(mkdir(sys_path(PREF), 0700) == 0);
	assert(!picture_set(80, PIC_COOL));
	assert(picture_tick(850, 0) < 0 && picture_brightness() == 50 && pq[GAIN] == original);
	rmdir(sys_path(PREF));
	uint32_t gate = sys[0x8c/4], mux = sys[0x448/4], ctrl = pq[0];
	sim_sys[0x8c/4] |= 1<<14;
	assert(picture_set(60, PIC_COOL) < 0 && pq[GAIN] == original);
	sim_sys[0x8c/4] = gate; picture_init();
	sim_sys[0x448/4] = 0;
	assert(picture_set(60, PIC_COOL) < 0 && pq[GAIN] == original);
	sim_sys[0x448/4] = mux; picture_init();
	sim_pq[0] &= ~8;
	assert(picture_set(60, PIC_COOL) < 0 && pq[GAIN] == original);
	sim_pq[0] = ctrl; picture_init();
	sim_pq[GAIN] ^= 1;
	assert(picture_set(60, PIC_COOL) < 0 && pq[GAIN] == (original^1));
	puts("PASS bounds, tint, debounce, persisted restart/reboot, failed-save rollback and register ownership");
#endif
	unlink(sys_path(BOOT_BASE));
	unlink(sys_path(PREF));
	unlink(sys_path(SAT_PREF));
	unlink(sys_path(MATRIX_BASE));
	unlink(sys_path(CONTRAST_PREF));
	unlink(sys_path(CONTRAST_OWNER));
#ifdef LUXMENU_SIM
	unlink(sys_path("/etc/luxmips/loader"));
#endif
	rmdir(test_root);
	return 0;
}
