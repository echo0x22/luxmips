// SPDX-License-Identifier: GPL-2.0-only
/* Run in a fresh temporary directory. Exercise the actual audio open/decode/close against
 * a sparse file with the same offsets as physical memory and a simulated ring consumer. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int sim_open(const char *path, int flags, ...)
{
	mode_t mode = 0;
	if (flags & O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	return open(!strcmp(path, "/dev/mem") ? "memory" : path, flags, mode);
}
#define open sim_open
#define VFRT_LOCK_DIR "."
#include "../vfrt_audio_client.h"
#undef open

static struct vfrt dev;
static volatile int done;

static void *consume(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&done, __ATOMIC_RELAXED)) {
		dev.sh->heartbeat++;
		while (dev.ring->head != dev.ring->tail) {
			volatile struct vfrt_job *j = &dev.ring->job[dev.ring->tail % VFRT_JOBS];
			uint32_t out = 0;
			switch (j->fn) {
			case VFRT_OP_AUDIO_HELLO: out = VFRT_AUDIO_MAGIC; break;
			case VFRT_OP_AUDIO_OPEN: out = 123; break;
			case VFRT_OP_AUDIO_CLOSE: break;
			case VFRT_OP_AUDIO_DECODE:
				assert(j->a[0] == 123 && j->a[1] == 3);
				assert(!memcmp((const void *)(dev.app + (VFRT_AUDIO_IN - VFRT_APP_PHYS)), "one", 3));
				*(volatile uint32_t *)(dev.app + (VFRT_AUDIO_OUT - VFRT_APP_PHYS)) = 0xffeeddcc;
				out = 1;
				break;
			default: out = VFRT_AUDIO_ERR; break;
			}
			j->ret = out;
			__sync_synchronize();
			dev.ring->tail++;
		}
		usleep(100);
	}
	return NULL;
}

static int audio_open(struct vfrt_audio *a)
{
	static const uint8_t cfg[] = {0x11, 0x90};
	return vfa_open(a, VFRT_AUDIO_AAC, 48000, 2, cfg, sizeof(cfg));
}

int main(void)
{
	pthread_t worker;
	struct vfrt_audio a, b;
	int m = open("memory", O_CREAT | O_RDWR | O_TRUNC, 0600);
	assert(m >= 0 && !ftruncate(m, SYS_PHYS + 0x1000));
	close(m);
	assert(!vfrt_open(&dev));
	dev.sh->magic = VFRT_MAGIC;
	dev.sh->state = 1;
	dev.ring->nkernels = VFRT_CUBE_HELLO + 1;
	assert(!pthread_create(&worker, NULL, consume, NULL));
	assert(!audio_open(&a));
	assert(audio_open(&b) < 0);
	uint32_t pcm;
	assert(vfa_decode(&a, (uint8_t *)"one", 3, (int16_t *)&pcm, 1) == 1 && pcm == 0xffeeddcc);
	struct vfrt other;
	assert(!vfrt_open(&other));
	assert(vfrt_claim(&other) < 0);
	vfrt_close(&other);
	vfa_close(&a);
	assert(!vfrt_open(&other) && !vfrt_claim(&other));
	assert(audio_open(&a) < 0);
	vfrt_close(&other);
	/* A legacy producer in the middle of a command must keep its ticket. */
	int old = open("./vfrt.ring.lock", O_RDWR);
	assert(old >= 0 && !flock(old, LOCK_EX | LOCK_NB));
	assert(audio_open(&a) < 0);
	close(old);
	assert(!audio_open(&a));
	vfa_close(&a);
	__atomic_store_n(&done, 1, __ATOMIC_RELAXED);
	assert(!pthread_join(worker, NULL));
	/* An abandoned outstanding job prevents the next user from writing the shared buffer. */
	dev.ring->head++;
	assert(!vfrt_open(&other) && vfrt_claim(&other) < 0);
	vfrt_close(&other);
	dev.ring->tail = dev.ring->head;
	pid_t pid = fork();
	assert(pid >= 0);
	if (!pid) {
		struct vfrt child;
		_exit(vfrt_open(&child) || vfrt_claim(&child));
	}
	int status;
	assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
	assert(!vfrt_open(&other) && !vfrt_claim(&other)); /* child exited without closing */
	vfrt_close(&other);
	vfrt_close(&dev);
	puts("PASS decoder exclusivity, real packet/PCM buffers, renderer conflict, legacy producer, abandoned jobs, owner exit");
	return 0;
}
