/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: key code tables. Luanti stores keyboard bindings as SDL scancodes
 * ("SYSTEM_SCANCODE_26" = W), which are USB HID usage IDs; our events carry the same numbers. */
#include "la_irr.h"

static const struct { u8 sc; EKEY_CODE key; } sc_table[] = {
	{ 4, KEY_KEY_A }, { 5, KEY_KEY_B }, { 6, KEY_KEY_C }, { 7, KEY_KEY_D }, { 8, KEY_KEY_E },
	{ 9, KEY_KEY_F }, { 10, KEY_KEY_G }, { 11, KEY_KEY_H }, { 12, KEY_KEY_I }, { 13, KEY_KEY_J },
	{ 14, KEY_KEY_K }, { 15, KEY_KEY_L }, { 16, KEY_KEY_M }, { 17, KEY_KEY_N }, { 18, KEY_KEY_O },
	{ 19, KEY_KEY_P }, { 20, KEY_KEY_Q }, { 21, KEY_KEY_R }, { 22, KEY_KEY_S }, { 23, KEY_KEY_T },
	{ 24, KEY_KEY_U }, { 25, KEY_KEY_V }, { 26, KEY_KEY_W }, { 27, KEY_KEY_X }, { 28, KEY_KEY_Y },
	{ 29, KEY_KEY_Z }, { 30, KEY_KEY_1 }, { 31, KEY_KEY_2 }, { 32, KEY_KEY_3 }, { 33, KEY_KEY_4 },
	{ 34, KEY_KEY_5 }, { 35, KEY_KEY_6 }, { 36, KEY_KEY_7 }, { 37, KEY_KEY_8 }, { 38, KEY_KEY_9 },
	{ 39, KEY_KEY_0 }, { 40, KEY_RETURN }, { 41, KEY_ESCAPE }, { 42, KEY_BACK }, { 43, KEY_TAB },
	{ 44, KEY_SPACE }, { 45, KEY_MINUS }, { 46, KEY_PLUS }, { 47, KEY_OEM_4 }, { 48, KEY_OEM_6 },
	{ 49, KEY_OEM_5 }, { 51, KEY_OEM_1 }, { 52, KEY_OEM_7 }, { 53, KEY_OEM_3 }, { 54, KEY_COMMA },
	{ 55, KEY_PERIOD }, { 56, KEY_OEM_2 }, { 57, KEY_CAPITAL }, { 58, KEY_F1 }, { 59, KEY_F2 },
	{ 60, KEY_F3 }, { 61, KEY_F4 }, { 62, KEY_F5 }, { 63, KEY_F6 }, { 64, KEY_F7 }, { 65, KEY_F8 },
	{ 66, KEY_F9 }, { 67, KEY_F10 }, { 68, KEY_F11 }, { 69, KEY_F12 }, { 70, KEY_SNAPSHOT },
	{ 72, KEY_PAUSE }, { 73, KEY_INSERT }, { 74, KEY_HOME }, { 75, KEY_PRIOR }, { 76, KEY_DELETE },
	{ 77, KEY_END }, { 78, KEY_NEXT }, { 79, KEY_RIGHT }, { 80, KEY_LEFT }, { 81, KEY_DOWN },
	{ 82, KEY_UP }, { 224, KEY_LCONTROL }, { 225, KEY_LSHIFT }, { 226, KEY_LMENU },
	{ 228, KEY_RCONTROL }, { 229, KEY_RSHIFT }, { 230, KEY_RMENU },
};

u32 la_scancode_from_key(const Keycode &key)
{
	if (auto pv = std::get_if<EKEY_CODE>(&key)) {
		for (auto &e : sc_table)
			if (e.key == *pv)
				return e.sc;
		return 0;
	}
	if (auto ch = std::get_if<wchar_t>(&key)) {
		wchar_t c = *ch;
		if (c >= L'a' && c <= L'z')
			return 4 + (u32)(c - L'a');
		if (c >= L'A' && c <= L'Z')
			return 4 + (u32)(c - L'A');
		if (c >= L'1' && c <= L'9')
			return 30 + (u32)(c - L'1');
		switch (c) {
		case L'0': return 39;
		case L' ': return 44;
		case L'-': return 45;
		case L'=': case L'+': return 46;
		case L'[': return 47;
		case L']': return 48;
		case L'\\': return 49;
		case L';': return 51;
		case L'\'': return 52;
		case L'`': return 53;
		case L',': return 54;
		case L'.': return 55;
		case L'/': return 56;
		}
	}
	return 0;
}

Keycode la_key_from_scancode(u32 scancode)
{
	for (auto &e : sc_table)
		if (e.sc == scancode)
			return Keycode(e.key, L'\0');
	return Keycode(KEY_UNKNOWN, (wchar_t)0xFFFF);
}
