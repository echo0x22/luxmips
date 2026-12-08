/* SPDX-License-Identifier: GPL-2.0-only */
/* make check-keyboard: the local shell is a pty separate from a mirrored session (cat stands in
 * for the shell, LUXTERM_PTY_TEST); the docked keys typing straight into it, hiding and showing them,
 * Enter and hang-up. The docked keyboard's screen is saved as a PNG; the Makefile requires the host and MIPS PNGs to be equal. */
#include "../lt.h"
#include "../localpty.h"
#include "../../luxmenu/keyboard.h"
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

void host_send_size(int id, int cols, int rows) { wall_sess_resized(id, cols, rows); }
void facts_refresh(struct facts *f) { memset(f, 0, sizeof(*f)); }
static void press(int key)
{
	wall_key(key, 1, now_ms());
	wall_key(key, 0, now_ms());
}
/* a key, then the tick that paints it */
static void step(int key)
{
	press(key);
	sim_clock_advance(20);
	wall_tick(now_ms());
}
int main(int argc, char **argv)
{
	assert(argc == 3 && !assets_load(argv[1]));
	disp_sim_open();
	wall_init();
	wall_show();
	int cols, rows;
	int mirror = wall_sess_new("fixture", "SSH", 80, 24, &cols, &rows);
	press(K_MENU);			/* the local shell with the keyboard docked */
	assert(local_fd() >= 0 && local_session() != mirror);
	/* A real PTY in canonical mode with echo off, as at a password prompt: only cat answers, a line
	 * at a time. */
	struct termios mode;
	assert(!tcgetattr(local_fd(), &mode));
	mode.c_lflag &= ~ECHO;
	assert(!tcsetattr(local_fd(), TCSANOW, &mode) && local_private());
	press(K_OK);			/* "1": each key goes straight into the shell */
	press(K_RIGHT);
	press(K_OK);			/* "2" */
	wall_tick(now_ms());
	sim_clock_advance(3000);	/* the header's light settles: host and MIPS frames compare */
	wall_tick(now_ms());
	wall_paint(1);
	assert(!disp_shot(argv[2]));
	struct pollfd p = { .fd = local_fd(), .events = POLLIN };
	assert(poll(&p, 1, 30) == 0);	/* no line yet: the shell's input waits for Enter */
	{	/* what the shell prints while the keys are docked is drawn at once, not when the
		 * focus next moves (2026-12-07: typing felt delayed) */
		long before = stat_cells;

		wall_sess_output(local_session(), (const uint8_t *)"12", 2);
		for (int i = 0; i < 4; i++) {
			sim_clock_advance(60);
			wall_tick(now_ms());
		}
		assert(stat_cells > before);
	}
	press(K_BACK);			/* the keys go away; what was typed stays in the line */
	assert(poll(&p, 1, 30) == 0);
	press(K_OK);			/* OK in the local shell: the keys again, focus on "1" */
	press(K_RIGHT);
	press(K_RIGHT);
	press(K_OK);			/* "3" */
	{	/* the docked keys are drawn only where they changed: after moves and layout switches
		 * the band must equal the whole keyboard drawn afresh */
		static const int keys[] = { K_UP, K_OK, K_LEFT, K_OK, K_LEFT, K_OK, K_UP, K_UP,
					    K_RIGHT, K_RIGHT, K_RIGHT, K_DOWN, K_UP, K_LEFT };
		static uint32_t band[(SH - KB_DOCK_Y) * SW];

		for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
			step(keys[i]);	/* Russian, symbols, then capitals: no byte reaches the shell */
		for (int y = KB_DOCK_Y; y < SH; y++)
			memcpy(band + (size_t)(y - KB_DOCK_Y) * SW, fbrow[y], SW * 4);
		kb_docked_free();
		wall_paint(1);
		for (int y = KB_DOCK_Y; y < SH; y++)
			assert(!memcmp(band + (size_t)(y - KB_DOCK_Y) * SW, fbrow[y], SW * 4));
	}
	press(K_PLAY);			/* Enter */
	assert(poll(&p, 1, 2000) == 1 && (p.revents & POLLIN));
	char data[32];
	ssize_t n = read(local_fd(), data, sizeof(data));
	assert(n == 5 && !memcmp(data, "123\r\n", 5));
	wall_sess_output(local_session(), (uint8_t *)data, n);
	wall_hide();
	assert(local_fd() < 0 && local_session() < 0);
	assert(waitpid(-1, NULL, 0) > 0);
	assert(wall_count() >= 1);
	puts("Separate local PTY, keys straight into the shell, keyboard hide and show, Enter and hangup passed");
}
