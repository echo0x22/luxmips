/* SPDX-License-Identifier: GPL-2.0-only */
/* luxtempo.h on the laptop: length and pitch of a 440 Hz tone at 50..200 %, no clicks.
 *   cc -O2 -Wall -o test_luxtempo test_luxtempo.c -lm && ./test_luxtempo */
#include <math.h>
#include <stdio.h>
#include "luxtempo.h"

int main(void)
{
	static const int speeds[] = {50, 75, 125, 150, 200};
	const int len = 48000 * 4;
	static int16_t in[48000 * 4 * 2], out[48000 * 10 * 2], step[LUXTEMPO_OUT * 2];
	int fail = 0;

	for (int i = 0; i < len; i++)
		in[2 * i] = in[2 * i + 1] = (int16_t)(8000 * sin(2 * M_PI * 440 * i / 48000.0));
	for (unsigned s = 0; s < sizeof(speeds) / sizeof(speeds[0]); s++) {
		struct luxtempo t;
		int n = 0, m, crossings = 0, jump = 0;

		luxtempo_init(&t);
		t.speed = speeds[s];
		for (int off = 0; off < len; off += 1000) {	/* fed in decoder-sized pieces */
			luxtempo_feed(&t, in + off * 2, off + 1000 <= len ? 1000 : len - off);
			while ((m = luxtempo_take(&t, step)) > 0 && n + m <= 48000 * 10) {
				memcpy(out + n * 2, step, (size_t)m * 4);
				n += m;
			}
		}
		for (int i = 1; i < n; i++) {
			if ((out[2 * i - 2] < 0) != (out[2 * i] < 0))
				crossings++;
			if (abs(out[2 * i] - out[2 * i - 2]) > 1200)	/* a 440 Hz sine moves at most ~460 */
				jump++;
		}
		double want = (double)len * 100 / speeds[s], hz = crossings / 2.0 / (n / 48000.0);
		int ok = fabs(n - want) < 0.03 * want + 4000 && fabs(hz - 440) < 6 && jump == 0;

		printf("%s speed %3d%%: %6d frames (want ~%.0f), %.1f Hz, %d jumps\n", ok ? "PASS" : "FAIL",
		       speeds[s], n, want, hz, jump);
		fail |= !ok;
		luxtempo_free(&t);
	}
	return fail;
}
