/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the boot intro. */

/* ---------------------------------------------------------------- the boot intro
 * Default (`intro_full`): 60 Hz 2.7 s Prism OS boot animation from black (beam
 * grows from the left edge to the center lens 0-550 ms, lens ignites 450-900 ms,
 * 5-band rainbow spectrum wipes right 800-1700 ms, "lux mips" and "VF320" fade
 * in, then at 2700 ms the center lens flies and morphs into Home).
 * Fast dissolve (`!intro_full`, when `LUXMENU_FAST_INTRO`,
 * `LUXMENU_LOADER_FRAME` or `CASE` is set): 600 ms cross-fade directly into
 * Home. */
#define INTRO_MS 600
#define INTRO_FULL_MS 2700
#define I_CX 640
#define I_CY 262
#define I_R 74
int opt_intro;
static uint32_t intro_t0;
static int intro_cached, intro_full;

int ui_in_intro(void) {
  return screen == S_INTRO || (intro_full && tr.on && tr.from == S_INTRO);
}
int ui_in_transition(void) { return tr.on; }

static int ease_at(uint32_t t, int t0, int dur) {
  return smooth(clamp(((int)t - t0) * 256 / dur, 0, 256));
}

static int intro_alpha(void) {
  int elapsed = (int)(now_ms() - intro_t0);
  return smooth(clamp((elapsed - 64) * 256 / (INTRO_MS - 64), 0, 256));
}

static void scene_intro(void) {
  if (!intro_full) {
    gfx_fade(intro_alpha());
    scene_home(0);
    gfx_fade(256);
    return;
  }
  uint32_t t = intro_t0 ? now_ms() - intro_t0 : 0;
  int b = ease_at(t, 0, 550), ring = ease_at(t, 450, 450),
      xh = (I_CX - I_R) * b / 256;
  int h = hump(clamp(((int)t - 700) * 256 / 650, 0, 256), 90);

  if (xh > 0 && !tr.on) {
    g_line2(0, F(I_CY), xh * 16, F(I_CY), F(7), C_WHITE, 36, 0);
    g_line2(0, F(I_CY), xh * 16, F(I_CY), F(2), C_WHITE, 255, 0);
  }
  if (ring > 0)
    lens_main(I_CX, I_CY, I_R,
              ring >= 256 ? 255 : ring * 255 / 256 / 24 * 24 + 15, 1);
  if (h > 0 && !tr.on)
    g_ring(F(I_CX), F(I_CY), F(I_R + 6), F(6), mix(C_BEAM, C_WHITE, 140),
           (h * 64 >> 8) / 4 * 4);
  g_sprite(sprite_get("introword"), I_CX, 452,
           ease_at(t, 1650, 600) >= 256
               ? 255
               : ease_at(t, 1650, 600) * 255 / 256 / 16 * 16);
  g_sprite(sprite_get("introsub"), I_CX, 606,
           ease_at(t, 2100, 450) >= 256
               ? 255
               : ease_at(t, 2100, 450) * 255 / 256 / 16 * 16);
}
