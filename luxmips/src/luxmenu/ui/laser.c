/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the laser dot. */

/* ---------------------------------------------------------------- the laser dot
 * The phone's air mouse in Laser mode (luxremote: "laser X Y", X and Y 0..10000
 * of the picture, and "laser off", through the control FIFO; main.c hands them
 * here before ui_ctl(), which also clears on_console, 60 times a second). It is
 * not the pointer: no hover, no focus, no click. A red core, a light rim and a
 * red glint; in over 80 ms, out over 200 ms on "laser off", and gone 600 ms
 * after the last line (luxremote gone, a Wi-Fi gap). It keeps the idle timer from
 * starting Ambient, but does not wake Ambient. "pointer center" (the phone's
 * Center in Pointer mode) puts the pointer in the middle. */
#define LZ_IN 80
#define LZ_OUT 200
#define LZ_LOST 600
#define C_LASER 0xFF2E24
static int lz_x, lz_y, lz_vis; /* 1/16 px */
static uint32_t lz_t, lz_in_t, lz_out_t;

static int laser_alpha(void) /* 0..256 */
{
  uint32_t t = now_ms();
  int a, b = 256;

  if (!lz_vis)
    return 0;
  a = clamp((int)(t - lz_in_t) * 256 / LZ_IN, 0, 256);
  if (lz_out_t)
    b = 256 - clamp((int)(t - lz_out_t) * 256 / LZ_OUT, 0, 256);
  return a < b ? a : b;
}

static void laser_draw(void) {
  int a = laser_alpha();

  if (a <= 0 || (screen == S_TESTPAT && panel_step >= 0))
    return;
  gfx_exempt(1); /* not part of a morph's cascade */
  g_mask(mask_get("glint"), (lz_x + 8) >> 4, (lz_y + 8) >> 4, C_LASER,
         a * 150 >> 8);
  g_ring(lz_x, lz_y, F(6), F(1), mix(C_BEAM, C_LASER, 40), a * 230 >> 8);
  g_disc(lz_x, lz_y, F(5), C_LASER, a * 255 >> 8);
  gfx_exempt(0);
}

int ui_laser_ctl(const char *cmd) {
  uint32_t t = now_ms();
  int x, y;
  char more;

  if (!strcmp(cmd, "pointer center")) {
    if (!suspended) {
      ptr_x = SW * 8;
      ptr_y = SH * 8;
      ui_pointer(0, 0); /* shows it there and hovers, as after a move */
    }
    return 1;
  }
  if (strncmp(cmd, "laser ", 6))
    return 0;
  if (suspended)
    return 1;
  if (!strcmp(cmd + 6, "off")) {
    if (lz_vis && !lz_out_t)
      lz_out_t = t;
    return 1;
  }
  if (sscanf(cmd + 6, "%d %d%c", &x, &y, &more) != 2)
    return 1;
  if (!lz_vis || lz_out_t) { /* (re)appearing: fade in from where it is */
    int a = laser_alpha();

    lz_vis = 1;
    lz_out_t = 0;
    lz_in_t = t - (uint32_t)(a * LZ_IN / 256);
  }
  lz_x = (int)((int64_t)clamp(x, 0, 10000) * SW * 16 / 10000);
  lz_y = (int)((int64_t)clamp(y, 0, 10000) * SH * 16 / 10000);
  lz_t = t;
  last_input = t; /* no Ambient while it is used */
  crisp_due = 1;
  return 1;
}
