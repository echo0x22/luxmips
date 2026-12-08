/* SPDX-License-Identifier: GPL-2.0-only */
/* Run the player's real main loop under QEMU, with an in-memory framebuffer, an evdev
 * FIFO and the null PCM sink. Link with --wrap=open64 --wrap=opendir. */
#define LUXPLAY_SOFTWARE
#define LUXPLAY_TEST_FB
#define main luxplay_main
#include "luxplay.c"
#undef main
#include <stdarg.h>

static char input_dir[] = "/tmp/luxplay-main-XXXXXX";
static int control_fd, dir_fd;
int __real_open64(const char *path, int flags, ...);
DIR *__real_opendir(const char *path);

int __wrap_open64(const char *path, int flags, ...)
{
	mode_t mode = 0;
	if (flags & O_CREAT) {
		va_list args;
		va_start(args, flags);
		mode = va_arg(args, int);
		va_end(args);
	}
	if (!strcmp(path, "/run/lxrx.lock"))
		return openat(dir_fd, "decoder.lock", flags, mode);
	if (!strcmp(path, "/dev/input/event0"))
		return openat(dir_fd, "event0", flags, mode);
	if (!strcmp(path, "/dev/tty1"))
		return __real_open64("/dev/null", flags);
	if (!strcmp(path, "/proc/asound/card0/vf320")) {
		errno = ENOENT;
		return -1;
	}
	return __real_open64(path, flags, mode);
}

DIR *__wrap_opendir(const char *path)
{
	return __real_opendir(!strcmp(path, "/dev/input") ? input_dir : path);
}

static int key(unsigned code)
{
	struct input_event e = { .type = EV_KEY, .code = code, .value = 1 };
	return write(control_fd, &e, sizeof(e)) == sizeof(e) ? 0 : -1;
}

static int exercise_controls(void)
{
	/* Let an actual framebuffer presentation happen before pause / seek / back. */
	int fd = openat(dir_fd, "stages", O_RDONLY);
	int ok = 0;
	for (int i = 0; i < 500; i++) {
		char b[1024];
		if (fd < 0)
			fd = openat(dir_fd, "stages", O_RDONLY);
		ssize_t n = fd < 0 ? 0 : pread(fd, b, sizeof(b) - 1, 0);
		if (n > 0) {
			b[n] = 0;
			if (strstr(b, "first frame presented")) { ok = 1; break; }
		}
		usleep(20000);
	}
	if (fd >= 0)
		close(fd);
	if (!ok || key(KEY_SPACE))
		return 1;
	usleep(150000);
	if (key(KEY_RIGHT) || key(KEY_SPACE))
		return 1;
	usleep(300000);
	return key(KEY_BACK) != 0;
}

int main(int argc, char **argv)
{
	char log[sizeof(input_dir) + 16];
	int status = 0;

	if (argc != 3 || (strcmp(argv[1], "eof") && strcmp(argv[1], "controls") && strcmp(argv[1], "lag")))
		return fprintf(stderr, "usage: test_player_main eof|controls|lag FILE.mp4\n"), 1;
	if (!mkdtemp(input_dir))
		return 1;
	dir_fd = open(input_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir_fd < 0 || mkfifoat(dir_fd, "event0", 0600) ||
	    (control_fd = openat(dir_fd, "event0", O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0)
		return 1;
	snprintf(log, sizeof(log), "%s/stages", input_dir);
	setenv("LUXPLAY_LOG", log, 1);
	setenv("LUXPLAY_NULL_AUDIO", "1", 1);
	int controls = !strcmp(argv[1], "controls");
	int lag = !strcmp(argv[1], "lag");
	if (lag)
		test_decode_delay_us = 100000;
	pid_t helper = controls ? fork() : 0;
	if (controls && !helper)
		_exit(exercise_controls());
	if (helper < 0)
		return 1;
	int64_t start = now_ms();
	char *args[] = { "luxplay-soft", argv[2], NULL };
	int result = luxplay_main(2, args);
	int64_t duration = now_ms() - start;
	if (helper && (waitpid(helper, &status, 0) < 0 || status || !quit || duration > 15000))
		result = 1;
	if (result || !video_fb || (mp.a.n && null_frames == 0) || au_s.running)
		result = 1;
	if (lag && (!test_skips || paint_count < (unsigned)(vpts_ms(mp.v.n - 1) / 1000) ||
		    duration > vpts_ms(mp.v.n - 1) + 4500))
		result = 1;
	if (!controls && (duration < vpts_ms(mp.v.n - 1) - 200 || quit))
		result = 1;
	fprintf(stderr, "main (%s): %lld ms, last PCM session %lld frames, exit %d\n",
		argv[1], (long long)duration, (long long)null_frames, result);
	unlinkat(dir_fd, "event0", 0);
	unlinkat(dir_fd, "decoder.lock", 0);
	unlinkat(dir_fd, "stages", 0);
	close(control_fd); close(dir_fd);
	rmdir(input_dir);
	return result;
}
