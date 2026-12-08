/* SPDX-License-Identifier: GPL-2.0-only */
/* Use synthetic preference storage for the native and simulated round trips. */
#define LAMP_TEST
#include "../lamp.c"
#include <assert.h>
#include <signal.h>
#include <sys/stat.h>

static char root[] = "/tmp/luxlamp.XXXXXX", pref[96];
static volatile sig_atomic_t stopping;
static void stopped(int sig) { (void)sig; stopping = 1; }
const char *sys_path(const char *path) { (void)path; return pref; }
uint32_t now_ms(void) { return 100; }

static void check_compat(char *value, size_t n, int expected)
{
	FILE *f = fmemopen(value, n, "rb");
	assert(f && d3100_compatible(f) == expected);
	fclose(f);
}

int main(int argc, char **argv)
{
	char stock[] = "hichip,hc16xx-d3100\0hichip,hc16xx";
	char alternate[] = "board,v2\0hichip,hc16xx-d3100";
	char other[] = "hichip,hc16xx-d3100b\0hichip,hc16xx";
	check_compat(stock, sizeof(stock), 1);
	check_compat(alternate, sizeof(alternate), 1);
	check_compat(other, sizeof(other), 0);
	check_compat(alternate, sizeof(alternate)-1, 0);
	if (argc != 2 || strcmp(argv[1], "--roundtrip") || !mkdtemp(root)) return 2;
	snprintf(pref, sizeof(pref), "%s/lamp", root);
	signal(SIGTERM, stopped); signal(SIGINT, stopped); signal(SIGHUP, stopped); signal(SIGPIPE, SIG_IGN);
	map_registers();
	if (!routed() || apb[PWM_DUTY] != duty(100)) {
		if (soc && (soc[0x60/4] & (1u << 28)))
			fprintf(stderr, "PWM0 clock gated: gate=%08x\n", soc[0x60/4]);
		else if (soc && apb)
			fprintf(stderr, "PWM0 unavailable: gate=%08x mux=%02x ctrl=%08x channel=%02x duty=%08x\n",
			        soc[0x60/4], ((volatile uint8_t *)soc)[0x560], apb[PWM_CTRL],
			        ((volatile uint8_t *)apb)[0x414], apb[PWM_DUTY]);
		else fprintf(stderr, "PWM0 unavailable: check board compatible, PWM driver ownership and /dev/mem\n");
		rmdir(root); return 3;
	}
	lamp_init();
	if (!lamp_available() || lamp_level() != 100) { rmdir(root); return 4; }
	uint32_t ctrl = apb[PWM_CTRL], channels = apb[0x414/4], before = apb[PWM_DUTY];
	int ok = !lamp_set(65);
	uint32_t preview = apb[PWM_DUTY];
	printf("PWM0 @ 20 kHz: before=%08x preview65=%08x\n", before, preview); fflush(stdout);
#ifndef LUXMENU_SIM
	for (int i = 0; i < 40 && !stopping; i++) usleep(100000);
#endif
	int reset = lamp_set(100);
	printf("restored=%08x ctrl=%08x channels=%08x\n", apb[PWM_DUTY], apb[PWM_CTRL], apb[0x414/4]);
	assert(ok && preview == duty(65) && !reset && apb[PWM_DUTY] == before);
	assert(apb[PWM_CTRL] == ctrl && apb[0x414/4] == channels && access(pref, F_OK) < 0);
#ifdef LUXMENU_SIM
	assert(lamp_set(0) < 0 && lamp_set(83) < 0 && lamp_set(105) < 0);
	for (int n = LAMP_MIN; n <= 100; n += LAMP_STEP) {
		assert(!lamp_set(n) && apb[PWM_DUTY] == duty(n));
		assert((apb[PWM_DUTY] >> 16) + (apb[PWM_DUTY] & 65535) == PERIOD);
	}
	assert(!lamp_set(55) && lamp_tick(400, 0) == 200 && lamp_tick(600, 0) == INT_MAX);
	sim_apb[PWM_DUTY] = before; lamp_init(); assert(lamp_level() == 55 && apb[PWM_DUTY] == duty(55));
	unlink(pref); assert(mkdir(pref, 0700) == 0);
	assert(!lamp_set(80) && lamp_tick(601, 1) < 0 && apb[PWM_DUTY] == duty(55));
	rmdir(pref);
	sim_apb[PWM_DUTY] ^= 1u; uint32_t foreign = sim_apb[PWM_DUTY];
	assert(lamp_set(100) < 0 && sim_apb[PWM_DUTY] == foreign);
	lamp_init(); assert(!lamp_available());
	sim_apb[PWM_DUTY] = before;
	sim_soc[0x60/4] = 1u<<28; lamp_init(); assert(!lamp_available());
	sim_soc[0x60/4] = 0; sim_soc[0x560/4] = 0; lamp_init(); assert(!lamp_available());
	sim_soc[0x560/4] = 4; sim_apb[0x414/4] = 0x90; lamp_init(); assert(!lamp_available());
	puts("PASS range, fixed frequency, persistence, rollback, route, foreign counters and polarity");
#endif
	unlink(pref); rmdir(root);
	return 0;
}
