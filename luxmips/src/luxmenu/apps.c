/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu apps and media.
 *
 * Apps: /usr/share/luxmips/apps/NAME.app, "Key=Value" lines (design 9.7):
 *   Name, Name[CODE], Comment, Comment[CODE], Exec, Category, Icon, Remote=yes, Leave=hold-back, Needs=FILE
 * (Name= and Comment= are English; Name[de]=, Name[zh-CN]=, ... the other languages LuxMenu offers)
 * Exec "@console" and "@ambient" are the menu's own actions. Launching: the menu lets go of the
 * remote and the screen (plane off, framebuffer cleared, 1280x720x32 as the console has it),
 * runs Exec with /bin/sh in a session of its own, waits, then takes everything back and redraws.
 * Apps that read the remote themselves say Remote=yes; for all others the menu keeps listening
 * (without grabbing) and ends the app when BACK is held for 1 s (SIGTERM, SIGKILL after 2 s).
 *
 * Media: video, music and photo files on USB storage: /mnt/stick (the whole stick; when it holds
 * a root file system, its system folders are skipped) and /media/<each>, a few levels deep. */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "gamepad_focus.h"
#include "picture.h"
#include "lamp.h"
#include "power.h"
#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <sys/syscall.h>

struct app APPS[MAX_APPS];
int n_apps;
struct rail RAILS[16];
int n_rails;
struct media MEDIA;

static void trim(char *s)
{
	char *e = s + strlen(s);

	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
		*--e = 0;
}

static void set(char *dst, size_t cap, const char *v, int *prio, int p)
{
	if (p >= *prio) {
		size_t n = strlen(v);
		if (n >= cap) {
			n = cap - 1;
			/* Never split a multi-byte UTF-8 codepoint at the buffer edge. */
			while (n > 0 && ((unsigned char)v[n] & 0xc0) == 0x80)
				n--;
		}
		memcpy(dst, v, n);
		dst[n] = 0;
		*prio = p;
	}
}

/* how well a .app entry's [loc] tag fits the language lang: 2 the same code ("zh-CN"), 1 the same
 * base language ("zh" for zh-CN, "pt-BR" for pt; "_" counts as "-"), 0 another language */
int app_lang_rank(const char *loc, const char *lang)
{
	size_t i;

	for (i = 0; loc[i] && lang[i]; i++)
		if (tolower((unsigned char)loc[i]) != tolower((unsigned char)lang[i]) &&
		    !((loc[i] == '_' || loc[i] == '-') && (lang[i] == '_' || lang[i] == '-')))
			break;
	if (!loc[i] && !lang[i])
		return 2;
	if (i && (!loc[i] || loc[i] == '-' || loc[i] == '_') && (!lang[i] || lang[i] == '-' || lang[i] == '_') &&
	    (loc[i - 1] != '-' && loc[i - 1] != '_'))
		return 1;
	return 0;
}

static int parse_app(const char *path, const char *lang, struct app *a)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	int pn = -1, pc = -1, pcat = -1, pad_set = 0;
	struct stat st;

	if (!f)
		return -1;
	memset(a, 0, sizeof(*a));
	while (fgets(line, sizeof(line), f)) {
		char *eq, *k = line, loc[8] = "";
		int p = 0;

		trim(line);
		if (!*k || *k == '#' || !(eq = strchr(k, '=')))
			continue;
		*eq++ = 0;
		{
			char *br = strchr(k, '[');

			if (br) {
				sscanf(br + 1, "%7[^]]", loc);
				*br = 0;
				if (!(p = app_lang_rank(loc, lang)))
					continue;	/* another language */
			}
		}
		if (!strcmp(k, "Name")) set(a->name, sizeof(a->name), eq, &pn, p);
		else if (!strcmp(k, "Comment")) set(a->comment, sizeof(a->comment), eq, &pc, p);
		else if (!strcmp(k, "Category")) set(a->category, sizeof(a->category), eq, &pcat, p);
		else if (!strcmp(k, "Exec")) snprintf(a->exec, sizeof(a->exec), "%s", eq);
		else if (!strcmp(k, "Icon")) snprintf(a->icon, sizeof(a->icon), "%s", eq);
		else if (!strcmp(k, "Needs")) snprintf(a->needs, sizeof(a->needs), "%s", eq);
		else if (!strcmp(k, "Remote")) a->remote = !strcasecmp(eq, "yes");
		else if (!strcmp(k, "Pad")) a->pad = !strcasecmp(eq, "yes") ? 1 : 0, pad_set = 1;
		else if (!strcmp(k, "Leave")) a->leave_hold = !strcmp(eq, "hold-back") ? 1 : !strcmp(eq, "hold-menu") ? 2 : 0;
	}
	fclose(f);
	if (!a->name[0] || !a->exec[0])
		return -1;
	if (!a->category[0])
		snprintf(a->category, sizeof(a->category), "Apps");
	a->internal = a->exec[0] == '@';
	a->needs_missing = a->needs[0] && stat(sys_path(a->needs), &st);
	if (!a->internal) {
		char prog[160];

		sscanf(a->exec, "%159s", prog);
		if (prog[0] == '/' && access(sys_path(prog), X_OK))
			a->needs_missing = 2;		/* the program itself is not installed */
	}
	{
		const char *b = strrchr(path, '/');

		snprintf(a->file, sizeof(a->file), "%s", b ? b + 1 : path);
	}
	if (!pad_set)				/* games read the pad themselves; others get it as a remote */
		a->pad = !strcasecmp(a->category, "Games");
	if (!a->icon[0]) {
		const char *e = a->exec;

		if (strstr(e, "doom")) snprintf(a->icon, sizeof(a->icon), "flame");
		else if (!strcmp(e, "@console")) snprintf(a->icon, sizeof(a->icon), "terminal");
		else if (!strcmp(e, "@ambient")) snprintf(a->icon, sizeof(a->icon), "ambient");
		else if (!strcasecmp(a->category, "Games")) snprintf(a->icon, sizeof(a->icon), "games");
		else snprintf(a->icon, sizeof(a->icon), "apps");
	}
	return 0;
}

/* within a rail: the order of the entry files (alphabetical: name files "10-x.app" to
 * choose), the menu's own entries last */
static int app_cmp(const void *x, const void *y)
{
	const struct app *a = x, *b = y;

	if (!a->file[0] != !b->file[0])
		return a->file[0] ? -1 : 1;
	return strcmp(a->file, b->file);
}

static int rail_rank(const char *c)
{
	static const char *const order[] = { "Games", "Apps", "Phone & sound", "System" };
	unsigned i;

	for (i = 0; i < sizeof(order) / sizeof(order[0]); i++)
		if (!strcasecmp(c, order[i]))
			return (int)i;
	return 10;
}

void apps_scan(const char *lang)
{
	glob_t g;
	size_t i;
	int have_console = 0, have_terminal = 0, have_ambient = 0, have_games = 0, r, j, k;
	char pat[512];

	n_apps = 0;
	snprintf(pat, sizeof(pat), "%s", sys_path("/usr/share/luxmips/apps/*.app"));
	if (!glob(pat, 0, NULL, &g)) {
		for (i = 0; i < g.gl_pathc && n_apps < MAX_APPS - 3; i++)
			if (!parse_app(g.gl_pathv[i], lang, &APPS[n_apps])) {
				have_console |= !strcmp(APPS[n_apps].exec, "@console");
				have_terminal |= (strstr(APPS[n_apps].exec, "luxterm") != NULL);
				have_ambient |= !strcmp(APPS[n_apps].exec, "@ambient");
				have_games |= !strcmp(APPS[n_apps].exec, "@games");
				n_apps++;
			}
		globfree(&g);
	}
	/* Unified Game Launcher entry on the Games rail (all Category=Games .app
	 * entries remain in APPS[] for app_by_id / remote launch, and are browsed
	 * by category inside S_GAMES). */
	if (!have_games && n_apps < MAX_APPS) {
		struct app *a = &APPS[n_apps++];

		memset(a, 0, sizeof(*a));
		snprintf(a->name, sizeof(a->name), "%s", I("apps.games.name"));
		snprintf(a->comment, sizeof(a->comment), "%s", I("apps.games.comment"));
		snprintf(a->exec, sizeof(a->exec), "@games");
		snprintf(a->category, sizeof(a->category), "Games");
		snprintf(a->icon, sizeof(a->icon), "games");
		a->internal = a->remote = 1;
	}
	/* Keep a single universal Terminal in System: only expose raw @console if
	 * luxterm is absent. */
	if (!have_console && !have_terminal && n_apps < MAX_APPS) {
		struct app *a = &APPS[n_apps++];

		memset(a, 0, sizeof(*a));
		snprintf(a->name, sizeof(a->name), "%s", I("apps.console.name"));
		snprintf(a->comment, sizeof(a->comment), "%s", I("apps.console.comment"));
		snprintf(a->exec, sizeof(a->exec), "@console");
		snprintf(a->category, sizeof(a->category), "System");
		snprintf(a->icon, sizeof(a->icon), "terminal");
		a->internal = a->remote = 1;
	}
	if (!have_ambient && n_apps < MAX_APPS) {
		struct app *a = &APPS[n_apps++];

		memset(a, 0, sizeof(*a));
		snprintf(a->name, sizeof(a->name), "%s", I("apps.ambient.name"));
		snprintf(a->comment, sizeof(a->comment), "%s", I("apps.ambient.comment"));
		snprintf(a->exec, sizeof(a->exec), "@ambient");
		snprintf(a->category, sizeof(a->category), "System");
		snprintf(a->icon, sizeof(a->icon), "ambient");
		a->internal = a->remote = 1;
	}
	if (n_apps < MAX_APPS && !access(sys_path("/usr/local/bin/luxyoutube"), X_OK)) {
		struct app *a = &APPS[n_apps++];

		memset(a, 0, sizeof(*a));
		snprintf(a->file, sizeof(a->file), "youtube.app");
		snprintf(a->name, sizeof(a->name), "YouTube");
		snprintf(a->comment, sizeof(a->comment), "%s", I("apps.youtube.comment"));
		snprintf(a->exec, sizeof(a->exec), "@youtube");
		snprintf(a->category, sizeof(a->category), "Apps");
		snprintf(a->icon, sizeof(a->icon), "cast");
		a->internal = a->remote = 1;
	}
	qsort(APPS, (size_t)n_apps, sizeof(APPS[0]), app_cmp);
	n_rails = 0;
	for (r = 0; r <= 10; r++)				/* rails in the design's order, then the rest */
		for (j = 0; j < n_apps; j++) {
			struct rail *rl = NULL;

			/* Collapse individual games into the Game Launcher, move wireless cast
			 * receivers (AirPlay / DLNA / Miracast) into the Cast hub, and hide
			 * duplicate @console when universal Terminal (luxterm) exists. */
			if (!strcasecmp(APPS[j].category, "Games") && strcmp(APPS[j].exec, "@games"))
				continue;
			if (!strcasecmp(APPS[j].category, "Phone & sound"))
				continue;
			if (have_terminal && !strcmp(APPS[j].exec, "@console"))
				continue;
			if (rail_rank(APPS[j].category) != r)
				continue;
			for (k = 0; k < n_rails; k++)
				if (!strcasecmp(RAILS[k].name, APPS[j].category))
					rl = &RAILS[k];
			if (!rl) {
				if (n_rails == 16)
					continue;
				rl = &RAILS[n_rails++];
				memset(rl, 0, sizeof(*rl));
				snprintf(rl->name, sizeof(rl->name), "%s", APPS[j].category);
			}
			rl->idx[rl->n++] = j;
		}
}

/* ---------------------------------------------------------------- launching */
static void __attribute__((unused)) last_line(const char *path, long from, char *out, size_t cap)
{
	FILE *f = fopen(path, "r");
	char line[256];

	out[0] = 0;
	if (!f)
		return;
	fseek(f, from, SEEK_SET);
	while (fgets(line, sizeof(line), f)) {
		trim(line);
		if (line[0])
			snprintf(out, cap, "%s", line);
	}
	fclose(f);
}

char app_error[160];

/* ---------------------------------------------------------------- what is in front, and the control FIFO
 * For the phone remote (luxremote) and anything else on the box, so they can see what is in front
 * and leave an app that hangs:
 *   /run/luxmenu.front  key=value lines, replaced atomically on every change:
 *                       state=menu|app|console|other, and for an app name=, id= (.app basename),
 *                       pid= (its process group), since= (unix time)
 *   /run/luxmenu.ctl    FIFO (0600), one command per line: "launch <id>", "close", "home";
 *                       anything else is ignored */
#define FRONT	"/run/luxmenu.front"
#define CTL	"/run/luxmenu.ctl"
static int ctl = -1;
static char ctl_buf[256];
static size_t ctl_len;
char ctl_launch[64];			/* a "launch <id>" that waits for the running app to end */
int ctl_system_key;
int ctl_source_choice = -1;
int ctl_home;				/* "home"/"close" asked while an app ran: show Home after */

void front_write(const char *state, const struct app *a, int pid)
{
#ifndef LUXMENU_SIM
	const char *tmp = sys_path(FRONT ".tmp");
	FILE *f = fopen(tmp, "w");

	if (!f)
		return;
	fprintf(f, "state=%s\n", state);
	if (a) {
		char id[64];

		snprintf(id, sizeof(id), "%s", a->file);
		if (strlen(id) > 4 && !strcmp(id + strlen(id) - 4, ".app"))
			id[strlen(id) - 4] = 0;
		fprintf(f, "name=%s\nid=%s\npid=%d\nsince=%ld\n", a->name, id, pid, (long)time(NULL));
	}
	if (!fclose(f))
		rename(tmp, sys_path(FRONT));
#else
	(void)state; (void)a; (void)pid;
#endif
}

int ctl_fd(void)
{
#ifndef LUXMENU_SIM
	struct stat st;
	const char *path = sys_path(CTL);

	if (ctl >= 0 && (stat(path, &st) || !S_ISFIFO(st.st_mode))) {	/* removed under us */
		close(ctl);
		ctl = -1;
	}
	if (ctl < 0) {
		if (stat(path, &st) || !S_ISFIFO(st.st_mode)) {
			unlink(path);
			if (mkfifo(path, 0600))
				return -1;
		}
		ctl = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);	/* RDWR: no EOF when writers go */
		ctl_len = 0;
	}
#endif
	return ctl;
}

/* the next complete command line, or 0 */
int ctl_read(char *out, size_t cap)
{
	for (;;) {
		char *nl = memchr(ctl_buf, '\n', ctl_len);
		ssize_t r;

		if (nl) {
			size_t n = (size_t)(nl - ctl_buf);

			snprintf(out, cap, "%.*s", (int)n, ctl_buf);
			memmove(ctl_buf, nl + 1, ctl_len - n - 1);
			ctl_len -= n + 1;
			return 1;
		}
		if (ctl < 0 || ctl_len == sizeof(ctl_buf))
			return ctl_len = 0, 0;
		r = read(ctl, ctl_buf + ctl_len, sizeof(ctl_buf) - ctl_len);
		if (r <= 0)
			return 0;
		ctl_len += (size_t)r;
	}
}

const struct app *app_by_id(const char *id)
{
	int i;
	size_t n = strlen(id);

	for (i = 0; i < n_apps; i++)
		if (!strncmp(APPS[i].file, id, n) && (!APPS[i].file[n] || !strcmp(APPS[i].file + n, ".app")))
			return &APPS[i];
	return NULL;
}

#ifndef LUXMENU_SIM
struct app_panel {
	int source, pane, row, active, paused, console, full, consume_back_release, app_owns_menu;
	pid_t pid;
	struct luxmenu_focus *focus;
	int game_key, menu_down, menu_tap, chord_remote;
	uint32_t menu_time, volume_until;
	int power_hud, power_stopped;	/* POWER's card in the volume mark's place; paused for sleep */
};

static void panel_draw(const struct app_panel *p)
{
	if (p->pane == K_SOURCE) ui_app_source_draw(p->source, p->row);
	if (p->full) ui_app_settings_draw();
	else if (p->pane == K_SETTINGS) ui_quick_draw(p->row);
	if (p->pane && p->app_owns_menu && !p->full) ui_game_key_hint(p->pane);
	if (p->power_hud) {
		if (!p->full) power_card_draw();	/* (full Settings draws it among its overlays) */
	} else if (p->volume_until) ui_volume_draw();
}

static void panel_render(struct app_panel *p)
{
	time_freeze(1);
	dirty_clear();
	gfx_record(); panel_draw(p); gfx_diff(); dirty_erase();
	gfx_draw(); panel_draw(p);
	time_freeze(0);
	if (p->source == 1) {
		disp_present();
		disp_hdmi_overlay(1);
	} else disp_app_compose(p->pane, p->volume_until != 0 || p->power_hud);
	gfx_swap();
	dirty_clear();
}

static void panel_end_full(struct app_panel *p)
{
	if (!p->full) return;
	ui_app_settings_end();
	if (p->source != 1) disp_app_full(0);
	p->full = 0;
}

/* Report drawer input boundaries in the same clock selected on the game's evdev fd. */
static void panel_resume(struct app_panel *p)
{
	if (p->focus) {
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		__atomic_store_n(&p->focus->resumed_sec, (uint32_t)t.tv_sec, __ATOMIC_RELAXED);
		__atomic_store_n(&p->focus->resumed_usec, (uint32_t)(t.tv_nsec / 1000), __ATOMIC_RELAXED);
		__atomic_store_n(&p->focus->modal, 0, __ATOMIC_RELEASE);
	}
	if (p->paused) { kill(-p->pid, SIGCONT); p->paused = 0; }
}

static int panel_pause(struct app_panel *p)
{
	if (p->paused || p->pid <= 0 || p->source) return 0;
	if (kill(-p->pid, SIGSTOP)) return -1;
	p->paused = 1;
	if (p->focus) __atomic_store_n(&p->focus->modal, 1, __ATOMIC_RELEASE);
	/* Observe the stop before sampling the framebuffer. Leave exit status to
	 * app_launch and bound the wait if the task is stuck in a driver. */
	for (int i = 0; i < 100; i++) {
		siginfo_t info = {0};
		if (waitid(P_PID, p->pid, &info, WSTOPPED | WEXITED | WNOHANG | WNOWAIT)) break;
		if (info.si_pid) {
			if (info.si_code == CLD_STOPPED) return 0;
			break;
		}
		usleep(1000);
	}
	panel_resume(p);
	return -1;
}

static int game_focus_create(struct app_panel *p)
{
	int fd = syscall(SYS_memfd_create, "luxmenu-game-focus", 1 /* MFD_CLOEXEC */);
	if (fd < 0) return -1;
	if (!ftruncate(fd, sizeof(*p->focus))) {
		void *map = mmap(NULL, sizeof(*p->focus), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (map != MAP_FAILED) { p->focus = map; return fd; }
	}
	close(fd);
	return -1;
}

static void panel_finish(struct app_panel *p)
{
	if (!p->active) return;
	panel_end_full(p);
	p->pane = 0; p->volume_until = 0;
	if (p->source == 1) {
		/* Clear only our last items; hide the graphics plane only while HDMI is still alive. */
		panel_render(p);
		if (p->pid > 0)
			disp_hdmi_overlay(0);
	} else disp_app_end();
	if (p->paused) panel_resume(p);
	if (!p->console) gfx_release();
	p->active = 0;
}

static int panel_begin(struct app_panel *p)
{
	if (p->active) return 0;
	if (gfx_reacquire()) return -1;
	if (p->source != 1 && disp_app_begin()) {
		if (!p->console) gfx_release();
		return -1;
	}
	memset(cv, 0, (size_t)SW * SH * sizeof(*cv));
	gfx_reset_record();
	p->active = 1;
	return 0;
}

static void panel_close_drawer(struct app_panel *p)
{
	if (!p->volume_until) {
		panel_finish(p);
		return;
	}
	panel_end_full(p);
	p->pane = 0;
	/* Restore the game's framebuffer before allowing its renderer to write again. */
	panel_render(p);
	if (p->paused) panel_resume(p);
}

static int panel_event(struct app_panel *p, const struct key_ev *ev);

static void game_key(int code, int value)
{
	struct key_ev ev = { .raw = code, .value = value };
	input_app_forward(&ev);
}

static int panel_tick(struct app_panel *p)
{
	if (p->menu_down && !p->pane && now_ms() - p->menu_time >= 700) {
		p->menu_down = 0;
		struct key_ev hold = { .key = K_SETTINGS, .value = 1, .t = now_ms() };
		panel_event(p, &hold);
	} else if (p->menu_tap && now_ms() - p->menu_time >= 700) {
		if (!p->pane && p->menu_tap == 1) { game_key(KEY_MENU, 1); game_key(KEY_MENU, 0); }
		p->menu_tap = 0;
	}
	if (p->full) {
		int redraw;
		if (ui_app_settings_tick(&redraw)) {
			p->consume_back_release = 1;
			panel_close_drawer(p);
		} else if (redraw) panel_render(p);
	}
	if (p->volume_until && (int32_t)(now_ms() - p->volume_until) >= 0) {
		p->volume_until = 0;
		if (p->pane || p->power_hud) panel_render(p);
		else panel_finish(p);
	}
	/* Games write directly to fb0. Refresh just the badge while frames arrive. */
	if (p->volume_until && !p->pane && p->source != 1 && !disp_app_layered()) {
		disp_app_compose(0, 1);
		return 16;
	}
	return p->volume_until ? 80 : 100;
}

/* 1 consumes the event. -1 transfers the selected destination to the shell. */
static int panel_event(struct app_panel *p, const struct key_ev *ev)
{
	int key = ev->key, value = ev->value;
	/* The physical and paired remotes have dedicated system keys. A legacy
	 * paired MENU is also a game button: delay its tap to recognize MENU+INPUT. */
	if (ev->remote == 2 && key == K_HOME && p->focus) key = K_SETTINGS;
	if (p->app_owns_menu && key == K_PLAY && (p->game_key || (p->pane && !p->full && value == 1))) {
		if (!p->game_key) {
			p->menu_tap = 0;
			p->game_key = p->pane == K_SOURCE ? KEY_HOME : KEY_MENU;
			panel_close_drawer(p);
		}
		game_key(p->game_key, value);
		if (!value) p->game_key = 0;
		return 1;
	}
	if (p->app_owns_menu && ev->raw && key == K_MENU && !p->pane) {
		if (value == 1) { p->menu_time = ev->t; p->menu_down = 1; p->menu_tap = 0; }
		if (!value && p->menu_down) {
			p->menu_time = ev->t; p->menu_down = 0; p->menu_tap = 1; p->chord_remote = ev->remote;
		}
		return 1;
	}
	if (p->app_owns_menu && value == 1 && ev->raw && p->menu_tap &&
	    ev->remote == p->chord_remote && ev->t - p->menu_time < 700 &&
	    (key == K_SOURCE || (key == K_HOME && ev->raw == KEY_HOME))) {
		p->menu_tap = 0;
		if (p->pane == K_SETTINGS) return 1;
		key = K_SETTINGS;
	}
	if (p->app_owns_menu && key == K_SETTINGS && !value && ev->raw && p->pane == K_SETTINGS) {
		p->menu_time = ev->t; p->chord_remote = ev->remote; p->menu_tap = 2;
	}
	if (value == 1 && p->menu_tap) {
		if (p->menu_tap == 1 && !p->pane) { game_key(KEY_MENU, 1); game_key(KEY_MENU, 0); }
		p->menu_tap = 0;
	}
	if (key == K_BACK && p->consume_back_release) {
		if (value != 2) p->consume_back_release = 0;
		if (value != 1) return 1;
	}
	if (key == K_VOLUP || key == K_VOLDOWN || key == K_MUTE) {
		if (value == 1 || (value == 2 && key != K_MUTE)) {
			ui_volume_change(key);
			if (!panel_begin(p)) {
				p->volume_until = now_ms() + 1500;
				panel_render(p);
			}
		}
		return 1;
	}
	if (p->full && key != K_SOURCE && key != K_HOME && key != K_SETTINGS && key != K_MENU) {
		int done = ui_app_settings_key(ev);
		if (done) {
			panel_close_drawer(p);
			return done == 2 ? -1 : 1;
		}
		panel_render(p);
		return 1;
	}
	if (p->full && key == K_MENU) {
		if (value == 1) panel_close_drawer(p);
		return 1;
	}
	if (!p->pane && key == K_MENU && p->source)
		key = K_SETTINGS;
	/* POWER (one short press, power.c) opens Settings > Power over any app, as in the menu */
	if (!p->pane && key != K_SOURCE && key != K_SETTINGS && !(key == K_POWER && !p->console)) return 0;
	if (!value || (value == 2 && key != K_UP && key != K_DOWN && key != K_LEFT && key != K_RIGHT))
		return 1;
	if (key == K_SOURCE || key == K_SETTINGS || key == K_POWER) {
		if (key == p->pane) { panel_close_drawer(p); return 1; }
		panel_end_full(p);
		if (panel_pause(p)) return 1;
		if (panel_begin(p)) {
			if (p->paused) panel_resume(p);
			if (p->pid > 0 && !p->source) return 1;
			ctl_system_key = key; ctl_source_choice = -1;
			return -1;
		}
		input_app_release();
		p->pane = key; p->row = key == K_SOURCE ? p->source : 0;
		if (key == K_POWER) {
			p->pane = K_SETTINGS;
			if (p->source == 1 || !disp_app_full(1)) {
				ui_app_settings_begin(); p->full = 1; ui_app_settings_key(ev);
			}
		}
	} else if (key == K_HOME) {
		panel_finish(p); ctl_home = 1; return -1;
	} else if (key == K_BACK) {
		p->consume_back_release = 1;
		panel_close_drawer(p); return 1;
	} else if (p->pane == K_SETTINGS) {
		int action = ui_quick_key(&p->row, key);
		if (action == 1) { panel_close_drawer(p); return 1; }
		if (action == 2) {
			if (p->console) {
				panel_finish(p); ctl_system_key = K_SETTINGS; ctl_source_choice = -2;
				return -1;
			}
			if (p->source != 1 && disp_app_full(1)) { panel_render(p); return 1; }
			ui_app_settings_begin();
			p->full = 1;
		}
	} else if (key == K_OK) {
		int selected = p->row;
		panel_close_drawer(p);
		if (selected == p->source && selected != 0) return 1;
		ctl_system_key = K_SOURCE; ctl_source_choice = selected;
		return -1;
	} else if (key == K_UP || key == K_DOWN) {
		p->row = (p->row + (key == K_UP ? 2 : 1)) % 3;
	}
	panel_render(p);
	return 1;
}

static int panel_key(struct app_panel *p, int key, int value)
{
	struct key_ev ev = { .key = key, .value = value, .t = now_ms() };
	return panel_event(p, &ev);
}

static struct app_panel console_panel = {.console = 1};

int app_console_key(int key, int value) { return panel_key(&console_panel, key, value); }
int app_console_wait(void) { return console_panel.active ? panel_tick(&console_panel) : 1000; }
void app_console_close(void) { panel_finish(&console_panel); }

/* A receiver from the Cast page (AirPlay, Miracast, DLNA) playing in the background has the
 * screen as an app would: the volume mark and the drawers go to the overlay layer through the
 * same panel. Its process is never stopped (source != 0); a destination picked in a drawer
 * returns -1 (ctl_system_key / ctl_home say where), and the caller stops the receiver. */
static struct app_panel cast_panel = {.source = 2};

int app_cast_key(int key, int value) { return panel_key(&cast_panel, key, value); }
int app_cast_wait(void) { return cast_panel.active ? panel_tick(&cast_panel) : 1000; }
void app_cast_close(void) { panel_finish(&cast_panel); }

/* ---------------------------------------------------------------- POWER while an app runs
 * power.c has the timing; here is what its actions mean for the app. Sleep stops the app's
 * process group itself (not panel_pause: closing a drawer must never resume a sleeping app);
 * a receiver (HDMI, Miracast, DLNA) cannot pause and ends; power off ends any app first so it
 * can save (SIGTERM, SIGKILL after 2 s, as the phone's "close"). */
static void power_stop(struct app_panel *p, int stop)
{
	if (p->pid <= 0 || p->source || p->power_stopped == stop)
		return;
	if (stop && p->focus)
		__atomic_store_n(&p->focus->modal, 1, __ATOMIC_RELEASE);
	if (kill(-p->pid, stop ? SIGSTOP : SIGCONT))
		return;
	p->power_stopped = stop;
	if (!stop && p->focus) {	/* as panel_resume: the game learns where its input resumes */
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		__atomic_store_n(&p->focus->resumed_sec, (uint32_t)t.tv_sec, __ATOMIC_RELAXED);
		__atomic_store_n(&p->focus->resumed_usec, (uint32_t)(t.tv_nsec / 1000), __ATOMIC_RELAXED);
		__atomic_store_n(&p->focus->modal, 0, __ATOMIC_RELEASE);
	}
}

/* POWER's card over an app or the console, in the volume mark's place; ms to its next frame */
static int panel_power(struct app_panel *p)
{
	if (!p->active)
		p->power_hud = 0;	/* (the panel was finished meanwhile) */
	if (!power_card()) {
		if (p->power_hud) {
			p->power_hud = 0;
			if (p->pane || p->volume_until) panel_render(p);
			else panel_finish(p);
		}
		return INT_MAX;
	}
	if (!p->power_hud) {
		if (panel_begin(p))
			return 250;
		p->power_hud = 1;
	}
	panel_render(p);		/* (the countdown's ring moves; games keep drawing under it) */
	return 33;
}

int app_console_power(void) { return panel_power(&console_panel); }

/* one of power.c's actions; 1: the app has to end now */
static int power_app(struct app_panel *p, int action)
{
	struct key_ev ev = { K_POWER, 1, 1, now_ms(), 0, 0, KEY_POWER };
	int handled;

	switch (action) {
	case PA_SINGLE:			/* as the key itself did before power.c */
		handled = panel_event(p, &ev);
		if (!handled) input_app_forward(&ev);
		ev.value = 0;
		if (handled >= 0 && !panel_event(p, &ev)) input_app_forward(&ev);
		return handled < 0;
	case PA_SLEEP:
		lamp_tick(now_ms(), 1);
		if (p->pane || p->full) panel_close_drawer(p);
		if (p->source) { ctl_home = 1; return 1; }
		power_stop(p, 1);
		return 0;
	case PA_OFF:
		lamp_tick(now_ms(), 1);
		ctl_home = 1;
		return 1;
	case PA_DARK:
		power_hw_dark(1);
		return 0;
	case PA_WAKE:
		power_hw_light(1);
		power_stop(p, 0);
		return 0;
	case PA_HALT:
		power_hw_halt();
		return 1;
	}
	return 0;
}

static void exec_app(const struct app *a)
{
	if (a->media_arg)
		execl(a->exec, a->exec, a->media_arg, a->extra_arg, (char *)NULL);
	else
		execl("/bin/sh", "sh", "-c", a->exec, (char *)NULL);
}
#endif

#ifdef LUXMENU_SIM
int app_cast_key(int key, int value) { (void)key; (void)value; return 0; }
int app_cast_wait(void) { return 1000; }
void app_cast_close(void) {}
#endif

#ifndef LUXMENU_SIM
/* the app's process: its own session, /dev/null in, the log out, default signals,
 * the gamepad focus page passed by number (LUXMENU_FOCUS_ENV), then exec */
static void app_child(const struct app *a, const char *log, int focus_fd)
{
	int fd = open("/dev/null", O_RDONLY), lf = open(log, O_WRONLY | O_CREAT | O_APPEND, 0644);
	sigset_t none;

	setsid();
	dup2(fd, 0);
	if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); }
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGPIPE, SIG_DFL); signal(SIGUSR1, SIG_DFL); signal(SIGUSR2, SIG_DFL);
	signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL);
	unsetenv(LUXMENU_FOCUS_ENV);
	if (focus_fd >= 0 && !fcntl(focus_fd, F_SETFD, 0)) {
		char number[24];
		snprintf(number, sizeof(number), "%d", focus_fd);
		setenv(LUXMENU_FOCUS_ENV, number, 1);
	}
	setenv("HOME", "/root", 1);
	setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
	if (chdir("/root"))
		(void)!chdir("/");
	exec_app(a);
	_exit(127);
}

/* the app runs: what the supervisor tracks meanwhile */
struct supervisor {
	const struct app *a;
	struct app_panel *panel;
	pid_t pid;
	uint32_t back_down, home_down;	/* BACK / HOME held since (0: not held) */
	uint32_t term_at;		/* TERM sent at (0: not yet); KILL follows 2 s later */
};

/* asks the app's whole process group to end */
static void sup_term(struct supervisor *s)
{
	uint32_t t;

	if (!s->term_at) /* its picture goes to black first: its mode change and the menu's return do not show */
		picture_fade(256, 0, 180);
	kill(-s->pid, SIGTERM);
	t = now_ms();
	s->term_at = t ? t : 1;
}

/* sleeps until input, the FIFO or the next deadline of the panel or POWER */
static void sup_wait(struct supervisor *s)
{
	struct pollfd pf[20];
	int fds[20], n, i;

	n = input_fds(fds, 19);
	if (ctl_fd() >= 0)
		fds[n++] = ctl_fd();
	for (i = 0; i < n; i++) { pf[i].fd = fds[i]; pf[i].events = POLLIN; }
	{
		int wait_ms = panel_tick(s->panel), card_ms = panel_power(s->panel), power_ms = power_wait();

		if (card_ms < wait_ms) wait_ms = card_ms;
		if (power_ms < wait_ms) wait_ms = power_ms;
		poll(pf, (nfds_t)n, wait_ms);
	}
}

/* the phone: close it, or something else */
static void sup_ctl(struct supervisor *s)
{
	char cmd[128];

	while (ctl_read(cmd, sizeof(cmd))) {
		if (power_wake_for(cmd))	/* asleep: awake first (power.c) */
			power_app(s->panel, PA_WAKE);
		if (!strcmp(cmd, "source") || !strcmp(cmd, "settings")) {
			int key = !strcmp(cmd, "source") ? K_SOURCE : K_SETTINGS;
			if (!s->term_at && panel_key(s->panel, key, 1) < 0)
				sup_term(s);
		} else if (!strcmp(cmd, "close") || !strcmp(cmd, "home") || !strncmp(cmd, "launch ", 7)) {
			/* Keep only the latest destination while the old app shuts down. */
			ctl_system_key = 0;
			ctl_source_choice = -1;
			ctl_home = strncmp(cmd, "launch ", 7) != 0;
			if (ctl_home)
				ctl_launch[0] = 0;
			else
				snprintf(ctl_launch, sizeof(ctl_launch), "%s", cmd + 7);
			if (!strncmp(cmd, "launch hdmi", 11) && s->panel->source == 1) {
				ctl_launch[0] = 0;
				continue;
			}
			if (!s->term_at) {
				panel_finish(s->panel);
				sup_term(s);
			}
		}
	}
}

/* keys: the panel's first (drawers), then the app's; HOME / PS leaves HDMI and
 * Cast at once, held 1 s any app; BACK held 1 s leaves an app that does not
 * read the remote itself */
static void sup_keys(struct supervisor *s)
{
	const struct app *a = s->a;
	struct key_ev ev;

	while (input_read(&ev)) {			/* the app may have grabbed the devices: then nothing arrives */
		if (power_input(&ev))		/* POWER, and any key while asleep (power.c) */
			continue;
		int handled = s->term_at ? 0 : panel_event(s->panel, &ev);
		if (handled < 0) {
			panel_finish(s->panel);
			sup_term(s);
		}
		if (handled) { s->home_down = s->back_down = 0; continue; }
		input_app_forward(&ev);
		if (ev.remote == 2 && !a->pad)	/* the pad, as a remote, for an app that does not read it */
			input_pad_remote(ev.key, ev.value);
		if (ev.key == K_HOME) {		/* Home / PS leaves HDMI/Cast immediately; held 1 s leaves any app */
			if (ev.value == 1) {
				if (s->panel->source) {
					ctl_home = 1;
					sup_term(s);
				} else {
					s->home_down = ev.t ? ev.t : 1;
				}
			} else if (!ev.value)
				s->home_down = 0;
			continue;
		}
		/* The built-in media player receives short Back itself. Keep the
		 * supervisor's hold available if it stops servicing input.
		 * HDMI does not consume Back when no overlay drawer is open:
		 * exit cleanly to Home on short Back press or release. */
		if (ev.key != K_BACK || (a->remote && !a->media_arg))
			continue;
		if (ev.value == 1) {
			if (s->panel->source == 1) {
				ctl_home = 1;
				sup_term(s);
			} else {
				s->back_down = ev.t ? ev.t : 1;
			}
		} else if (!ev.value)
			s->back_down = 0;
	}
}

/* POWER's actions due now (power.c) */
static void sup_power(struct supervisor *s)
{
	int act;

	while ((act = power_next()) != PA_NONE)
		if (power_app(s->panel, act) && !s->term_at) {
			panel_finish(s->panel);
			sup_term(s);
			if (s->panel->power_stopped) {	/* (stopped for sleep: let it see the TERM) */
				kill(-s->pid, SIGCONT);
				s->panel->power_stopped = 0;
			}
		}
}

/* the 1 s holds of HOME and BACK; KILL 2 s after TERM */
static void sup_holds(struct supervisor *s)
{
	if (s->home_down && !s->term_at && now_ms() - s->home_down >= 1000) {
		ctl_home = 1;
		sup_term(s);
	}
	if (s->back_down && !s->term_at && now_ms() - s->back_down >= 1000)
		sup_term(s);
	if (s->term_at && now_ms() - s->term_at >= 2000)
		kill(-s->pid, SIGKILL);
}

/* the log line and app_error for the menu's notice; 1 = the app failed */
static int app_report(const struct app *a, const char *log, long from, uint32_t t0, int status, int wait_error,
		      uint32_t term_at)
{
	if (wait_error) {
		snprintf(app_error, sizeof(app_error), I("apps.err.wait_fmt"), strerror(wait_error));
		fprintf(stderr, "luxmenu: %s: %s\n", a->name, app_error);
	} else {
		fprintf(stderr, "luxmenu: %s ended (%s %d) after %u ms\n", a->name, WIFEXITED(status) ? "status" : "signal",
			WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status), now_ms() - t0);
	}
	int failed = wait_error || (!term_at && (!WIFEXITED(status) || WEXITSTATUS(status) != 0));
	if (failed && !wait_error && now_ms() - t0 < 5000) {
		last_line(log, from, app_error, sizeof(app_error));
		if (!app_error[0])
			snprintf(app_error, sizeof(app_error), I("apps.err.ended_fmt"), WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	}
	return failed;
}
#endif

int app_launch(const struct app *a)
{
#ifdef LUXMENU_SIM
	fprintf(stderr, "luxmenu-sim: would run \"%s\"\n", a->exec);
	if (a->media_arg) fprintf(stderr, "luxmenu-sim: player argv[1]=%s\n", a->media_arg);
	if (a->extra_arg) fprintf(stderr, "luxmenu-sim: player argv[2]=%s\n", a->extra_arg);
	app_error[0] = 0;
	return 0;
#else
	const char *log = sys_path("/run/luxmenu-app.log");
	struct stat st;
	long from = stat(log, &st) ? 0 : (long)st.st_size;
	uint32_t t0 = now_ms();
	int status = 0, wait_error = 0, failed;
	pid_t pid;
	struct app_panel panel = { .source = !strcmp(a->file, "hdmi.app") ? 1 :
		(!strcmp(a->file, "miracast.app") || !strcmp(a->file, "dlna.app")) ? 2 : 0,
		.app_owns_menu = (a->remote && (a->leave_hold == 2 || !strcasecmp(a->category, "Games"))) };
	int focus_fd = a->pad && panel.app_owns_menu ? game_focus_create(&panel) : -1;

	app_error[0] = 0;
	input_app_mode(1);
	disp_release();
	pid = fork();
	if (pid < 0) {
		if (focus_fd >= 0) { close(focus_fd); munmap(panel.focus, sizeof(*panel.focus)); }
		disp_reclaim();
		input_app_mode(0);
		snprintf(app_error, sizeof(app_error), I("apps.err.start_fmt"), strerror(errno));
		return -1;
	}
	if (!pid)
		app_child(a, log, focus_fd);
	if (focus_fd >= 0) close(focus_fd);
	fprintf(stderr, "luxmenu: started %s (pid %d): %s\n", a->name, (int)pid, a->exec);
	front_write("app", a, (int)pid);
	panel.pid = pid;
	struct supervisor s = { .a = a, .panel = &panel, .pid = pid };

	for (;;) {
		pid_t w = waitpid(pid, &status, WNOHANG);

		if (w == pid)
			break;
		if (w < 0) {
			if (errno == EINTR) continue;
			wait_error = errno;
			break;
		}
		sup_wait(&s);
		if (disp_poll_vt()) panel_finish(&panel);
		sup_ctl(&s);
		sup_keys(&s);
		sup_power(&s);
		sup_holds(&s);
	}
	failed = app_report(a, log, from, t0, status, wait_error, s.term_at);
	/* The leader has been reaped or is no longer waitable. Its former
	 * group ID must never be used for the drawer's resume signal. */
	panel.pid = 0;
	panel.paused = 0;
	panel_finish(&panel);
	if (panel.focus) munmap(panel.focus, sizeof(*panel.focus));
	ui_fade_black();		/* (an app that ended by itself: dark now, the menu's first frame fades in) */
	input_flush();
	disp_console_reset();		/* (it may have died with tty1 in graphics mode: see disp_dev.c) */
	disp_reclaim();
	input_app_mode(0);
	return failed ? -1 : 0;
#endif
}

/* ---------------------------------------------------------------- media */
static int kind_of(const char *name)
{
	static const char *const vid[] = { "mkv", "mp4", "m4v", "avi", "mov", "webm", "mpg", "mpeg", "ts", "wmv", "flv", "3gp", NULL };
	static const char *const mus[] = { "mp3", "flac", "ogg", "oga", "opus", "wav", "m4a", "aac", "wma", NULL };
	static const char *const pho[] = { "jpg", "jpeg", "png", "gif", "bmp", "webp", "heic", NULL };
	const char *e = strrchr(name, '.');
	int i;

	if (!e || e == name)
		return -1;
	e++;
	for (i = 0; vid[i]; i++) if (!strcasecmp(e, vid[i])) return MS_VIDEO;
	for (i = 0; mus[i]; i++) if (!strcasecmp(e, mus[i])) return MS_MUSIC;
	for (i = 0; pho[i]; i++) if (!strcasecmp(e, pho[i])) return MS_PHOTO;
	return -1;
}

static int cur_root;			/* which scan root walk() is in */
static const char *const media_roots[] = { "/mnt/stick", "/media", "/root/media" };

void media_path(const struct mfile *m, char *out, size_t cap)
{
	snprintf(out, cap, "%s/%s%s", sys_path(media_roots[m->root]), m->dir, m->name);
}

static void add_file(int kind, const char *name, const char *dir, long long size, long mtime)
{
	struct mfile *m;

	if (MEDIA.n[kind] == MEDIA.cap[kind]) {
		int cap = MEDIA.cap[kind] ? MEDIA.cap[kind] * 2 : 64;
		if (cap > 4000) return;
		struct mfile *p = realloc(MEDIA.f[kind], sizeof(*p) * (size_t)cap);

		if (!p)
			return;
		MEDIA.f[kind] = p;
		MEDIA.cap[kind] = cap;
	}
	size_t namesz = strlen(name) + 1, dirsz = strlen(dir) + 1;
	char *strings = malloc(namesz + dirsz);
	if (!strings) return;
	m = &MEDIA.f[kind][MEDIA.n[kind]++];
	m->name = memcpy(strings, name, namesz);
	m->dir = memcpy(strings + namesz, dir, dirsz);
	m->size = size;
	m->mtime = mtime;
	m->kind = kind;
	m->root = cur_root;
}

static int is_system_dir(const char *n)
{
	static const char *const sys[] = { "bin", "boot", "dev", "etc", "home", "lib", "lib32", "lib64", "libx32", "lost+found",
					   "media", "mnt", "opt", "proc", "root", "run", "sbin", "srv", "sys", "tmp",
					   "usr", "var", "luxmips", "snap", NULL };
	int i;

	for (i = 0; sys[i]; i++)
		if (!strcmp(n, sys[i]))
			return 1;
	return 0;
}

static int budget;

/* returns the number of media files below dir */
static int walk(const char *path, const char *rel, int depth, int sysroot)
{
	DIR *d = opendir(path);
	struct dirent *de;
	int found = 0;

	if (!d)
		return 0;
	while ((de = readdir(d)) && budget > 0) {
		char p[PATH_MAX], r[PATH_MAX];
		struct stat st;
		int k;

		budget--;
		if (de->d_name[0] == '.')
			continue;
		if (snprintf(p, sizeof(p), "%s/%s", path, de->d_name) >= (int)sizeof(p) || stat(p, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			int n;

			if (depth >= 4 || (sysroot && !depth && is_system_dir(de->d_name)))
				continue;
			if (snprintf(r, sizeof(r), "%s%s/", rel, de->d_name) >= (int)sizeof(r)) continue;
			n = walk(p, r, depth + 1, 0);
			found += n;
			if (!depth && n)
				add_file(MS_FOLDER, de->d_name, rel, n, (long)st.st_mtime);
		} else if (S_ISREG(st.st_mode) && (k = kind_of(de->d_name)) >= 0) {
			add_file(k, de->d_name, rel, (long long)st.st_size, (long)st.st_mtime);
			found++;
		}
	}
	closedir(d);
	return found;
}

static int mf_cmp(const void *a, const void *b)
{
	return strcasecmp(((const struct mfile *)a)->name, ((const struct mfile *)b)->name);
}

void media_scan(void)
{
	const char *const *roots = media_roots;	/* the stick, other mounts, and the projector's own folder */
	struct statvfs vs;
	unsigned i;
	int k;

	for (k = 0; k < MS_COUNT; k++) {
		for (int j = 0; j < MEDIA.n[k]; j++) free(MEDIA.f[k][j].name);
		MEDIA.n[k] = 0;
	}
	MEDIA.have_storage = 0;
	MEDIA.total_bytes = 0;
	budget = 20000;
	for (i = 0; i < 3; i++) {
		char p[300], u[300];
		struct stat st;
		int sysroot;

		snprintf(p, sizeof(p), "%s", sys_path(roots[i]));
		if (stat(p, &st) || !S_ISDIR(st.st_mode))
			continue;
		cur_root = (int)i;
		if (i == 2) {				/* /root/media: copied over SSH (luxplay's test clips) */
			if (walk(p, "", 0, 0))
				MEDIA.have_storage = 1;
			continue;
		}
		if (i == 1) {				/* /media/<label>/... */
			DIR *d = opendir(p);
			struct dirent *de;

			while (d && (de = readdir(d))) {
				char q[600];

				if (de->d_name[0] == '.')
					continue;
				snprintf(q, sizeof(q), "%s/%s", p, de->d_name);
				if (!stat(q, &st) && S_ISDIR(st.st_mode)) {
					char rel[300];

					snprintf(rel, sizeof(rel), "%s/", de->d_name);
					MEDIA.have_storage = 1;
					walk(q, rel, 1, 0);
				}
			}
			if (d)
				closedir(d);
			continue;
		}
		snprintf(u, sizeof(u), "%s/usr", p);
		sysroot = !stat(u, &st);
		snprintf(u, sizeof(u), "%s/luxmips", p);
		sysroot |= !stat(u, &st);
		/* the stick is mounted whole; it counts as "a USB stick" for Media only if mounted */
		if (!statvfs(p, &vs) && vs.f_blocks) {
			MEDIA.have_storage = 1;
			MEDIA.total_bytes = (long long)vs.f_blocks * (long long)vs.f_frsize;
		}
		walk(p, "", 0, sysroot);
	}
	for (k = 0; k < MS_COUNT; k++)
		if (MEDIA.n[k] > 1)
			qsort(MEDIA.f[k], (size_t)MEDIA.n[k], sizeof(struct mfile), mf_cmp);
	MEDIA.scanned = 1;
}
