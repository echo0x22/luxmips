// SPDX-License-Identifier: GPL-2.0-only
/* Test the game kernels on 16x8 private colour/depth arrays. The hardware path only uses 2 KiB
 * of vfrt app scratch above the audio/menu areas. It never opens a framebuffer or sound device. */
#include "../libvfrt.h"
#include "../../../../luxmips/src/luxcube/lc_scpu_kern.c"

enum { BYTES = 2048, WIDTH = 16, HEIGHT = 8, SPLIT = 4 };
#define PHYS (VFRT_APP_PHYS + 0x100000u)
static struct vfrt client;
static uint8_t *area;
static int hardware;

static uint32_t run(unsigned op, const uint32_t args[6])
{
	if (!hardware)
		return lc_scpu_emu(op, args, area, PHYS);
	uint32_t t = vfrt_submit(&client, VFRT_CUBE_BASE + op, args);
	for (int i = 0; i < 200 && !vfrt_done(&client, t); i++)
		vfrt_msleep(1);
	return vfrt_done(&client, t) ? vfrt_wait(&client, t) : UINT32_MAX;
}

static int render(void)
{
	uint32_t begin[6] = {PHYS, PHYS + 512, WIDTH | HEIGHT << 16, SPLIT};
	uint32_t draw[6] = {PHYS + 1024, 1};
	struct lc_rec record = {.col = 0xdecafbad, .flags = LC_RF_CLEAR_COL | LC_RF_CLEAR_DEP};
	memset(area, 0xa5, BYTES);
	memcpy(area + 1024, &record, sizeof(record));
	if (run(LC_JOB_BEGIN, begin) || run(LC_JOB_DRAW, draw) != 1 || run(LC_JOB_END, NULL)) return 1;
	for (unsigned i = 0; i < WIDTH * HEIGHT; i++) {
		uint32_t colour = ((volatile uint32_t *)area)[i];
		uint32_t depth = ((volatile uint32_t *)(area + 512))[i];
		if (colour != (i < WIDTH * SPLIT ? 0xa5a5a5a5 : record.col) ||
		    depth != (i < WIDTH * SPLIT ? 0xa5a5a5a5 : 0)) return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static uint32_t local[BYTES/4], saved[BYTES/4];
	int rc;
	if (argc == 1) {
		area = (uint8_t *)local;
		rc = render();
	} else if (argc == 2 && !strcmp(argv[1], "--hardware")) {
		hardware = 1;
		if (vfrt_open(&client) || !vfrt_ready(&client) ||
		    client.ring->nkernels <= VFRT_CUBE_HELLO || vfrt_claim(&client) ||
		    vfrt_flock(client.ringfd, LOCK_EX | LOCK_NB)) {
			fputs("second CPU busy or missing resident renderer\n", stderr);
			return 2;
		}
		uint32_t hello = run(VFRT_CUBE_HELLO - VFRT_CUBE_BASE, NULL);
		if (hello != VFRT_CUBE_ABI) return 3;
		area = (uint8_t *)client.app + (PHYS - VFRT_APP_PHYS);
		memcpy(saved, area, BYTES);
		rc = render();
		if (client.ring->head != client.ring->tail) {
			fputs("job still pending; scratch retained\n", stderr);
			return 4;
		}
		memcpy(area, saved, BYTES);
		if (memcmp(area, saved, BYTES)) rc = 1;
		vfrt_close(&client);
	} else return 2;
	printf("%s: %s, 64 colour + 64 depth pixels, upper rows preserved\n",
		hardware ? "resident SCPU" : "emulated kernels", rc ? "FAIL" : "PASS");
	return rc;
}
