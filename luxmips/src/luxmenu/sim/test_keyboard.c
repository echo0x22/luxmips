/* SPDX-License-Identifier: GPL-2.0-only */
/* keyboard.c with stub drawing: UTF-8 (two-byte Cyrillic) insertion and deletion, the byte
 * limit, the timed reveal of the last typed character of a password, kb_clear(). */
#include "../keyboard.c"
#include <assert.h>

static char revealed[8];
static int dots;

void g_rect(int x0, int y0, int x1, int y1, uint32_t c, int a) {}
void g_rrect(int x0, int y0, int x1, int y1, int rad, int w, uint32_t c, int a) {}
void g_disc(int x, int y, int r, uint32_t c, int a) { dots++; }
int g_hints(const char *const *items, int n, int x, int y) { return 0; }
const char *kb_text(const char *key) { return key ? key : ""; }	/* no catalog: the English words */
int t_width(int fn, const char *s, int flags) { return strlen(s); }
void t_fit(int fn, const char *s, int flags, int maxw, char *out, size_t cap)
{
	snprintf(out, cap, "%s", s);
}
int g_text(int fn, int x, int y, const char *s, uint32_t c, int a, int flags)
{
	if (fn == FN_R28B && y == 204) {
		assert(!*revealed && strlen(s) < sizeof(revealed));
		strcpy(revealed, s);
	}
	return t_width(fn, s, flags);
}

static void hit(struct keyboard *kb, int row, int col, uint32_t now)
{
	rect box = key_rect(kb, row, col);
	assert(kb_hover(kb, (box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2));
	kb_key(kb, K_OK, now);
}
static void check_field(const struct keyboard *kb, int expected_dots, const char *letter)
{
	dots = 0;
	revealed[0] = 0;
	kb_draw(kb, "Network", "Password", "Join", "", 0);
	assert(dots == expected_dots && !strcmp(revealed, letter));
}

int main(void)
{
	struct keyboard kb;
	kb_open(&kb, 5, 1, 1);
	hit(&kb, 1, 0, 100); /* U+0439, Cyrillic short i */
	hit(&kb, 0, 1, 101); /* 2 */
	hit(&kb, 4, PREV_CHAR, 102);
	check_field(&kb, 2, "");
	hit(&kb, 3, 9, UINT32_MAX - 200); /* U+0451 (Cyrillic yo) between U+0439 and 2 */
	assert(!strcmp(kb.value, "йё2") && kb.cursor == 4);
	check_field(&kb, 2, "ё");
	hit(&kb, 0, 0, 0);
	assert(!strcmp(kb.value, "йё2")); /* byte limit */
	assert(kb_reveal_wait(&kb, 1798) == 1);
	assert(kb_reveal_wait(&kb, 1799) == 0);
	check_field(&kb, 3, "");
	hit(&kb, 4, ERASE, 1800);
	assert(!strcmp(kb.value, "й2") && kb.cursor == 2);
	hit(&kb, 4, PREV_CHAR, 1801);
	hit(&kb, 4, NEXT_CHAR, 1802);
	assert(kb.cursor == 2);
	kb_clear(&kb);
	for (unsigned i = 0; i < sizeof(kb); i++) assert(!((unsigned char *)&kb)[i]);
	puts("UTF-8 insertion, deletion, byte limits, timed one-character reveal and clearing passed");
	return 0;
}
