/* SPDX-License-Identifier: GPL-2.0-only */
/* Run the file sender and the shared receiver with simulated scanout / DMA.
 * Inject the same key notifications the receiver emits for evdev on the projector. */
#define LUXPLAY_LXRX
#define main luxplay_rx_main
#include "luxplay.c"
#undef main

static void press(int key)
{
	const struct lxrx_event ev = { .type = LXRX_EV_KEY, .key = key };
	rx_event(NULL, &ev);
}

static void *controls(void *arg)
{
	(void)arg;
	for (int i = 0; i < 1000 && !atomic_load(&rx_shown); i++)
		usleep(5000);
	press(KEY_OK);
	usleep(300000);
	press(KEY_RIGHT);
	usleep(50000);
	press(KEY_OK);
	usleep(800000);
	/* the controls a pause or a seek showed are still up: BACK hides them, the second stops */
	press(KEY_BACK);
	if (atomic_load(&rx_stop)) {
		fprintf(stderr, "test_player_rx: BACK stopped the film while its controls were shown\n");
		exit(1);
	}
	usleep(50000);
	press(KEY_BACK);
	return NULL;
}

int main(int argc, char **argv)
{
	char log[] = "/tmp/luxplay-rx-XXXXXX";
	pthread_t helper;
	int fd = mkstemp(log);
	if (fd < 0 || argc != 2)
		return 1;
	close(fd);
	setenv("LUXPLAY_LOG", log, 1);
	if (pthread_create(&helper, NULL, controls, NULL))
		return 1;
	int result = luxplay_rx_main(argc, argv);
	pthread_join(helper, NULL);
	FILE *f = fopen(log, "r");
	char line[160];
	int opened = 0, paused = 0, resumed = 0;
	while (f && fgets(line, sizeof(line), f)) {
		opened += strstr(line, "opening receiver") != NULL;
		paused += strstr(line, "receiver paused") != NULL;
		resumed += strstr(line, "receiver resumed") != NULL;
	}
	if (f) fclose(f);
	unlink(log);
	return result || opened != 2 || paused != 1 || resumed != 1 || !atomic_load(&rx_stop);
}
