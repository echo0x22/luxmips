/* Run the production renderer on the simulator's tiled plane and alpha framebuffer. */
#define main sim_main
#include "../main.c"
#undef main
#include <assert.h>

static int overlay_pixels(void)
{
	const uint32_t *fb = sim_fb();
	int i, count = 0;

	for (i = 0; i < SW * SH; i++)
		count += (fb[i] >> 24) != 0;
	return count;
}

int main(int argc, char **argv)
{
	size_t ysize = PW * PH, csize = ysize / 4, size = ysize + 2 * csize;
	uint8_t *loader = malloc(size), *shown = malloc(size);
	const uint8_t *hy, *hu, *hv;
	const char *which = getenv("CASE"), *path = getenv("LUXMENU_LOADER_FRAME");
	FILE *f;

	assert(loader && shown && which && path);
	/* Different luma/chroma rows and corners expose crop, flip and stride errors. */
	for (size_t i = 0; i < size; i++)
		loader[i] = (uint8_t)((i * 7 + i / PW + (i >> 11)) % 197 + 24);
	f = fopen(path, "wb");
	assert(f && fwrite(loader, 1, size, f) == size && fclose(f) == 0);
	if (!strcmp(which, "fallback"))
		unsetenv("LUXMENU_LOADER_FRAME");
	opt_drift = 0;
	assert(!sim_main(argc, argv));
	stats = NULL;
	assert(ui_in_intro() && !sim_plane_snapshot(shown) && overlay_pixels() == 0);
	assert(!still_planes(still_get("home3"), &hy, &hu, &hv));
	if (strcmp(which, "fallback"))
		assert(!memcmp(shown, loader, size));
	else
		assert(!memcmp(shown, hy, ysize) && !memcmp(shown + ysize, hu, csize) &&
		       !memcmp(shown + ysize + csize, hv, csize));
	if (!strcmp(which, "skip")) {
		sim_key(K_BACK, sim_time, 50);
		run_until(sim_time + 20);
	} else {
		run_until(sim_time + 300);
		assert(ui_in_intro() && overlay_pixels() > 0);
		assert(!sim_plane_snapshot(shown) && memcmp(shown, loader, size));
		if (strcmp(which, "fallback"))
			assert(memcmp(shown, hy, ysize));
		run_until(sim_time + 350);
	}
	assert(!ui_in_intro() && overlay_pixels() > 0);
	assert(!memcmp(soft_frame_y(), hy, ysize) && !memcmp(soft_frame_u(), hu, csize) &&
	       !memcmp(soft_frame_v(), hv, csize));
	free(shown);
	free(loader);
	return 0;
}
