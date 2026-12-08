// SPDX-License-Identifier: GPL-2.0-only
/* Fake the device memory file and firmware ring worker. Exercise the actual Linux client. */
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/file.h>
#include <string.h>
#include <unistd.h>

static int sim_open(const char *p, int flags, ...)
{
	int mode = 0;
	if (flags & O_CREAT) {
		va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap);
	}
	return open(strcmp(p, "/dev/mem") ? p : "memory", flags, mode);
}
#define open sim_open
#define VFRT_LOCK_DIR "."
#include "../vfrt_hdmi_client.h"
#undef open

static struct vfrt dev;
static unsigned quit, delay_us, reject;

static void *worker(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&quit, __ATOMIC_ACQUIRE)) {
		dev.sh->heartbeat++;
		if (dev.ring->head != dev.ring->tail) {
			volatile struct vfrt_job *j = &dev.ring->job[dev.ring->tail % VFRT_JOBS];
			usleep(__atomic_load_n(&delay_us, __ATOMIC_ACQUIRE));
			if (__atomic_load_n(&reject, __ATOMIC_ACQUIRE)) j->ret = UINT32_MAX;
			else if (j->fn == VFRT_HDMI_HELLO) j->ret = VFRT_HDMI_ABI;
			else {
				assert(j->fn == VFRT_HDMI_FLIP);
				assert(j->a[0] == VFRT_HDMI_SRC0 && j->a[1] == VFRT_HDMI_DST0);
				j->ret = VFRT_HDMI_FRAME;
			}
			__sync_synchronize();
			dev.ring->tail++;
		}
		usleep(100);
	}
	return NULL;
}

static int frame(struct vfhdmi *h) { return vfhdmi_flip(h, VFRT_HDMI_SRC0, VFRT_HDMI_DST0, 1280, 720); }

int main(void)
{
	int fd = open("memory", O_CREAT | O_EXCL | O_RDWR, 0600);
	assert(fd >= 0 && !ftruncate(fd, 0x20000000));
	close(fd);
	assert(!vfrt_open(&dev));
	dev.sh->state = 1;
	dev.sh->magic = VFRT_MAGIC;
	dev.sh->version = VFRT_VERSION;
	dev.ring->nkernels = VFRT_CUBE_HELLO + 1;
	pthread_t t;
	assert(!pthread_create(&t, NULL, worker, NULL));
	struct vfhdmi h, other;
	assert(vfhdmi_open(&h) == -1 && !dev.ring->head); /* older resident */
	dev.ring->nkernels = VFRT_HDMI_FLIP + 1;
	__atomic_store_n(&reject, 1, __ATOMIC_RELEASE);
	assert(vfhdmi_open(&h) == -1); /* kernel range present but HELLO missing */
	__atomic_store_n(&reject, 0, __ATOMIC_RELEASE);
	assert(!vfhdmi_open(&h));
	assert(vfhdmi_open(&other) == -1);
	assert(!frame(&h));
	uint32_t head = dev.ring->head;
	assert(vfhdmi_flip(&h, VFRT_HDMI_DST0, VFRT_HDMI_SRC0,1280,720) == -1 && dev.ring->head == head);
	__atomic_store_n(&delay_us, 300000, __ATOMIC_RELEASE);
	assert(frame(&h) == -2 && !vfhdmi_idle(&h));
	head = dev.ring->head;
	assert(frame(&h) == -2 && dev.ring->head == head);
	assert(vfhdmi_open(&other) == -1);
	vfhdmi_close(&h); /* waits for the actual tail before releasing the carveout */
	assert(dev.ring->tail == head);
	__atomic_store_n(&delay_us, 0, __ATOMIC_RELEASE);
	assert(!vfhdmi_open(&h));
	__atomic_store_n(&reject, 1, __ATOMIC_RELEASE);
	assert(frame(&h) == -1 && vfhdmi_idle(&h));
	vfhdmi_close(&h);
	__atomic_store_n(&quit, 1, __ATOMIC_RELEASE);
	pthread_join(t, NULL);
	vfrt_close(&dev);
	puts("PASS older image, missing kernel, claim contention, invalid input, successful completion, held timeout, late completion and reopen");
}
