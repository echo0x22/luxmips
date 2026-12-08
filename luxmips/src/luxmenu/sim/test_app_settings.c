/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise the production app supervisor against simulated graphics and a real
 * child process group. Opening full Settings and leaving with Back must return
 * to that exact process. */
#ifdef LUXMENU_SIM
#undef LUXMENU_SIM
#endif
#define LUXMENU_GAME_INPUT
#include "../apps.c"
#include <assert.h>
#include <sys/prctl.h>
#include "../picture.h"
#include "../keymap.h"

extern uint32_t sim_time;
static pid_t restoring_child;
static int hdmi_overlay_visible, fail_begin, n_game_keys;
static struct key_ev game_keys[16];

static void check_still_paused(void)
{
	int state;
	if (restoring_child) {
		assert(waitpid(restoring_child, &state, WCONTINUED | WNOHANG) == 0);
		restoring_child = 0;
	}
}

void input_app_release(void) {}
void input_app_mode(int on) { (void)on; }
void input_app_forward(const struct key_ev *ev) {
	assert(n_game_keys < 16);
	game_keys[n_game_keys++] = *ev;
}
void disp_hdmi_overlay(int visible) { hdmi_overlay_visible = visible; }
int disp_app_begin(void) { return fail_begin ? -1 : 0; }
void disp_app_end(void) { check_still_paused(); }
int disp_app_full(int enable) { (void)enable; return 0; } int disp_app_layered(void) { return 0; }
void disp_app_compose(int pane, int hud) { if (!pane && hud) check_still_paused(); disp_present(); }

static void tap(struct app_panel *p, int key)
{
	struct key_ev ev = { .key = key, .value = 1, .t = sim_time };
	assert(panel_event(p, &ev) >= 0);
	sim_time += 80;
	ev.value = 0; ev.t = sim_time;
	assert(panel_event(p, &ev) >= 0);
	panel_tick(p);
}

static int remote_event(struct app_panel *p, int ir, int raw, int value)
{
	struct key_ev ev = { .key = map_key(raw, ir), .remote = 1, .raw = raw,
	                     .value = value, .t = sim_time };
	return panel_event(p, &ev);
}

/* A pipe supplies evdev records, including the kernel's overrun marker. */
static void check_gamepad_focus(void)
{
	int fds[2]; assert(!pipe(fds) && !fcntl(fds[0], F_SETFL, O_NONBLOCK));
	struct luxmenu_focus focus = {0};
	struct luxmenu_pad_focus p = {.focus = &focus, .ps = BTN_MODE};
	p.neutral[ABS_X] = 128;
	struct input_event e, events[] = {
		{.input_event_sec=1, .type=EV_KEY, .code=BTN_MODE, .value=1},
		{.input_event_sec=1, .type=EV_KEY, .code=BTN_SOUTH, .value=1},
		{.input_event_sec=1, .type=EV_ABS, .code=ABS_X, .value=255},
		{.input_event_sec=2, .type=EV_SYN, .code=SYN_DROPPED},
		{.input_event_sec=2, .type=EV_SYN, .code=SYN_REPORT},
		{.input_event_sec=2, .type=EV_KEY, .code=BTN_EAST, .value=1},
		{.input_event_sec=2, .type=EV_ABS, .code=ABS_HAT0Y, .value=-1},
		{.input_event_sec=4, .type=EV_KEY, .code=BTN_EAST, .value=0},
		{.input_event_sec=4, .type=EV_KEY, .code=BTN_NORTH, .value=1}
	};
	assert(write(fds[1],events,sizeof(events)) == sizeof(events));
	assert(luxmenu_pad_read(&p,fds[0],&e) == sizeof(e) && e.code == BTN_SOUTH && e.value);
	assert(luxmenu_pad_read(&p,fds[0],&e) == sizeof(e) && e.code == ABS_X && e.value == 255);
	focus.resumed_sec = 3;
	assert(luxmenu_pad_read(&p,fds[0],&e) == sizeof(e) && e.type == EV_KEY && e.code == BTN_SOUTH && !e.value);
	assert(luxmenu_pad_read(&p,fds[0],&e) == sizeof(e) && e.type == EV_ABS && e.code == ABS_X && e.value == 128);
	do { assert(luxmenu_pad_read(&p,fds[0],&e) == sizeof(e)); } while (e.type == EV_SYN);
	assert(e.code == BTN_NORTH && e.value);
	assert(luxmenu_pad_read(&p,fds[0],&e) == -1 && errno == EAGAIN);
	close(fds[0]); close(fds[1]);
	puts("PS reserved; held Cross and stick reset after an evdev overrun; drawer Back and D-pad filtered");
}

static void capture_drawer(const char *name)
{
	const char *dir = getenv("LUXMENU_DRAWER_SHOTS");
	if (dir) {
		char path[512];
		snprintf(path, sizeof(path), "%s/%s", dir, name);
		disp_shot(path);
	}
}

static void check_shortcuts(struct app_panel *p)
{
	/* Real IR MENU/INPUT and the paired phone's dedicated key codes. */
	for (int ir = 0; ir <= 1; ir++) {
		int settings = ir ? KEY_MENU : KEY_SETUP;
		int source = ir ? KEY_HOME : KEY_SWITCHVIDEOMODE;
		assert(remote_event(p, ir, settings, 1) == 1 && p->pane == K_SETTINGS && p->paused);
		assert(remote_event(p, ir, settings, 2) == 1 && p->pane == K_SETTINGS);
		assert(remote_event(p, ir, settings, 0) == 1);
		sim_time += 150;
		assert(remote_event(p, ir, source, 1) == 1 && p->pane == K_SETTINGS);
		assert(remote_event(p, ir, source, 0) == 1);
		for (int pane = K_SETTINGS; ; pane = K_SOURCE) {
			int start = n_game_keys, raw = pane == K_SETTINGS ? KEY_MENU : KEY_HOME;
			if (pane == K_SOURCE) assert(remote_event(p, ir, source, 1) == 1 && p->pane == pane);
			if (ir) capture_drawer(pane == K_SOURCE ? "source" : "settings");
			assert(remote_event(p, ir, KEY_PLAYPAUSE, 1) == 1 && !p->pane && !p->paused);
			sim_time += 780;
			assert(remote_event(p, ir, KEY_PLAYPAUSE, 2) == 1);
			assert(remote_event(p, ir, KEY_PLAYPAUSE, 0) == 1);
			panel_tick(p);
			assert(n_game_keys == start + 3);
			assert(game_keys[start].raw == raw && game_keys[start].value == 1);
			assert(game_keys[start+1].raw == raw && game_keys[start+1].value == 2);
			assert(game_keys[start+2].raw == raw && !game_keys[start+2].value);
			if (pane == K_SOURCE) break;
		}
	}
	int start = n_game_keys;
	assert(remote_event(p, 0, KEY_MENU, 1) == 1 && !p->pane);
	assert(remote_event(p, 0, KEY_MENU, 0) == 1);
	sim_time += 701; panel_tick(p);
	assert(n_game_keys == start+2 && game_keys[start].raw == KEY_MENU && !p->pane);
	assert(remote_event(p, 0, KEY_MENU, 1) == 1);
	sim_time += 701; panel_tick(p);
	assert(p->pane == K_SETTINGS && p->paused);
	assert(remote_event(p, 0, KEY_MENU, 0) == 1);
	tap(p, K_BACK);
	assert(n_game_keys == start+2 && !p->pane && !p->paused);
	assert(remote_event(p, 1, KEY_EXIT, 1) == 0 && remote_event(p, 1, KEY_EXIT, 0) == 0);
	assert(remote_event(p, 0, KEY_POWER, 1) == 1 && p->full && p->paused);
	panel_close_drawer(p);
	/* A framebuffer incompatibility must resume this game and clear focus. */
	fail_begin = 1;
	assert(panel_key(p, K_SOURCE, 1) == 1 && !p->active && !p->paused);
	assert(!ctl_system_key && !ctl_home && !p->focus->modal);
	fail_begin = 0;
	struct key_ev ps = { .key = K_HOME, .value = 1, .remote = 2, .t = sim_time };
	assert(panel_event(p, &ps) == 1 && p->pane == K_SETTINGS);
	assert(panel_event(p, &ps) == 1 && !p->pane && !p->paused);
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	check_gamepad_focus();
	setenv("LUXMENU_ROOT", argv[1], 1);
	opt_sim = 1;
	assert(!assets_load("luxmenu.dat"));
	gfx_init(); soft_init(); assert(!disp_open(1));
	ui_init(); ui_frame();
	gfx_release();

	int syncpipe[2], state;
	assert(!pipe(syncpipe));
	pid_t child = fork();
	assert(child >= 0);
	if (!child) {
		close(syncpipe[0]);
		if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() == 1 || setsid() < 0 || write(syncpipe[1],"1",1) != 1) _exit(2);
		close(syncpipe[1]);
		for (;;) pause();
	}
	char ready;
	close(syncpipe[1]);
	assert(read(syncpipe[0], &ready, 1) == 1);
	close(syncpipe[0]);

	struct app_panel p = { .pid = child, .app_owns_menu = 1 };
	int focus_fd = game_focus_create(&p);
	assert(focus_fd >= 0);
	check_shortcuts(&p);
	tap(&p, K_SETTINGS);
	assert(p.paused && p.active && waitpid(child,&state,WUNTRACED) == child && WIFSTOPPED(state));
	tap(&p, K_UP); tap(&p, K_OK);
	assert(p.full && p.paused);
	tap(&p, K_OK); tap(&p, K_RIGHT);
	assert(picture_brightness() == 55);
	tap(&p, K_BACK); assert(p.full);
	tap(&p, K_UP); tap(&p, K_OK); /* Wi-Fi */
	tap(&p, K_BACK); assert(p.full);
	restoring_child = child;
	tap(&p, K_BACK);
	assert(!restoring_child);
	assert(!p.active && !p.full && !p.paused && !ctl_home && !ctl_system_key && !ctl_launch[0]);
	assert(waitpid(child,&state,WCONTINUED) == child && WIFCONTINUED(state));
	/* Hold Back without another input event. A visible volume badge must
	 * survive drawer dismissal, and the rest of this press belongs to the menu. */
	tap(&p, K_SETTINGS);
	assert(waitpid(child, &state, WUNTRACED) == child && WIFSTOPPED(state));
	tap(&p, K_UP); tap(&p, K_OK); tap(&p, K_VOLUP);
	assert(p.full && p.volume_until);
	assert(panel_key(&p, K_BACK, 1) == 1);
	sim_time += 1001;
	restoring_child = child;
	panel_tick(&p);
	assert(!restoring_child);
	assert(p.active && !p.full && !p.pane && !p.paused && p.volume_until);
	assert(waitpid(child, &state, WCONTINUED) == child && WIFCONTINUED(state));
	assert(panel_key(&p, K_BACK, 2) == 1);
	assert(panel_key(&p, K_BACK, 0) == 1);
	assert(panel_key(&p, K_BACK, 1) == 0);
	assert(panel_key(&p, K_BACK, 0) == 0);
	sim_time += 600; panel_tick(&p);
	assert(!p.active && !ctl_home && !ctl_system_key);

	struct app_panel hdmi = { .pid = child, .source = 1 };
	tap(&hdmi, K_SETTINGS); tap(&hdmi, K_UP); tap(&hdmi, K_OK);
	assert(hdmi.full && hdmi_overlay_visible && !hdmi.paused);
	/* Foreground exit between supervisor polls: a full Settings tick must
	 * leave the child's status for its owner, even when a fast poll is due. */
	pid_t exiting = fork();
	assert(exiting >= 0);
	if (!exiting) _exit(37);
	siginfo_t exited;
	assert(!waitid(P_PID, exiting, &exited, WEXITED | WNOWAIT));
	sim_time += 2100;
	panel_tick(&hdmi);
	assert(waitpid(exiting, &state, WNOHANG) == exiting && WIFEXITED(state) && WEXITSTATUS(state) == 37);
	assert(panel_key(&hdmi, K_BACK, 1) == 1);
	sim_time += 1001; panel_tick(&hdmi);
	assert(!hdmi.active && !hdmi_overlay_visible && !hdmi.paused);
	assert(panel_key(&hdmi, K_BACK, 0) == 1);
	tap(&hdmi, K_SOURCE);
	assert(hdmi_overlay_visible && hdmi.pane == K_SOURCE);
	assert(panel_key(&hdmi, K_BACK, 1) == 1 && !hdmi_overlay_visible);
	assert(panel_key(&hdmi, K_BACK, 2) == 1);
	assert(panel_key(&hdmi, K_BACK, 0) == 1);
	assert(!ctl_home && !ctl_system_key && !ctl_launch[0]);
	assert(!kill(child,0));
	assert(!kill(child,SIGTERM) && waitpid(child,&state,0) == child && WIFSIGNALED(state));
	munmap(p.focus, sizeof(*p.focus)); close(focus_fd);
	puts("IR, paired remote, legacy shortcuts, PS, PLAY and display failure passed");
	puts("Game and HDMI settings passed short and held Back, framebuffer handoff and volume timeout");
	return 0;
}
