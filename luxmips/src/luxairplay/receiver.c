/* SPDX-License-Identifier: GPL-2.0-only */
/* luxairplay: the "LuxMIPS Audio" receiver. It runs Shairport Sync (classic RAOP) as a child,
 * pipes its PCM into vf-play, and shows the PIN screen unless --headless (the Cast menu's group,
 * presentation/group.c, then passes the shared PIN on fd 3). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lxscreen.h"
#include "lxui.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

#define TITLE "LuxMIPS Audio"
#define RATE 44100
struct paths {
	const char *server, *player, *run;
	int port;
};
static volatile sig_atomic_t stop;
static void interrupted(int sig) { (void)sig; stop = 1; }
static uint64_t ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void finish(pid_t *child)
{
	if (*child <= 0) return;
	pid_t pid = *child;
	*child = -1;
	kill(pid, SIGTERM);
	for (int n = 0; n < 45; n++) {
		pid_t r = waitpid(pid, NULL, WNOHANG);
		if (r == pid || (r < 0 && errno == ECHILD)) return;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static int alive(pid_t *pid)
{
	int status;
	pid_t r = waitpid(*pid, &status, WNOHANG);
	if (!r || (r < 0 && errno == EINTR)) return 1;
	if (r == *pid) fprintf(stderr, "luxairplay: child %ld status=%d\n", (long)r, status);
	*pid = -1;
	return 0;
}

static pid_t child_process(char *const args[], int fd, int std, pid_t parent)
{
	pid_t pid = fork();
	if (pid) return pid;
	signal(SIGTERM, SIG_DFL);
	if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent) _exit(126);
	signal(SIGINT, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
	if (dup2(fd, std) < 0) _exit(126);
	execv(args[0], args);
	perror(args[0]);
	_exit(127);
}

static int spawn_pipe(char *const args[], int reader, pid_t *pid)
{
	int ends[2];
	if (pipe2(ends, O_CLOEXEC)) return -1;
	*pid = child_process(args, ends[reader ? 1 : 0], reader ? 1 : 0, getpid());
	int local = ends[reader ? 0 : 1];
	close(ends[reader ? 1 : 0]);
	if (*pid < 0 || fcntl(local, F_SETFL, O_NONBLOCK)) {
		close(local);
		return -1;
	}
	return local;
}

/* A data size of zero is vf-play's documented streaming WAV input. It applies
 * the projector's system level and resamples 44100 Hz to the native 48000 Hz. */
static const uint8_t wave[] = {
	'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 16,0,0,0,
	1,0, 2,0, 0x44,0xac,0,0, 0x10,0xb1,2,0, 4,0, 16,0, 'd','a','t','a', 0,0,0,0
};

static int headless;

static int session_pin(char pin[7])
{
	const char *source = getenv("LUXAIR_PIN_FD");
	if (!source) {
		unsigned random;
		if (getrandom(&random, sizeof(random), 0) != sizeof(random)) return -1;
		snprintf(pin, 7, "%06u", random % 1000000u);
		return 0;
	}
	if (strcmp(source, "3")) return -1;

	const int fd = 3;
	struct statfs fs;
	int flags = fcntl(fd, F_GETFL);
	char input[6]; /* one extra byte detects trailing data */
	size_t used = 0;
	int result = -1;
	if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY ||
	    fstatfs(fd, &fs) || fs.f_type != PIPEFS_MAGIC) goto out;
	while (used < sizeof(input)) {
		struct pollfd wait = { .fd = fd, .events = POLLIN };
		int ready = poll(&wait, 1, 2000);
		if (ready < 0 && errno == EINTR) continue;
		if (ready <= 0) goto out;
		ssize_t n = read(fd, input + used, sizeof(input) - used);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) goto out;
		if (!n) break;
		used += (size_t)n;
	}
	if (used != 5 || input[4] != '\n') goto out;
	for (int i = 0; i < 4; i++)
		if (input[i] < '0' || input[i] > '9') goto out;
	memcpy(pin, input, 4);
	pin[4] = '\0';
	result = unsetenv("LUXAIR_PIN_FD");
out:
	close(fd);
	return result;
}

static void write_state(const char *run, const char *pin, int playing)
{
	char tmp[512], dst[512];
	snprintf(tmp, sizeof(tmp), "%s/luxairplay.state.XXXXXX", run);
	snprintf(dst, sizeof(dst), "%s/luxairplay.state", run);
	int fd = mkstemp(tmp);
	if (fd < 0) return;
	FILE *f = fdopen(fd, "w");
	if (!f) { close(fd); unlink(tmp); return; }
	fprintf(f, "state=%s\npin=%s\nname=%s\n", playing ? "playing" : "waiting", pin, TITLE);
	if (fclose(f) || rename(tmp, dst)) unlink(tmp);
}

static void show(const char *run, const char *pin, int playing)
{
	write_state(run, pin, playing);
	if (headless) return;
	struct lxui_prompt screen = {
		.caps = LX("air.caps"), .title = TITLE,
		.who = LX(playing ? "air.who.playing" : "air.who.waiting"),
		.code = pin, .line1 = LX("air.line1"),
		.line2 = LX("air.line2")
	};
	lxui_prompt(&screen);
}

static int receiver(const struct paths *paths, const char *config, const char *pin)
{
	uint8_t block[8192];
	size_t len = 0, offset = 0;
	pid_t server = -1, player = -1;
	int source = -1, sink = -1, rc = 1;
	uint64_t last = ms();
	char *const service[] = {(char *)paths->server, "-c", (char *)config, "-o", "stdout", "--address=0.0.0.0", NULL};
	char *const playback[] = {(char *)paths->player, "-", NULL};

	source = spawn_pipe(service, 1, &server);
	if (source < 0) goto out;
	show(paths->run, pin, 0);
	while (!stop) {
		if (!headless && lxs_poll() < 0) { rc = 0; break; }
		if (!alive(&server) || (player > 0 && !alive(&player))) break;
		struct pollfd fds[2] = {{source, len ? 0 : POLLIN, 0}, {sink, len ? POLLOUT : 0, 0}};
		int res = poll(fds, 2, 100);
		if (res < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if ((fds[0].revents & POLLIN) && !len) {
			ssize_t got = read(source, block, sizeof(block));
			if (got < 0 && (errno == EAGAIN || errno == EINTR)) continue;
			if (got <= 0) break;
			len = (size_t)got;
			offset = 0;
			last = ms();
			if (sink < 0) {
				sink = spawn_pipe(playback, 0, &player);
				if (sink < 0 || write(sink, wave, sizeof(wave)) != sizeof(wave)) break;
				show(paths->run, pin, 1);
			}
		}
		if (sink >= 0 && len) {
			ssize_t sent = write(sink, block + offset, len);
			if (sent > 0) {
				offset += (size_t)sent;
				len -= (size_t)sent;
				last = ms();
			} else if (sent < 0 && errno != EAGAIN && errno != EINTR) break;
		}
		if ((fds[0].revents & (POLLHUP|POLLERR)) && !(fds[0].revents & POLLIN)) break;
		if (sink >= 0 && ms() - last >= 2500) {
			if (len) { fprintf(stderr, "luxairplay: playback pipe stalled\n"); break; }
			close(sink);
			sink = -1;
			finish(&player);
			show(paths->run, pin, 0);
		}
	}
	if (stop) rc = 0;
out:
	/* The menu can escalate a slow stop. Remove the session secret before
	 * waiting for a player drain or a DNS-SD goodbye. */
	char state[512];
	snprintf(state, sizeof(state), "%s/luxairplay.state", paths->run);
	unlink(state);
	unlink(config);
	if (source >= 0) close(source);
	if (sink >= 0) close(sink);
	finish(&server);
	finish(&player);
	return rc;
}

int main(int argc, char **argv)
{
	struct paths paths = {NULL, "/usr/local/bin/vf-play", "/run", 5000};
#ifdef LXRX_SIM
	if (argc == 5) {
		paths = (struct paths){argv[1], argv[2], argv[3], atoi(argv[4])};
	} else return 2;
#else
	(void)argc; (void)argv;
	char service_path[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe",service_path,sizeof(service_path)-1);
	if (n <= 0 || n >= (ssize_t)sizeof(service_path)-1) return 2;
	service_path[n] = 0;
	char *base = strrchr(service_path,'/');
	if (!base || sizeof(service_path)-(size_t)(base+1-service_path) < sizeof("shairport-sync")) return 2;
	memcpy(base+1,"shairport-sync",sizeof("shairport-sync"));
	paths.server = service_path;
#endif
	char lock_name[512], config[512], pin[7];
	if (session_pin(pin)) return 1;
	snprintf(lock_name,sizeof(lock_name),"%s/luxairplay.lock", paths.run);
	snprintf(config,sizeof(config),"%s/luxairplay.conf", paths.run);
	umask(077);
	int lock = open(lock_name, O_WRONLY|O_NOFOLLOW|O_CREAT|O_CLOEXEC, 0600);
	if (lock < 0 || flock(lock, LOCK_EX|LOCK_NB)) return 1;
	if (unlink(config) && errno != ENOENT) return 1;
	int fd = open(config, O_WRONLY|O_NOFOLLOW|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
	if (fd < 0) return 1;
	FILE *f = fdopen(fd,"w");
	if (!f) { close(fd); unlink(config); return 1; }
	fprintf(f, "general = { name=\"%s\"; password=\"%s\"; port=%d; interface=\"wlan0\"; };\n",
		TITLE, pin, paths.port);
	fputs("stdout = { output_rate=44100; output_format=\"S16_LE\"; output_channels=2; };\n", f);
	if (fclose(f)) { unlink(config); return 1; }
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, interrupted);
	signal(SIGINT, interrupted);
	signal(SIGHUP, interrupted);
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--headless"))
			headless = 1;
	if (getenv("LUXAIRPLAY_HEADLESS") && atoi(getenv("LUXAIRPLAY_HEADLESS")))
		headless = 1;
	int rc = 1;
	if (headless) {
		rc = receiver(&paths, config, pin);
	} else if (lxs_take() == 0) {
		lxs_fatal_handlers();
		lx_i18n_open("luxairplay");	/* the screen texts in the system language */
		rc = receiver(&paths, config, pin);
		lxs_release();
	} else fprintf(stderr,"luxairplay: %s\n", lxs_err);
	unlink(config);
	close(lock);
	return rc;
}
