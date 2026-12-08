/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise the foreground supervisor with a real, signal-resistant process. */
#ifdef LUXMENU_SIM
#undef LUXMENU_SIM
#endif
#include "../apps.c"
#include <assert.h>

enum scenario { HELD_BACK, SHORT_BACK, GAME_BACK, GAME_DRAWERS, LAUNCH_HOME, HOME_LAUNCH };
static enum scenario scenario;
static uint32_t start;
static int sent, forwarded, reclaimed, quick_draws, source_draws, restores;

/* apps.c's notices come from the menu catalog; this test has none (keys come back) */
const char *I(const char *key) { return key; }

/* Keep the supervisor's FIFO, front record and log in the test's private cwd. */
const char *sys_path(const char *path) { return !strncmp(path, "/run/", 5) ? path+5 : path; }

uint32_t now_ms(void)
{
	struct timespec t;
	assert(!clock_gettime(CLOCK_MONOTONIC, &t));
	return (uint32_t)t.tv_sec*1000 + (uint32_t)t.tv_nsec/1000000;
}

int input_read(struct key_ev *ev)
{
	if (access("ready", F_OK)) return 0;
	if (!start) start = now_ms();
	if (scenario == GAME_DRAWERS) {
		if (!sent || sent == 3) {
			const char *line = sent ? "source\n" : "settings\n";
			assert(write(ctl, line, strlen(line)) == (ssize_t)strlen(line));
			sent++;
			return 0;
		}
		if (sent > 5 || (sent <= 2 ? !quick_draws : !source_draws)) return 0;
		*ev = (struct key_ev){ .key = K_BACK, .value = sent == 1 || sent == 4,
		                       .remote = 1, .t = now_ms() };
		sent++;
		return 1;
	}
	if (scenario == LAUNCH_HOME || scenario == HOME_LAUNCH) {
		if (!sent++) {
			const char *cmd = scenario == LAUNCH_HOME ? "launch app-two\nhome\n" : "home\nlaunch app-two\n";
			assert(write(ctl, cmd, strlen(cmd)) == (ssize_t)strlen(cmd));
		}
		return 0;
	}
	if (sent == 2 || (sent && now_ms()-start < (scenario == SHORT_BACK ? 150u : 1400u))) return 0;
	*ev = (struct key_ev){.key = K_BACK, .value = !sent, .remote = 1, .t = now_ms()};
	sent++;
	return 1;
}

void input_app_forward(const struct key_ev *ev) { assert(ev->key == K_BACK); forwarded++; }
int input_fds(int *fds, int max) { return 0; }
void input_flush(void) {}
void input_app_mode(int on) {}
void input_app_release(void) {}
void input_pad_remote(int k, int v) {}
int disp_release(void) { return 0; }
/* The console is put back only once the app is gone (reaped: no child left to wait for), and
 * before the menu takes the screen again. The ioctls themselves need a real VT: disp_dev.c. */
static int console_resets;
void disp_console_reset(void)
{
	assert(!reclaimed && waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD);
	console_resets++;
}
int disp_reclaim(void) { assert(console_resets == 1); reclaimed++; return 0; }
int disp_poll_vt(void) { return 0; }

/* The exercised keys never open a drawer. */
static uint32_t pixels[SW*SH];
uint32_t *cv = pixels;
void dirty_clear(void) {} void dirty_erase(void) {} void gfx_reset_record(void) {}
void time_freeze(int on) { (void)on; }
void gfx_record(void) {} void gfx_diff(void) {} void gfx_draw(void) {} void gfx_swap(void) {}
void gfx_release(void) {} int gfx_reacquire(void) { assert(scenario == GAME_DRAWERS); return 0; }
void disp_present(void) {} void disp_hdmi_overlay(int on) {} int disp_app_begin(void) { assert(scenario == GAME_DRAWERS); return 0; }
void disp_app_end(void) { restores++; } int disp_app_layered(void) { return 0; } int disp_app_full(int on) { abort(); }
void disp_app_compose(int pane, int hud) { assert(scenario == GAME_DRAWERS); }
void ui_app_settings_begin(void) {} void ui_app_settings_end(void) {} void ui_app_settings_draw(void) {}
void ui_volume_draw(void) {} void ui_volume_change(int key) {} void ui_quick_draw(int row) { quick_draws++; } void ui_game_key_hint(int pane) {}
void ui_app_source_draw(int source, int row) { source_draws++; } int ui_quick_key(int *row, int key) { abort(); }
int ui_app_settings_key(const struct key_ev *ev) { abort(); }
int ui_app_settings_tick(int *redraw) { abort(); }
int power_input(const struct key_ev *e) { (void)e; return 0; }
int power_next(void) { return 0; }
int power_wait(void) { return 1000000; }
int power_card(void) { return 0; }
void power_card_draw(void) {}
int power_wake_for(const char *ctl) { (void)ctl; return 0; }
void power_hw_dark(int grab) { (void)grab; }
void picture_fade(int from, int to, int ms) { (void)from; (void)to; (void)ms; }	/* through black (picture.c) */
void ui_fade_black(void) {}
void power_hw_light(int ungrab) { (void)ungrab; }
void power_hw_halt(void) {}
int lamp_tick(uint32_t now, int flush) { (void)now; (void)flush; return 0; }

static void check_case(enum scenario test)
{
	char tmp[]="/tmp/luxmenu-exit-XXXXXX";
	assert(mkdtemp(tmp) && !chdir(tmp));
	char ready[sizeof(tmp)+8];
	snprintf(ready, sizeof(ready), "%s/ready", tmp);
	assert(!setenv("LUXMENU_TEST_READY", ready, 1));
	scenario = test;
	/* A stuck app ignores TERM. If the supervisor does not end it, the
	 * finite fixture exits with status 37 so failure cannot leave it alive. */
	const int graceful = test == SHORT_BACK || test == GAME_BACK || test == GAME_DRAWERS;
	const char *command = graceful ?
		": > \"$LUXMENU_TEST_READY\"; /bin/sleep 1.8 && : > \"$LUXMENU_TEST_READY.done\"" :
		"trap '' TERM; : > \"$LUXMENU_TEST_READY\"; /bin/sleep 5; exit 37";
	struct app a = {.name="fixture", .exec="/bin/sh", .remote=1, .media_arg="-c", .extra_arg=command};
	if (test == GAME_BACK || test == GAME_DRAWERS) {
		a.pad = 1;
		a.media_arg = a.extra_arg = NULL;
		a.leave_hold = 2;
		snprintf(a.exec, sizeof(a.exec), "test -r /proc/self/fd/\"$%s\" || exit 93; %s", LUXMENU_FOCUS_ENV, command);
	}
	int rc = app_launch(&a);
	printf("case %d elapsed=%u forwarded=%d home=%d launch=%s reclaimed=%d\n",
	       test, now_ms()-start, forwarded, ctl_home, ctl_launch, reclaimed);
	int finished = !unlink("ready.done");
	unlink("ready");
	unlink("luxmenu-app.log");
	unlink("luxmenu.front");
	unlink("luxmenu.ctl");
	assert(!chdir("/") && !rmdir(tmp));
	assert(!rc && reclaimed == 1 && console_resets == 1 && start);
	assert(finished == graceful);
	if (test == GAME_DRAWERS) assert(sent == 6 && !forwarded && restores == 2 && !ctl_home && !ctl_system_key);
	else if (test == HELD_BACK || graceful) assert(forwarded == 2);
	if (test == LAUNCH_HOME) assert(ctl_home && !ctl_launch[0]);
	if (test == HOME_LAUNCH) assert(!ctl_home && !strcmp(ctl_launch, "app-two"));
}

int main(void)
{
	pid_t workers[HOME_LAUNCH+1];
	for (int i = HELD_BACK; i <= HOME_LAUNCH; ++i) {
		workers[i] = fork();
		assert(workers[i] >= 0);
		if (!workers[i]) {
			check_case(i);
			exit(0);
		}
	}
	int failed = 0;
	for (int i = HELD_BACK; i <= HOME_LAUNCH; ++i) {
		int status;
		assert(waitpid(workers[i], &status, 0) == workers[i]);
		if (!WIFEXITED(status) || WEXITSTATUS(status)) failed = 1;
	}
	return failed;
}
