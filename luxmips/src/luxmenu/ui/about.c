/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * About and its easter egg. */

/* ---------------------------------------------------------------- About's
 * swarm: OK five times in a row on Settings > About (after Swarm Rebuild by
 * Dhvanil Patel; our own drawing):
 *   Act I  (0..1800 ms)   : Smooth 32-step page dissolve while 7 hardware
 *                           specialist cursors emerge from the lens onto a
 *                           wide 5:4 CAD orbit ring with zero badge collisions.
 *   Act II (1800..7350 ms): Coordinated 7-zone Figma/CAD blueprint rebuild:
 *     - 74Kc  (Red)   : Drags 88x88 lens CAD wireframe + circle & center cross,
 *                       then steps down the left table edge drawing row rules.
 *     - H.264 (Amber) : Drags 246x58 wordmark frame, types "lux mips", scales
 *                       weight into wordmark64, then holds x=900 column guide.
 *     - DSP   (Green) : Vector pen inks the 5 spectrum bars with anchor nodes
 *                       and live hex badge, then locks right-edge row ticks.
 *     - IR    (Blue)  : Stages upper-right, types the release/build line with
 *                       live tracking I-beam, then scans primary row values.
 *     - Wi-Fi (Violet): Pulls in the x=504 left smart guide and slides down as
 *                       the 7 row labels snap into alignment.
 *     - 24KE  (Gold)  : Drags the 720x308 table blueprint frame on the lower
 *                       canvas, then duplicates rows 1..6 with "44" spacing.
 *     - USB   (Cyan)  : Orbits upper-right, drags the blue Figma group marquee
 *                       around the finished header, then verifies column-2.
 *   Act III (7350..9600 ms): Cursors assemble into a wide, legible V-echelon
 *                            ribbon that sweeps across the canvas and exits
 *                            upper-right. Pure integer function of e (no FPU).
 */
#define EGG_MS 10000
#define EGG_N 7
static uint32_t egg_t0, egg_last;
static int egg_n;
static const char *const egg_name[EGG_N] = {"74Kc",  "H.264", "DSP", "IR",
                                            "Wi-Fi", "24KE",  "USB"};
enum { T_ARROW, T_CROSS, T_IBEAM, T_PEN };
#define C_GUIDE 0xF2504Bu /* smart-guide & spacing red */
#define C_SELECT 0x4C9BFFu

static const int16_t sinq[65] = {
    0,    101,  201,  301,  401,  501,  601,  700,  799,  897,  995,
    1092, 1189, 1285, 1380, 1474, 1567, 1660, 1751, 1842, 1931, 2019,
    2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824, 2896,
    2967, 3035, 3102, 3166, 3229, 3290, 3349, 3406, 3461, 3513, 3564,
    3612, 3659, 3703, 3745, 3784, 3822, 3857, 3889, 3920, 3948, 3973,
    3996, 4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095, 4096};

static int isin(int a) /* a: 1/256 turn; result x4096 */
{
  a &= 255;
  return a < 64    ? sinq[a]
         : a < 128 ? sinq[128 - a]
         : a < 192 ? -sinq[a - 128]
                   : -sinq[256 - a];
}
static int icos(int a) { return isin(a + 64); }

static uint32_t egg_col(int i) {
  return i < 5 ? SPEC[i] : mix(SPEC[i == 5 ? 1 : 3], C_WHITE, 110);
}

/* 0..256 from t0 over dur ms of the swarm's time e, eased */
static int ek(uint32_t e, int t0, int dur) {
  return smooth(clamp(((int)e - t0) * 256 / dur, 0, 256));
}
static int lerp(int a, int b, int k) { return a + (b - a) * k / 256; }

struct wp {
  int t, x, y, tool;
};
#define AB_LX (R_X + 46)
#define AB_LY 206
#define AB_WX (AB_LX + 70)

/* Non-overlapping 7-specialist choreography waypoints */
static const struct wp egg_path[EGG_N][8] = {
    /* 0: 74Kc (Red) — Lens CAD box (1800..3100), then left row-rule builder */
    {{2150, AB_LX - 44, AB_LY - 44, T_CROSS},
     {2950, AB_LX + 44, AB_LY + 44, T_CROSS},
     {3400, AB_LX - 36, AB_LY + 64, T_ARROW},
     {4650, R_X + 18, 328, T_ARROW},
     {6350, R_X + 18, 592, T_ARROW},
     {7300, 610, 520, T_ARROW}},
    /* 1: H.264 (Amber) — Wordmark frame & type (2200..4300), then x=900 col-2
       guide */
    {{2200, AB_WX, AB_LY - 30, T_CROSS},
     {2800, AB_WX + 246, AB_LY + 28, T_CROSS},
     {2920, AB_WX + 12, AB_LY + 6, T_IBEAM},
     {3920, AB_WX + 212, AB_LY + 6, T_IBEAM},
     {4550, 900, 412, T_ARROW},
     {6450, 900, 566, T_ARROW},
     {7300, 790, 460, T_ARROW}},
    /* 2: DSP (Green) — Spectrum vector pen (2550..4100), then right-margin
       ticks */
    {{2550, AB_WX + 4, AB_LY + 80, T_PEN},
     {3950, AB_WX + 128, AB_LY + 80, T_PEN},
     {4450, R_END - 24, 328, T_ARROW},
     {6550, R_END - 24, 592, T_ARROW},
     {7300, 1080, 490, T_ARROW}},
    /* 3: IR (Blue) — Upper-right staging, release typing (3750..5150), value
       scan */
    {{2300, 960, 184, T_ARROW},
     {3400, 880, 232, T_ARROW},
     {3750, AB_WX + 6, AB_LY + 55, T_IBEAM},
     {5150, AB_WX + 324, AB_LY + 55, T_IBEAM},
     {5450, 780, 372, T_ARROW},
     {6850, 780, 592, T_ARROW},
     {7300, 880, 420, T_ARROW}},
    /* 4: Wi-Fi (Violet) — Left gutter orbit, pulls x=504 guide & slides down
       labels */
    {{2350, 426, 330, T_ARROW},
     {4250, 434, 310, T_ARROW},
     {4700, R_X + 8, 328, T_ARROW},
     {6300, R_X + 8, 592, T_ARROW},
     {7300, 520, 560, T_ARROW}},
    /* 5: 24KE (Gold) — Table blueprint frame (2400..4200), then row duplicator
     */
    {{2400, R_X, 310, T_CROSS},
     {3700, R_END - 12, 608, T_CROSS},
     {4300, 680, 328, T_ARROW},
     {4850, 680, 328, T_ARROW},
     {6400, 680, 592, T_ARROW},
     {7300, 700, 490, T_ARROW}},
    /* 6: USB (Cyan) — Upper-right staging, header group marquee (4150..4950),
       col-2 values */
    {{2300, 1110, 200, T_ARROW},
     {3800, 1050, 168, T_ARROW},
     {4150, AB_LX - 50, AB_LY - 48, T_CROSS},
     {4850, AB_WX + 256, AB_LY + 90, T_CROSS},
     {5300, 1030, 460, T_ARROW},
     {6650, 1030, 556, T_ARROW},
     {7300, 980, 455, T_ARROW}},
};

static void egg_orbit_xy(int i, int e, int *ox, int *oy) {
  int k = ek(e, 120, 1350);
  int rx = 34 + 132 * k / 256;
  int ry = 26 + 96 * k / 256;
  int a = i * 256 / EGG_N + e * 256 / 1950;
  int cx = lerp(AB_LX, AB_LX + 150, k);
  int cy = lerp(AB_LY, AB_LY + 74, k);

  *ox = cx + rx * icos(a) / 4096;
  *oy = cy + ry * isin(a) / 4096;
}

static void egg_pos(int i, uint32_t e, int *x, int *y, int *tool) {
  const struct wp *w = egg_path[i];
  int n = 0, ox, oy, k, fx, fy;

  while (n < 8 && w[n].t)
    n++;
  egg_orbit_xy(i, (int)e, &ox, &oy);
  *tool = T_ARROW;
  if ((int)e < 1750) {
    *x = ox;
    *y = oy;
    return;
  }
  /* Fan out smoothly from the wide orbit ellipse to each specialist's first
   * station */
  if ((int)e < w[0].t) {
    int s = 1750 + i * 35;

    egg_orbit_xy(i, s, &ox, &oy);
    k = ek(e, s, w[0].t - s);
    *x = lerp(ox, w[0].x, k);
    *y = lerp(oy, w[0].y, k);
    if (k > 200)
      *tool = w[0].tool;
  } else {
    int j = 0;

    while (j + 1 < n && (int)e >= w[j + 1].t)
      j++;
    if (j + 1 < n) {
      int dt = w[j + 1].t - w[j].t;
      int arc = (dt > 500 && w[j].tool == T_ARROW && w[j + 1].tool == T_ARROW)
                    ? ((i & 1) ? 14 : -14)
                    : 0;
      k = ek(e, w[j].t, dt);
      *x = lerp(w[j].x, w[j + 1].x, k);
      *y = lerp(w[j].y, w[j + 1].y, k) + arc * isin(k / 2) / 4096;
      *tool = w[j + 1].tool == w[j].tool
                  ? w[j].tool
                  : (k < 192 ? w[j].tool : w[j + 1].tool);
    } else {
      *x = w[j].x;
      *y = w[j].y;
      *tool = w[j].tool;
    }
  }
  /* Act III: Wide V-echelon formation sweep & graceful upper-right fly-out
   * (76 px horizontal spacing so no two cursor tags ever touch or overlap) */
  if ((int)e >= 7350) {
    static const int ord[EGG_N] = {4, 0, 5, 1, 3, 6, 2};
    int slot = ord[i], d = slot - 3;
    int ad = d < 0 ? -d : d;
    int c = ek(e, 8150, 1450);
    int lead_x = lerp(810, 1480, c * c / 256);
    int lead_y = lerp(420, -130, c * c / 256);
    int wave = 12 * isin((int)e * 256 / 1100 + slot * 28) / 4096;

    fx = lead_x + d * 74 - ad * 12;
    fy = lead_y + ad * 32 + d * 10 + wave;
    k = ek(e, 7350 + slot * 35, 650);
    *x = lerp(*x, fx, k);
    *y = lerp(*y, fy, k);
    *tool = T_ARROW;
  }
}

static void egg_cursor(int i, int x, int y, int tool, int a) {
  uint32_t c = egg_col(i), dark = 0x0B0C0E;
  int tw = t_width(FN_CAPS, egg_name[i], 0);

  if (tool == T_CROSS) {
    g_line2((x - 9) * 16, y * 16, (x + 9) * 16, y * 16, F(3.6), dark,
            a * 200 >> 8, 0);
    g_line2(x * 16, (y - 9) * 16, x * 16, (y + 9) * 16, F(3.6), dark,
            a * 200 >> 8, 0);
    g_line2((x - 8) * 16, y * 16, (x + 8) * 16, y * 16, F(1.6), c, a, 0);
    g_line2(x * 16, (y - 8) * 16, x * 16, (y + 8) * 16, F(1.6), c, a, 0);
  } else if (tool == T_IBEAM) {
    int p[6] = {(x - 4) * 16, (y - 11) * 16, x * 16,
                (y - 9) * 16, (x + 4) * 16,  (y - 11) * 16};
    int q[6] = {(x - 4) * 16, (y + 11) * 16, x * 16,
                (y + 9) * 16, (x + 4) * 16,  (y + 11) * 16};

    g_line2(x * 16, (y - 10) * 16, x * 16, (y + 10) * 16, F(3.6), dark,
            a * 200 >> 8, 0);
    g_line2(x * 16, (y - 10) * 16, x * 16, (y + 10) * 16, F(1.6), c, a, 0);
    g_line(p, 3, F(1.4), c, a, 0);
    g_line(q, 3, F(1.4), c, a, 0);
  } else if (tool == T_PEN) {
    int p[10] = {x * 16,        y * 16,       (x + 5) * 16, (y - 12) * 16,
                 (x + 11) * 16, (y - 6) * 16, x * 16,       y * 16,
                 (x + 8) * 16,  (y - 9) * 16};

    g_line(p, 5, F(3.4), dark, a * 200 >> 8, 1);
    g_line(p, 5, F(1.6), c, a, 1);
  } else {
    g_mask(mask_get("cursoredge"), x, y, dark, a * 230 >> 8);
    g_mask(mask_get("cursorfill"), x, y, c, a);
  }
  g_rrect(x + 12, y + 20, x + 12 + tw + 14, y + 42, 7, 0, c,
          a * 235 >> 8); /* the name tag */
  g_text(FN_CAPS, x + 19, y + 36, egg_name[i], 0x101114, a, 0);
}

static void egg_badge(int x, int y, const char *s, uint32_t bg, uint32_t fg,
                      int a) {
  int tw = t_width(FN_CAPS, s, 0);

  g_rrect(x, y, x + tw + 12, y + 22, 6, 0, bg, a * 235 >> 8);
  g_text(FN_CAPS, x + 6, y + 16, s, fg, a, 0);
}

static void egg_handles(int x0, int y0, int x1, int y1, uint32_t col, int a) {
  int hx[4] = {x0, x1, x0, x1}, hy[4] = {y0, y0, y1, y1}, i;

  for (i = 0; i < 4; i++) {
    g_rect(hx[i] - 3, hy[i] - 3, hx[i] + 3, hy[i] + 3, C_WHITE, a);
    g_rrect(hx[i] - 3, hy[i] - 3, hx[i] + 3, hy[i] + 3, 0, F(1.2), col, a);
  }
}

static int about_egg_on(void) { return egg_t0 && now_ms() - egg_t0 < EGG_MS; }

static void egg_stop(void) {
  egg_t0 = 0;
  sys_stop_sound(SOUND_EGG);
  crisp_due = 1;
}

/* Smooth 32-step dissolve of the initial page */
static int egg_old(uint32_t e) { return (256 - ek(e, 0, 520)) & ~7; }

static int egg_build(uint32_t e, int t0, int dur) {
  int old = egg_old(e), b = (int)e >= 9800 ? 256 : ek(e, t0, dur);

  return old > b ? old : b;
}

static void egg_ripple(int x, int y, uint32_t e, int t0, uint32_t col) {
  int dt = (int)e - t0;
  if (dt < 0 || dt >= 340)
    return;
  int k = smooth(dt * 256 / 340);
  int r = 4 + 26 * k / 256;
  int a = (256 - k) * 210 >> 8;
  if (a > 0)
    g_ring(x * 16, y * 16, r * 16, F(1.5), col, a);
}

static void egg_trail(int i, uint32_t e, int x, int y, int ca) {
  static const int lag[3] = {36, 72, 112};
  static const int tw[3] = {F(2.4), F(1.8), F(1.2)};
  static const int tr[3] = {F(2.2), F(1.7), F(1.2)};
  uint32_t col = egg_col(i);
  int px = x, py = y, k;

  if (ca <= 0 || e < 240)
    return;
  for (k = 0; k < 3; k++) {
    int tx, ty, tt;
    egg_pos(i, e - (uint32_t)lag[k], &tx, &ty, &tt);
    int dx = px - tx, dy = py - ty;
    int dist2 = dx * dx + dy * dy;
    int a = (ca * (135 - k * 40)) >> 8;
    if (dist2 >= 9 && dist2 < 90000 && a > 0 && tx > -40 && ty > -40 &&
        tx < SW + 20 && ty < SH + 20) {
      g_line2(px * 16, py * 16, tx * 16, ty * 16, tw[k], col, a, 0);
      g_disc(tx * 16, ty * 16, tr[k], col, a);
    }
    px = tx;
    py = ty;
  }
}

/* Blueprint CAD canvas rulers & live Swarm status HUD */
static void egg_hud(uint32_t e) {
  int hud_a = ek(e, 260, 320) * (256 - ek(e, 8650, 550)) >> 8;

  if (hud_a > 0) {
    int rx0 = R_X - 8, ry0 = 148, rx1 = R_END + 8, ry1 = 626;
    g_line2(rx0 * 16, ry0 * 16, rx1 * 16, ry0 * 16, F(1.0), C_LINE,
            hud_a * 110 >> 8, 0);
    g_line2(rx0 * 16, ry0 * 16, rx0 * 16, ry1 * 16, F(1.0), C_LINE,
            hud_a * 110 >> 8, 0);
    for (int tx = 500; tx <= 1200; tx += 50) {
      int major = (tx % 100) == 0;
      g_line2(tx * 16, (ry0 - (major ? 7 : 4)) * 16, tx * 16, ry0 * 16, F(1.0),
              major ? C_MUTE : C_LINE, hud_a * (major ? 140 : 90) >> 8, 0);
    }
    for (int ty = 160; ty <= 620; ty += 44) {
      g_line2((rx0 - 5) * 16, ty * 16, rx0 * 16, ty * 16, F(1.0), C_LINE,
              hud_a * 110 >> 8, 0);
    }
    /* Top-right compact Figma Swarm HUD pill + spectrum progress bar */
    const char *stage = (int)e < 1750   ? "SWARM \xc2\xb7 7 AGENTS"
                        : (int)e < 2950 ? "CAD \xc2\xb7 LENS & FRAME"
                        : (int)e < 4150 ? "OPTICS \xc2\xb7 PRISM IGNITION"
                        : (int)e < 6900 ? "GRID \xc2\xb7 7 \xc3\x97 44 SNAP"
                                        : "BUILD COMPLETE \xc2\xb7 60 HZ";
    int pct = clamp((int)e * 100 / 7400, 0, 100);
    int px0 = R_END - 224, py0 = 122, px1 = R_END, py1 = 144;
    g_rrect(px0, py0, px1, py1, 7, 0, 0x161412, hud_a * 210 >> 8);
    g_rrect(px0, py0, px1, py1, 7, F(1.0), (int)e >= 6900 ? C_OK : C_LINE,
            hud_a * 200 >> 8);
    g_disc((px0 + 11) * 16, (py0 + 11) * 16, F(3.2),
           (int)e >= 6900 ? C_OK : SPEC[((int)e / 320) % 5], hud_a);
    g_text(FN_CAPS, px0 + 21, py0 + 16, stage, C_INK, hud_a, 0);
    /* Miniature 5-band progress meter along bottom of HUD pill */
    int bw = (px1 - px0 - 16) * pct / 100;
    if (bw > 2)
      g_line2((px0 + 8) * 16, (py1 - 2) * 16, (px0 + 8 + bw) * 16,
              (py1 - 2) * 16, F(1.6),
              (int)e >= 6900 ? C_OK : SPEC[clamp(pct / 20, 0, 4)], hud_a, 0);
  }
}

/* Act I: Subtle CAD orbit ring & crosshairs expanding from the lens */
static void egg_orbit(uint32_t e) {
  if ((int)e >= 180 && (int)e < 1950) {
    int k = ek(e, 80, 1400);
    int r = 64 + 88 * k / 256;
    int cx = lerp(AB_LX + 64, AB_LX + 168, k),
        cy = lerp(AB_LY + 22, AB_LY + 80, k);
    int oa = ek(e, 180, 300) * (256 - ek(e, 1500, 450)) >> 8;

    if (oa > 0) {
      g_ring(cx * 16, cy * 16, r * 16, F(1.2), C_SELECT, oa * 95 >> 8);
      g_ring(cx * 16, cy * 16, (r * 3 / 5) * 16, F(1.0), C_LUX, oa * 55 >> 8);
      g_line2((cx - r - 18) * 16, cy * 16, (cx + r + 18) * 16, cy * 16, F(1.0),
              C_LINE, oa * 120 >> 8, 0);
      g_line2(cx * 16, (cy - r - 18) * 16, cx * 16, (cy + r + 18) * 16, F(1.0),
              C_LINE, oa * 120 >> 8, 0);
    }
  }
}

/* 74Kc: Lens 88x88 CAD bounding square + inner vector ring + W x H badge */
static void egg_lens_box(uint32_t e) {
  if ((int)e >= 2100 && (int)e < 3450) {
    int k = ek(e, 2100, 850), w = 88 * k / 256,
        a = 255 - (ek(e, 3100, 350) * 255 >> 8);
    char wh[24];

    if (w > 2) {
      int x0 = AB_LX - 44, y0 = AB_LY - 44, x1 = x0 + w, y1 = y0 + w;
      int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;

      g_rect(x0, y0, x1, y1, egg_col(0), a * 28 >> 8);
      g_rrect(x0, y0, x1, y1, 0, F(1.5), egg_col(0), a);
      if (w >= 24) {
        g_ring(cx * 16, cy * 16, (w / 2 - 3) * 16, F(1.4), egg_col(0),
               a * 200 >> 8);
        g_line2((cx - 10) * 16, cy * 16, (cx + 10) * 16, cy * 16, F(1.0),
                egg_col(0), a * 185 >> 8, 0);
        g_line2(cx * 16, (cy - 10) * 16, cx * 16, (cy + 10) * 16, F(1.0),
                egg_col(0), a * 185 >> 8, 0);
      }
      egg_handles(x0, y0, x1, y1, egg_col(0), a);
      snprintf(wh, sizeof(wh), "%d \xc3\x97 %d", w, w);
      egg_badge(x0, y1 + 8, wh, egg_col(0), 0x101114, a);
    }
  }
}

/* Optical Prism Ignition (2900..4450): white beam hits lens -> glint bloom ->
 * 5 spectral rays refract into the 5 spectrum bars as DSP inks them. */
static void egg_prism(uint32_t e) {
  if ((int)e >= 2900 && (int)e < 4450) {
    int bin = ek(e, 2900, 260);
    int bout = 256 - ek(e, 3850, 580);
    int ba = (bin * bout) >> 8;
    if (ba > 0) {
      int bx0 = R_X - 42, bx1 = AB_LX - 41;
      int bcur = lerp(bx0, bx1, bin);
      g_line2(bx0 * 16, AB_LY * 16, bcur * 16, AB_LY * 16, F(3.8), C_LUX,
              ba * 85 >> 8, 0);
      g_line2(bx0 * 16, AB_LY * 16, bcur * 16, AB_LY * 16, F(1.5), C_BEAM,
              ba * 230 >> 8, 0);
      /* Prism exit glint burst on the lens rim */
      int ga = ek(e, 3050, 200) * bout >> 8;
      if (ga > 0) {
        const struct mask *gm = mask_get("glint"), *gc = mask_get("glintcore");
        if (gm)
          g_mask(gm, AB_LX + 38, AB_LY + 6, C_LUX, ga * 160 >> 8);
        if (gc)
          g_mask(gc, AB_LX + 38, AB_LY + 6, C_BEAM, ga * 210 >> 8);
      }
      /* 5 refracted construction rays fanning from lens rim to each spectrum
       * bar */
      for (int j = 0; j < 5; j++) {
        int rt0 = 3050 + j * 140;
        int rk = ek(e, rt0, 280);
        if (rk <= 0)
          continue;
        int sx0 = AB_LX + 38, sy0 = AB_LY - 10 + j * 5;
        int sx1 = AB_WX + 14 + j * 26, sy1 = AB_LY + 80;
        int ex = lerp(sx0, sx1, rk), ey = lerp(sy0, sy1, rk);
        int ra = (rk * bout) >> 8;
        g_line2(sx0 * 16, sy0 * 16, ex * 16, ey * 16, F(2.8), SPEC[j],
                ra * 70 >> 8, 0);
        g_line2(sx0 * 16, sy0 * 16, ex * 16, ey * 16, F(1.1),
                mix(SPEC[j], C_BEAM, 120), ra * 170 >> 8, 0);
      }
    }
  }
}

/* H.264: Wordmark 246x58 text frame + live font-size pill */
static void egg_word_box(uint32_t e) {
  if ((int)e >= 2150 && (int)e < 4450) {
    int k = ek(e, 2150, 600), a = 255 - (ek(e, 4050, 400) * 255 >> 8);
    int w = 246 * k / 256 + 1, h = 58 * k / 256 + 1;
    int x0 = AB_WX, y0 = AB_LY - 30, x1 = x0 + w, y1 = y0 + h;

    g_rrect(x0, y0, x1, y1, 0, F(1.2), egg_col(1), a);
    if (w > 40) {
      char wh[24];
      if ((int)e >= 2880)
        snprintf(wh, sizeof(wh), "%s",
                 (int)e >= 4050   ? "64 PT \xc2\xb7 LUX"
                 : (int)e >= 3900 ? "52 PT"
                 : (int)e >= 3720 ? "36 PT"
                                  : "28 PT");
      else
        snprintf(wh, sizeof(wh), "%d \xc3\x97 %d", w, h);
      egg_badge(x1 - 76, y0 - 26, wh, egg_col(1), 0x101114, a);
    }
  }
}

/* 24KE: Table layout blueprint frame on the lower canvas (2350..4250) */
static void egg_table_box(uint32_t e) {
  if ((int)e >= 2350 && (int)e < 4300) {
    int k = ek(e, 2350, 1300);
    int a = ek(e, 2350, 200) * (256 - ek(e, 3900, 400)) >> 8;
    int x0 = R_X, y0 = 312;
    int x1 = lerp(x0 + 20, R_END - 12, k), y1 = lerp(y0 + 16, 608, k);

    g_rect(x0, y0, x1, y1, egg_col(5), a * 16 >> 8);
    g_rrect(x0, y0, x1, y1, 4, F(1.2), egg_col(5), a * 185 >> 8);
    egg_handles(x0, y0, x1, y1, egg_col(5), a * 210 >> 8);
    if (k > 80)
      egg_badge(x1 - 118, y0 - 25, "GRID 7 \xc3\x97 44", egg_col(5), 0x101114,
                a);
  }
}

/* DSP: Spectrum vector pen anchors + live swatch badge */
static void egg_pen(uint32_t e) {
  if ((int)e >= 2550 && (int)e < 4350) {
    int a = 255 - (ek(e, 3950, 400) * 255 >> 8), j, last = -1;

    for (j = 0; j < 5; j++) {
      int t0 = 2650 + 260 * j, x0 = AB_WX + 4 + j * 26,
          x1 = AB_WX + 24 + j * 26;

      if ((int)e < t0)
        break;
      last = j;
      g_rrect(x0 - 3, AB_LY + 77, x0 + 3, AB_LY + 83, 0, F(1.2), egg_col(2), a);
      if ((int)e >= t0 + 160)
        g_rrect(x1 - 3, AB_LY + 77, x1 + 3, AB_LY + 83, 0, F(1.2), egg_col(2),
                a);
    }
    if (last >= 0 && (int)e < 4050) {
      static const char *const hex[5] = {"#E25D4E", "#E8A348", "#56C271",
                                         "#4C9BFF", "#9D6BFF"};
      egg_badge(AB_WX + 4 + last * 26, AB_LY + 90, hex[last], SPEC[last],
                0x101114, a);
    }
  }
}

/* USB: Figma blue group selection marquee around the finished header */
static void egg_marquee(uint32_t e) {
  if ((int)e >= 4150 && (int)e < 5250) {
    int a = ek(e, 4150, 150) * (256 - ek(e, 4950, 300)) >> 8;
    int sx0 = AB_LX - 50, sy0 = AB_LY - 48, sx1 = AB_WX + 256, sy1 = AB_LY + 90;
    int k = ek(e, 4150, 700);
    int cx1 = lerp(sx0 + 8, sx1, k), cy1 = lerp(sy0 + 8, sy1, k);

    g_rect(sx0, sy0, cx1, cy1, C_SELECT, a * 18 >> 8);
    g_rrect(sx0, sy0, cx1, cy1, 0, F(1.4), C_SELECT, a);
    egg_handles(sx0, sy0, cx1, cy1, C_SELECT, a);
    if (k >= 180)
      egg_badge(sx1 - 122, sy0 - 25, "HEADER GROUP", C_SELECT, C_WHITE, a);
  }
}

/* Wi-Fi: Left smart guide x=504 for primary column keys */
static void egg_left_guide(uint32_t e) {
  if ((int)e >= 4350 && (int)e < 6700) {
    int gx = lerp(R_X - 62, R_X + 8, ek(e, 4350, 400)),
        a = 255 - (ek(e, 6300, 400) * 255 >> 8);

    g_line2(gx * 16 + 8, F(292), gx * 16 + 8, F(628), F(1.2), C_GUIDE, a, 0);
    egg_badge(gx - 48, 292, "x 504", C_GUIDE, C_WHITE, a);
  }
}

/* H.264: Right smart guide x=900 for secondary column keys
 * (Uptime/Swap/Packages) */
static void egg_right_guide(uint32_t e) {
  if ((int)e >= 4550 && (int)e < 6750) {
    int a = ek(e, 4550, 220) * (256 - ek(e, 6350, 400)) >> 8;

    g_line2(900 * 16, F(426), 900 * 16, F(584), F(1.2), egg_col(1),
            a * 210 >> 8, 0);
    egg_badge(906, 404, "x 900", egg_col(1), 0x101114, a);
  }
}

/* 74Kc & 24KE: Row spacing marks ("44") + luminous snap scanline highlight */
static void egg_row_marks(uint32_t e) {
  int i;

  if ((int)e >= 4700 && (int)e < 6850) {
    for (i = 0; i < 7; i++) {
      int t0 = 4850 + 210 * i;
      int a = ek(e, t0, 120) * (256 - ek(e, t0 + 400, 220)) >> 8;
      int y1 = 328 + i * 44 + 15;

      if (a <= 0)
        continue;
      int scan = ek(e, t0, 220);
      int sx = lerp(R_X, R_END, scan);
      g_rect(R_X, y1 - 38, sx, y1, C_SELECT, a * 20 >> 8);
      g_line2(R_X * 16, y1 * 16, sx * 16, y1 * 16, F(1.8), C_LUX, a * 190 >> 8,
              0);
      if (i > 0) {
        int y0 = 328 + (i - 1) * 44 + 15;
        g_line2((R_X - 14) * 16, y0 * 16, (R_X - 14) * 16, y1 * 16, F(1.2),
                C_GUIDE, a, 0);
        egg_badge(R_X - 50, (y0 + y1) / 2 - 11, "44", C_GUIDE, C_WHITE, a);
      }
    }
  }
}

/* Finale verification lock frame (6850..7650) + lens completion pulse */
static void egg_finale(uint32_t e) {
  if ((int)e >= 6850 && (int)e < 7700) {
    int a = ek(e, 6850, 180) * (256 - ek(e, 7350, 350)) >> 8;
    if (a > 0) {
      int fx0 = R_X - 8, fy0 = 154, fx1 = R_END + 8, fy1 = 622;
      g_rrect(fx0, fy0, fx1, fy1, 8, F(1.5), C_OK, a * 210 >> 8);
      egg_handles(fx0, fy0, fx1, fy1, C_OK, a * 230 >> 8);
      egg_badge(fx0 + 12, fy1 - 28, "ALL 7 LAYERS LOCKED", C_OK, 0x101114, a);
      const struct mask *gm = mask_get("glint"), *gc = mask_get("glintcore");
      if (gm)
        g_mask(gm, AB_LX, AB_LY, C_LUX, a * 120 >> 8);
      if (gc)
        g_mask(gc, AB_LX, AB_LY, C_BEAM, a * 150 >> 8);
    }
  }
}

/* Crisp click ripples at key choreography moments */
static void egg_ripples(uint32_t e) {
  egg_ripple(AB_LX - 44, AB_LY - 44, e, 2100, egg_col(0));
  egg_ripple(AB_LX + 44, AB_LY + 44, e, 2950, egg_col(0));
  egg_ripple(AB_WX, AB_LY - 30, e, 2150, egg_col(1));
  egg_ripple(R_X, 312, e, 2350, egg_col(5));
  egg_ripple(AB_WX + 128, AB_LY + 80, e, 3580, egg_col(2));
  egg_ripple(AB_LX - 50, AB_LY - 48, e, 4150, C_SELECT);
  egg_ripple(R_X + 8, 328, e, 4700, C_GUIDE);
  egg_ripple(900, 460, e, 4800, egg_col(1));
}

/* Comet trails + 7 specialist cursors (with live caret tracking for H.264 &
 * IR) */
static void egg_cursors(uint32_t e, int word_x, int rel_x) {
  int i, x, y, tool, ca = ek(e, 180, 260) * (256 - ek(e, 9250, 480)) >> 8;

  for (i = 0; i < EGG_N; i++) {
    egg_pos(i, e, &x, &y, &tool);
    if (i == 1 && word_x > 0 && (int)e >= 2880 && (int)e < 4050) {
      x = word_x;
      y = AB_LY + 6;
      tool = T_IBEAM;
    } else if (i == 3 && rel_x > 0 && (int)e >= 3750 && (int)e < 5150) {
      x = rel_x;
      y = AB_LY + 55;
      tool = T_IBEAM;
    }
    egg_trail(i, e, x, y, ca);
    if (ca > 0 && x > -60 && y > -60 && x < SW + 20 && y < SH + 20)
      egg_cursor(i, x, y, tool, ca * 255 >> 8);
  }
}

/* The swarm over the About page at e ms: the blueprint HUD, each agent's construction marks
 * in the order of the choreography, click ripples, then the seven cursors with their trails.
 * word_x, rel_x: where the caret of the typed wordmark and release line is (0: none). */
static void egg_overlay(uint32_t e, int word_x, int rel_x) {
  egg_hud(e);
  egg_orbit(e);
  egg_lens_box(e);
  egg_prism(e);
  egg_word_box(e);
  egg_table_box(e);
  egg_pen(e);
  egg_marquee(e);
  egg_left_guide(e);
  egg_right_guide(e);
  egg_row_marks(e);
  egg_finale(e);
  egg_ripples(e);
  egg_cursors(e, word_x, rel_x);
}

/* the header as the swarm rebuilds it at e ms: the lens, the wordmark typed and
 * growing, the release line (rel) typed by IR, the spectrum drawn by DSP's pen;
 * *word_caret, *rel_caret: where the two carets are (0 while not typing) */
static void egg_header(uint32_t e, const char *rel, int *word_caret,
                       int *rel_caret) {
  int lx = AB_LX, ly = AB_LY, wx = AB_WX, j, word_x = 0, rel_x = 0;
  int a = egg_build(e, 3000, 550), n, typed;
  char buf[96];

  if (a > 0)
    lens(lx, ly, 40, a * 255 >> 8, 1);
  /* the wordmark: typed, growing, then the real one */
  a = egg_build(e, 4100, 400);
  if (a > 0)
    g_sprite(sprite_get("wordmark64"), wx, ly + 22, a * 255 >> 8);
  if ((int)e >= 2850 && (int)e < 4500) {
    static const char *const word = "lux mips";
    int ta = 255 - (ek(e, 4100, 400) * 255 >> 8), fn = (int)e >= 3900 ? FN_H52
                                                       : (int)e >= 3720
                                                           ? FN_T36B
                                                           : FN_R28B;

    n = clamp(((int)e - 2850) / 105 + 1, 0, 8);
    snprintf(buf, sizeof(buf), "%.*s", n, word);
    g_text(fn, wx + 4, ly + 16, buf, C_INK, ta, 0);
    word_x = wx + 6 + t_width(fn, buf, 0);
    if ((int)e < 4100 && ((int)e / 220) % 2 == 0)
      g_line2(word_x * 16, (ly - 18) * 16, word_x * 16, (ly + 20) * 16,
              F(1.6), egg_col(1), ta, 0);
  }
  /* the release: typed (whole UTF-8 characters) by IR */
  a = egg_build(e, 9800, 1);
  typed = clamp(((int)e - 3750) / 38 + 1, 0, (int)strlen(rel));
  if ((int)e >= 3750 && (int)e < 9800) {
    while (rel[typed] && (rel[typed] & 0xC0) == 0x80)
      typed++;
    snprintf(buf, sizeof(buf), "%.*s", typed, rel);
    g_text(FN_S22, wx + 2, ly + 58, buf, C_DIM, 255, 0);
    rel_x = wx + 4 + t_width(FN_S22, buf, 0);
    if ((int)e < 5300 && ((int)e / 220) % 2 == 0)
      g_line2(rel_x * 16, (ly + 40) * 16, rel_x * 16, (ly + 63) * 16, F(1.6),
              egg_col(3), 255, 0);
  } else if (a > 0) {
    g_text(FN_S22, wx + 2, ly + 58, rel, C_DIM, a * 255 >> 8, 0);
  }
  /* the spectrum: drawn by DSP's vector pen, dash by dash */
  for (j = 0; j < 5; j++) {
    int t0 = 2650 + 260 * j, k = (int)e >= 9800 ? 256 : ek(e, t0, 180),
        old = egg_old(e);
    int x0 = wx + 4 + j * 26, x1 = wx + 24 + j * 26;

    if (old > 0 && k < 256)
      g_line2(x0 * 16, (ly + 80) * 16, x1 * 16, (ly + 80) * 16, F(3), SPEC[j],
              230 * old >> 8, 0);
    else if (k > 0)
      g_line2(x0 * 16, (ly + 80) * 16, lerp(x0 * 16, x1 * 16, k),
              (ly + 80) * 16, F(3), SPEC[j], 230, 0);
  }
  *word_caret = word_x;
  *rel_caret = rel_x;
}

/* the rows at e ms: labels snap to the x=504 guide, values arrive duplicated */
static void egg_rows(uint32_t e) {
  int j;

  for (j = 0; j < 7; j++) {
    int tl = 4700 + 180 * j, tv = 4850 + 210 * j, old = egg_old(e);
    int sl = ek(e, tl, 220), sv = ek(e, tv, 170);

    egg_la[j] = (old > sl         ? old
                 : (int)e >= 9800 ? 256
                                  : ek(e, tl, 100)) *
                    255 >>
                8;
    egg_ldx[j] = old > 0 || (int)e >= 9800
                     ? 0
                     : 22 - 22 * sl / 256 + (sl > 200 && sl < 256 ? -2 : 0);
    egg_va[j] = (old > sv         ? old
                 : (int)e >= 9800 ? 256
                                  : ek(e, tv, 90)) *
                    255 >>
                8;
    egg_vdy[j] =
        old > 0 || j == 0 || (int)e >= 9800 ? 0 : -44 + 44 * sv / 256;
  }
}

static void page_about(void) {
  int lx = AB_LX, ly = AB_LY, wx = AB_WX, j, egg = about_egg_on();
  int word_x = 0, rel_x = 0;
  uint32_t e = egg ? now_ms() - egg_t0 : 0;
  char rel[96], wifi[64];
  const char *rows[7][4];

  snprintf(rel, sizeof(rel), "%s%s%s", SI.release,
           SI.build[0] ? "  \xc2\xb7  build " : "", SI.build);
  if (!egg) {
    lens(lx, ly, 40, 255, 1);
    g_sprite(sprite_get("wordmark64"), wx, ly + 22, 255);
    g_text(FN_S22, wx + 2, ly + 58, rel, C_DIM, 255, 0);
    for (j = 0; j < 5; j++)
      g_line2((wx + 4 + j * 26) * 16, (ly + 80) * 16, (wx + 24 + j * 26) * 16,
              (ly + 80) * 16, F(3), SPEC[j], 230, 0);
    for (j = 0; j < 7; j++) {
      egg_ldx[j] = egg_vdy[j] = 0;
      egg_la[j] = egg_va[j] = 255;
    }
  } else {
    egg_header(e, rel, &word_x, &rel_x);
    egg_rows(e);
  }
  if (SI.have_wifi)
    snprintf(wifi, sizeof(wifi), "%s%s%s", SI.ssid,
             SI.signal[0] ? " \xc2\xb7 " : "", SI.signal);
  else
    snprintf(wifi, sizeof(wifi), "%s", I("common.not_connected"));
  rows[0][0] = I("about.model");
  rows[0][1] = I("about.model_value");
  rows[0][2] = rows[0][3] = NULL;
  rows[1][0] = I("about.kernel");
  rows[1][1] = SI.kernel;
  rows[1][2] = rows[1][3] = NULL;
  rows[2][0] = I("about.loader");
  rows[2][1] = SI.loader[0] ? SI.loader : I("common.unknown");
  rows[2][2] = rows[2][3] = NULL;
  rows[3][0] = I("about.cpu");
  rows[3][1] = SI.cpu;
  rows[3][2] = I("about.uptime");
  rows[3][3] = SI.uptime;
  rows[4][0] = I("about.memory");
  rows[4][1] = SI.mem;
  rows[4][2] = I("about.swap");
  rows[4][3] = SI.swap;
  rows[5][0] = I("about.address");
  rows[5][1] = SI.have_ip ? mdns_name() : I("common.none");
  rows[5][2] = I("about.packages");
  rows[5][3] = SI.packages;
  rows[6][0] = I("about.wifi");
  rows[6][1] = wifi;
  rows[6][2] = rows[6][3] = NULL;
  kv_rows((const char *const(*)[4])rows, 7, 328, 44);
  if (egg)
    egg_overlay(e, word_x, rel_x);
}
