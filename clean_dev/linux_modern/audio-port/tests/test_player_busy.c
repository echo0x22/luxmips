/* SPDX-License-Identifier: GPL-2.0-only */
/* A second vf-play must not mute the stream already holding the only PCM. A live stream waits
 * for a PCM that a short sound still holds; a file does not. */
#define main vf_player_main
#include "../src/vf_play.c"
#undef main
#include <assert.h>
#include <sys/syscall.h>

enum { CONTROL = 701, PCM = 702 };
static int busy, own_pcm, controls, invalid_writes, pcm_opens;	/* busy: failing opens left, <0 = always */

int __wrap_open(const char *path, int flags, ...)
{
	(void)flags;
	if (!strcmp(path, "/dev/snd/controlC0"))
		return CONTROL;
	if (strcmp(path, "/dev/snd/pcmC0D0p"))
		return (int)syscall(SYS_open, path, flags);	/* the test's own input file */
	pcm_opens++;
	if (busy) {
		if (busy > 0)
			busy--;
		errno = EBUSY;
		return -1;
	}
	own_pcm = 1;
	return PCM;
}

int __wrap_ioctl(int fd, unsigned long cmd, ...)
{
	if (fd == CONTROL) {
		assert(cmd == SNDRV_CTL_IOCTL_ELEM_WRITE);
		controls++;
		invalid_writes += !own_pcm;
		return 0;
	}
	assert(fd == PCM && own_pcm);
	if (cmd == SNDRV_PCM_IOCTL_DROP)
		return 0;
	assert(cmd == SNDRV_PCM_IOCTL_HW_PARAMS);
	errno = EINVAL;
	return -1;
}

int __real_close(int fd);
int __wrap_close(int fd)
{
	if (fd == PCM)
		own_pcm = 0;
	else if (fd != CONTROL)
		return __real_close(fd);
	return 0;
}

static void stream_input(void)
{
	char raw[24] = {0};
	int p[2];

	assert(pipe(p) == 0 && write(p[1], raw, sizeof(raw)) == sizeof(raw));
	assert(dup2(p[0], STDIN_FILENO) == STDIN_FILENO);
	close(p[0]);
	close(p[1]);
}

int main(void)
{
	char *args[] = { "vf-play", "-n", "-", NULL };
	char path[] = "/tmp/vf-play-busy-XXXXXX";
	char *file_args[] = { "vf-play", "-n", path, NULL };
	char raw[24] = {0};
	int fd;

	stream_input();
	busy = -1;
	assert(vf_player_main(3, args) == 1);
	assert(controls == 0 && pcm_opens > 1);
	busy = 0;
	optind = 0;
	stream_input();
	assert(vf_player_main(3, args) == 1);
	assert(controls > 0 && invalid_writes == 0 && !own_pcm);
	puts("PASS a rejected player leaves the active stream alone; cleanup holds the PCM");

	/* a menu click holds the PCM for about half a second: the stream that starts then gets it */
	busy = 12;
	controls = pcm_opens = 0;
	optind = 0;
	stream_input();
	assert(vf_player_main(3, args) == 1);	/* (this fake PCM refuses HW_PARAMS) */
	assert(pcm_opens == 13 && controls > 0 && invalid_writes == 0 && !own_pcm);
	puts("PASS a live stream waits for a PCM that a short sound still holds");

	/* a file (a click) is dropped at once instead */
	fd = mkstemp(path);
	assert(fd >= 0 && write(fd, raw, sizeof(raw)) == sizeof(raw));
	close(fd);
	busy = -1;
	controls = pcm_opens = 0;
	optind = 0;
	assert(vf_player_main(3, file_args) == 1);
	assert(pcm_opens == 1 && controls == 0);
	unlink(path);
	puts("PASS a file does not wait for a busy PCM");
	return 0;
}
