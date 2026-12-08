/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * the lens frame that morphs between screens. */

/* ---------------------------------------------------------------- the frame */
static int lens_of(int s, struct lensdef *L) {
  *L = (struct lensdef){0, 0, 0, 0, 0, 0};
  switch (s) {
  case S_HOME:
    *L = (struct lensdef){A_CX, A_CY, A_R, 255, 255, 255};
    return 1;
  case S_CAST:
  case S_HDMI:
  case S_YOUTUBE:
    *L = (struct lensdef){A_CX, 344, A_R, 158, 0, 0};
    return 1;
  case S_APPS:
  case S_GAMES:
  case S_MEDIA:
  case S_SETTINGS:
  case S_FIRSTRUN:
  case S_TIMER:
  case S_SYSMON:
    *L = (struct lensdef){82, 74, 15, 255, 255, 0};
    return 1;
  case S_AMBIENT:
    *L = (struct lensdef){168, 548, 30, 255, 255, 204};
    return 1;
  case S_INTRO:
    if (intro_full) {
      *L = (struct lensdef){I_CX, I_CY, I_R, 255, 255, 255};
      return 1;
    }
    break;
  }
  return 0;
}

/* the flying lens: from the old screen's to the new one's, ease in and out over
 * the transition (12-bit) */
static void morph_lens(uint32_t t_us) {
  struct lensdef A, B;
  int p = (int)((uint64_t)t_us * 4096u / PAGE_TR_US), cx, cy, R;

  lens_of(tr.from, &A);
  lens_of(tr.to, &B);
  if (p > 4096)
    p = 4096;
  p = smooth4096(p);
  cx = between4096(A.cx * 16, B.cx * 16, p);
  cy = between4096(A.cy * 16, B.cy * 16, p);
  R = between4096(A.r * 16, B.r * 16, p);
  gfx_exempt(1);
  if (A.beam || B.beam)
    g_line2(0, cy, cx - R, cy, F(2), C_BEAM, between4096(A.beam, B.beam, p), 0);
  lens16(cx, cy, R, between4096(A.ring, B.ring, p),
         between4096(A.core, B.core, p));
  gfx_exempt(0);
}
