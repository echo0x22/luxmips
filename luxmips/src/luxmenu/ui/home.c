/* luxmenu, part of ui.c (included there: one translation unit with ui.c's state):
 * Home: the spectrum of lenses, the swinging ray, the clock (with the diffused digits). */

/* ---------------------------------------------------------------- Home */
static int
home_pos(void) /* where the live ray points, 1/256 of a destination */
{
  int32_t el = (int32_t)(frame_us() - swing_t0_us);
  uint32_t e = el > 0 ? (uint32_t)el : 0;

  /* Milliseconds decide completion: frame_us() wraps every 71 minutes, which would
   * otherwise make an idle Home ray snap back to its starting angle. */
  if (!swing_t0 || now_ms() - swing_t0 >= SWING_MS ||
      e >= (uint32_t)SWING_MS * 1000u)
    return swing_to * 256;
  return swing_from +
         (int)(((int64_t)(swing_to * 256 - swing_from) *
                    ease_out3_4096((int)((uint64_t)e * 4096u /
                                         ((uint32_t)SWING_MS * 1000u))) +
                2048) >>
               12);
}

static uint32_t spec_at(int pos) {
  int lo = clamp(pos >> 8, 0, 4), hi = lo < 4 ? lo + 1 : 4;

  return mix(SPEC[lo], SPEC[hi], pos & 255);
}

static void ray_geom(int pos, int *sx, int *sy, int *ex, int *ey) {
  int dx = (NODE_X - A_CX) * 16, dy = (pos - 512) * 98 * 16 / 256, len;
  uint32_t l2 = (uint32_t)(dx * dx + dy * dy), r = 0, bit = 1u << 30;

  while (bit > l2)
    bit >>= 2;
  while (bit) {
    if (l2 >= r + bit) {
      l2 -= r + bit;
      r = (r >> 1) + bit;
    } else
      r >>= 1;
    bit >>= 2;
  }
  len = (int)r;
  *sx = A_CX * 16 + (A_R + 3) * 16 * dx / len;
  *sy = A_CY * 16 + (A_R + 3) * 16 * dy / len;
  *ex = NODE_X * 16 - 12 * 16 * dx / len;
  *ey = A_CY * 16 + dy - 12 * 16 * dy / len;
}

/* Dynamic optical exit glint gliding along the lens rim at the live ray's exit
 * point: coloured refraction halo, curved rim caustic following the circle, and
 * a hot white-beam core. Replaces the old baked static spot at (A_CX+A_R+2,
 * A_CY). */
static void lens_glint(int cx16, int cy16, int rad16, int dx, int dy,
                       uint32_t col, int alpha, int pulse) {
  uint64_t l2 = (uint64_t)((int64_t)dx * dx + (int64_t)dy * dy), r = 0,
           bit = 1ULL << 62;
  if (alpha <= 1 || !l2)
    return;
  while (bit > l2)
    bit >>= 2;
  while (bit) {
    if (l2 >= r + bit) {
      l2 -= r + bit;
      r = (r >> 1) + bit;
    } else
      r >>= 1;
    bit >>= 2;
  }
  int len = r > 0 ? (int)r : 1;
  int gx16 = cx16 + (int)((int64_t)(rad16 + F(1)) * dx / len);
  int gy16 = cy16 + (int)((int64_t)(rad16 + F(1)) * dy / len);
  int gx = (gx16 + 8) >> 4, gy = (gy16 + 8) >> 4;
  /* Two tangent chord points along the rim (~±10 deg) for a sleek glass arc */
  int rad_in = (int)((int64_t)rad16 * 4035 >> 12); /* cos(10 deg) */
  int tang = (int)((int64_t)rad16 * 711 >> 12);    /* sin(10 deg) */
  int tx = (int)((int64_t)(-dy) * tang / len);
  int ty = (int)((int64_t)dx * tang / len);
  int bx = cx16 + (int)((int64_t)rad_in * dx / len);
  int by = cy16 + (int)((int64_t)rad_in * dy / len);
  int ha = clamp(165 + (pulse * 75 >> 8), 0, 255) * alpha >> 8;
  int aa = clamp(148 + (pulse * 85 >> 8), 0, 255) * alpha >> 8;
  int ca = clamp(232 + (pulse * 23 >> 8), 0, 255) * alpha >> 8;
  const struct mask *halo = mask_get("glint");
  const struct mask *core = mask_get("glintcore");
  if (halo)
    g_mask(halo, gx, gy, mix(col, C_BEAM, 96), ha);
  g_line2(bx - tx, by - ty, gx16, gy16, F(2.6), mix(C_BEAM, col, 96), aa, 1);
  g_line2(gx16, gy16, bx + tx, by + ty, F(2.6), mix(C_BEAM, col, 96), aa, 1);
  if (core)
    g_mask(core, gx, gy, mix(C_BEAM, C_WHITE, 165), ca);
  else
    g_disc(gx16, gy16, F(4.5), mix(C_BEAM, C_WHITE, 165), ca);
}

static void home_sub(int i, char *o, size_t cap) {
  int nf = MEDIA.n[MS_VIDEO] + MEDIA.n[MS_MUSIC] + MEDIA.n[MS_PHOTO];

  switch (i) {
  case 0:
    snprintf(o, cap, "%s",
             SI.cast_state[0] ? I("home.sub.cast_on") : I("home.sub.cast_off"));
    break;
  case 1:
    snprintf(o, cap, "%s", I("home.sub.hdmi"));
    break;
  case 2:
    if (!MEDIA.scanned)
      snprintf(o, cap, "%s", I("home.sub.media_scan"));
    else if (!MEDIA.have_storage)
      snprintf(o, cap, "%s", I("home.sub.media_none"));
    else
      snprintf(o, cap, I("home.sub.media_files"), nf);
    break;
  case 3: {
    int vis = 0;
    for (int r = 0; r < n_rails; r++)
      vis += RAILS[r].n;
    if (n_games > 0)
      snprintf(o, cap, I("home.sub.apps_games"), n_games, vis);
    else
      snprintf(o, cap, I("home.sub.apps_only"), vis);
  } break;
  default:
    snprintf(o, cap, "%s", I("home.sub.settings"));
    break;
  }
}

/* destination i: its node on the fan (lit while the ray is on it) and its
 * label; the labels that trade places fade one out, then the other in */
static void home_entry(int i, int pos, int lab, int folding, const char *name) {
  static const char *const icons[5] = {"cast", "hdmi", "media", "apps",
                                       "settings"};
  char sub[64];
  int y = 156 + 98 * i, on = clamp(256 - abs(pos - i * 256), 0, 256),
      lit = i == swing_to, la = 255;
  uint32_t nc = mix(SPEC[i], C_WHITE, 77);

  if (!folding && on < 256)
    g_disc(F(NODE_X), y * 16, F(3), mix(scale_rgb(SPEC[i], 205), C_LINE, 38),
           (256 - on) * 255 / 256);
  if (!folding && on > 0) {
    g_ring(F(NODE_X), y * 16, F(9), F(2.4), nc, on * 255 / 256);
    g_disc(F(NODE_X), y * 16, F(2.4), C_BEAM, on * 255 / 256);
  }
  /* labels trade places, one sprite per box at a time (design 10, item 2):
   * the old state fades out over the first half, the new one in over the
   * second */
  if (lab < 512 && swing_old != swing_to &&
      (i == swing_old || i == swing_to)) {
    if (lab < 256) {
      lit = i == swing_old;
      la = 255 - smooth(lab) * 255 / 256;
    } else {
      lit = i == swing_to;
      la = smooth(lab - 256) * 255 / 256;
    }
  }
  if (!lit) {
    char nfit[64];
    t_fit(FN_T36, name, T_INK, 356, nfit, sizeof(nfit));
    g_icon(icons[i], 120, 20, ICON_X, y, C_MUTE, la);
    g_text(FN_T36, NAME_X, y + 13, nfit, C_DIM, la, T_INK);
  } else {
    char nfit[64], sfit[96];
    int big = t_width(FN_H52, name, T_INK) <= 356;
    int nfn = big ? FN_H52 : FN_T36B;
    t_fit(nfn, name, T_INK, 356, nfit, sizeof(nfit));
    g_icon(icons[i], 150, 24, ICON_X, y - 9, C_INK, la);
    g_text(nfn, NAME_X, big ? y + 8 : y + 10, nfit, C_INK, la, T_INK);
    home_sub(i, sub, sizeof(sub));
    t_fit(FN_L24, sub, T_INK, 356, sfit, sizeof(sfit));
    g_text(FN_L24, NAME_X, y + 44, sfit, mix(SPEC[i], C_INK, 115), la, T_INK);
  }
}

/* Home at rest: the pulse (see PULSE_EVERY) runs along the beam into the lens
 * and on along the lit ray (sx, sy)-(ex, ey), colour rc, into its node */
static void home_pulse(uint32_t t, int sx, int sy, int ex, int ey, uint32_t rc) {
  uint32_t u = pulse_t0 && t >= pulse_t0 ? t - pulse_t0 : PULSE_MS;
  int br = breath(t), pool = 0, fy = 156 + 98 * swing_to;
  uint32_t warm = mix(C_BEAM, C_WHITE, 140);

  if (u < 600) { /* along the beam, into the lens */
    int k = smooth((int)u * 256 / 600), hw = 1500,
        at = -hw + (4096 + 2 * hw) * k / 256;

    g_swell(0, F(352), F(A_CX - A_R), F(352), F(12), C_BEAM, 64, at, hw);
    g_swell(0, F(352), F(A_CX - A_R), F(352), F(3.4), warm, 215, at, hw);
  }
  if (u >= 380 && u < 1150) { /* the lens fills with it */
    pool = hump((int)(u - 380) * 256 / 770, 90);
    g_ring(F(A_CX), F(A_CY), F(A_R + 5), F(4), warm,
           pool * 46 >> 8); /* a soft halo: */
    g_ring(F(A_CX), F(A_CY), F(A_R + 11), F(9), warm,
           pool * 18 >> 8); /* two feathers */
  }
  if (u >= 760 && u < 1360) { /* on along the lit ray */
    int k = smooth((int)(u - 760) * 256 / 600), hw = 1300,
        at = -hw + (4096 + 2 * hw) * k / 256;

    g_swell(sx, sy, ex, ey, F(11), rc, 58, at, hw);
    g_swell(sx, sy, ex, ey, F(3.4), mix(rc, C_WHITE, 100), 210, at, hw);
  }
  if (u >= 1150 && u < PULSE_MS) { /* and pools in the node */
    int h = hump((int)(u - 1150) * 256 / (PULSE_MS - 1150), 70);

    g_ring(F(NODE_X), fy * 16, F(14), F(5), rc, h * 80 >> 8);
    g_disc(F(NODE_X), fy * 16, F(3.6), C_WHITE, h * 190 >> 8);
  }
  br += pool * 90 >> 8; /* the core: breath, and the light it caught */
  if (br > 0)
    g_disc(F(A_CX), F(A_CY), F(A_R * 6 / 74 + 2), C_CORE,
           br > 255 ? 255 : br);
}

static void scene_home(int folding) {
  const char *names[5] = {I("home.cast"), I("home.hdmi"), I("home.media"),
                          I("home.apps"), I("home.settings")};
  const char *hl[] = {"UD",   I("hint.choose"),   "OK",   I("hint.open"),
                      "BACK", I("hint.ambient"),  "MENU", I("hint.settings"),
                      "VOL",  I("hint.volume")};
  uint32_t t = now_ms();
  int pos = home_pos(), sx, sy, ex, ey, i,
      lab = t - swing_t0 < LABEL_MS ? (int)(t - swing_t0) * 512 / LABEL_MS
                                    : 512; /* Clamped to avoid wraparound after ~71 minutes. */
  uint32_t rc = mix(spec_at(pos), C_WHITE, 77);

  if (!tr.on)
    g_line2(0, F(352), F(302), F(352), F(2), C_BEAM, 255, 0);
  lens_main(A_CX, A_CY, A_R, 255, 1);
  ray_geom(pos, &sx, &sy, &ex, &ey);
  if (nudge_dir && t - nudge_t0 < 150)
    ey += nudge_dir * 6 * 16 * (int)(150 - (t - nudge_t0)) / 150;
  if (!folding) {
    int glint_boost = 0;
    if (!tr.on && pos == swing_to * 256 && pulse_t0 && t >= pulse_t0) {
      uint32_t pu = t - pulse_t0;
      if (pu >= 520 && pu < 1040)
        glint_boost = hump((int)(pu - 520) * 256 / 520, 85);
    }
    if (!tr.on)
      lens_glint(F(A_CX), F(A_CY), F(A_R), (NODE_X - A_CX) * 16,
                 (pos - 512) * 98 * 16 / 256, spec_at(pos), 255, glint_boost);
    g_line2(sx, sy, ex, ey, F(6), rc, 41, 1);
    g_gline(sx, sy, ex, ey, F(2.2), C_BEAM, rc, 255);
  }
  for (i = 0; i < 5; i++)
    home_entry(i, pos, lab, folding, names[i]);
  if (!tr.on && pos == swing_to * 256)
    home_pulse(t, sx, sy, ex, ey, rc);
  /* OK: the lens answers with one expanding ring before the screen opens */
  if (open_to >= 0) {
    int u = clamp((int)(t - open_t), 0, 90);

    g_ring(F(A_CX), F(A_CY), (A_R + 6) * 16 + 86 * u / 90, F(3), C_BEAM,
           179 * (90 - u) / 90); /* +5.4 px */
  }
  g_sprite(sprite_get("wordmark30"), 64, 84, 255);
  status_line(0);
  if (!folding) {
    clk_diff_tick(t);
    draw_clock_diffused(FN_C92, 64, 561 - 42, 242, 0, t);
    if (SI.clock_ok && clk_diff_settled())
      g_text(FN_L24, 64, 561, SI.date, C_DIM, 255, T_INK);
  }
  hints(hl, 5);
}

/* Clock text diffusion (inspired by SNTIQ denoise.ts + TheseusUI q.css):
 * while NTP has not synced (!SI.clock_ok), tabular digits softly resample in
 * place with a brief 240 ms warm accent highlight on each touched glyph and
 * zero geometry shift. Once SI.clock_ok turns true, a ~1 s denoise pass locks
 * each digit into SI.clock and then hands off to normal static rendering. */
static struct {
  int inited;
  int settling; /* 0 = diffusing (no NTP), 1 = settling to SI.clock, 2 = settled */
  int round;
  char cur[6];
  uint32_t touched[5];
  uint32_t last_tick;
  uint32_t rng;
} clk_diff;

static uint32_t clk_diff_rand(void) {
  uint32_t x = clk_diff.rng;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  clk_diff.rng = x ? x : 0xA511E9B3u;
  return clk_diff.rng;
}

static char clk_diff_digit(int slot, char avoid) {
  int lim = slot == 0 ? 3 : slot == 3 ? 6 : 10;
  char c = (char)('0' + (int)(clk_diff_rand() % (uint32_t)lim));
  if (c == avoid)
    c = (char)('0' + ((c - '0' + 1) % lim));
  return c;
}

static int clk_diff_settled(void) { return clk_diff.settling == 2; }

static void clk_diff_tick(uint32_t t) {
  static const int slots[4] = {0, 1, 3, 4};
  if (!clk_diff.inited) {
    clk_diff.inited = 1;
    clk_diff.rng = t ^ 0x5A3C961Du;
    if (!clk_diff.rng)
      clk_diff.rng = 0x5A3C961Du;
    if (SI.clock_ok && strlen(SI.clock) >= 5) {
      memcpy(clk_diff.cur, SI.clock, 5);
      clk_diff.cur[5] = 0;
      clk_diff.settling = 2;
    } else {
      clk_diff.cur[0] = clk_diff_digit(0, 0);
      clk_diff.cur[1] = clk_diff_digit(1, 0);
      clk_diff.cur[2] = ':';
      clk_diff.cur[3] = clk_diff_digit(3, 0);
      clk_diff.cur[4] = clk_diff_digit(4, 0);
      clk_diff.cur[5] = 0;
      clk_diff.settling = 0;
      clk_diff.last_tick = t;
    }
    return;
  }
  if (SI.clock_ok && strlen(SI.clock) >= 5) {
    if (clk_diff.settling == 0) {
      clk_diff.settling = 1;
      clk_diff.round = 0;
      clk_diff.last_tick = t;
    } else if (clk_diff.settling == 2) {
      memcpy(clk_diff.cur, SI.clock, 5);
      clk_diff.cur[5] = 0;
      return;
    }
  } else if (clk_diff.settling != 0) {
    clk_diff.settling = 0;
    clk_diff.last_tick = t;
  }

  uint32_t step = clk_diff.settling == 1 ? 70u : 110u;
  if (t - clk_diff.last_tick < step)
    return;
  clk_diff.last_tick = t;

  if (clk_diff.settling == 0) {
    int k = (int)(clk_diff_rand() & 3u);
    int s = slots[k];
    clk_diff.cur[s] = clk_diff_digit(s, clk_diff.cur[s]);
    clk_diff.touched[s] = t;
    if ((clk_diff_rand() % 100u) < 28u) {
      int s2 = slots[(k + 1) & 3];
      clk_diff.cur[s2] = clk_diff_digit(s2, clk_diff.cur[s2]);
      clk_diff.touched[s2] = t;
    }
    return;
  }

  /* Settling pass: denoise into SI.clock over 14 rounds */
  clk_diff.round++;
  if (clk_diff.round >= 14) {
    memcpy(clk_diff.cur, SI.clock, 5);
    clk_diff.cur[5] = 0;
    clk_diff.settling = 2;
    return;
  }
  int wrong[4], nw = 0;
  for (int i = 0; i < 4; i++) {
    int s = slots[i];
    if (clk_diff.cur[s] != SI.clock[s])
      wrong[nw++] = s;
  }
  if (!nw) {
    clk_diff.settling = 2;
    return;
  }
  int s = wrong[(int)(clk_diff_rand() % (uint32_t)nw)];
  int prob = clk_diff.round >= 10 ? 96 : (32 + clk_diff.round * 6);
  if ((int)(clk_diff_rand() % 100u) < prob)
    clk_diff.cur[s] = SI.clock[s];
  else
    clk_diff.cur[s] = clk_diff_digit(s, clk_diff.cur[s]);
  clk_diff.touched[s] = t;
}

static void draw_clock_diffused(int fn, int x, int y, int base_alpha,
                                int right_align, uint32_t t) {
  if (clk_diff.settling == 2) {
    g_text(fn, x, y, SI.clock, C_INK, base_alpha,
           (right_align ? T_RIGHT : 0) | T_TNUM | T_INK);
    return;
  }
  int total_w = t_width(fn, clk_diff.cur, T_TNUM);
  int cx = right_align ? x - total_w : x;
  for (int i = 0; i < 5; i++) {
    char ch[2] = {clk_diff.cur[i], 0};
    uint32_t col;
    int al;
    if (i == 2) {
      col = C_MUTE;
      al = base_alpha * 170 / 256;
    } else {
      int landed = (clk_diff.settling == 1 && SI.clock_ok &&
                    clk_diff.cur[i] == SI.clock[i]);
      uint32_t age = clk_diff.touched[i] ? (t - clk_diff.touched[i]) : 999u;
      if (landed) {
        if (age < 240u) {
          int k = (int)(age * 256u / 240u);
          col = mix(C_LUX, C_INK, k);
        } else {
          col = C_INK;
        }
        al = base_alpha;
      } else {
        if (age < 240u) {
          int k = (int)(age * 256u / 240u);
          col = mix(C_BEAM, C_DIM, k);
          al = base_alpha * (225 - 60 * k / 256) / 256;
        } else {
          col = C_DIM;
          al = base_alpha * 165 / 256;
        }
      }
    }
    cx += g_text(fn, cx, y, ch, col, al, T_TNUM | T_INK);
  }
}
