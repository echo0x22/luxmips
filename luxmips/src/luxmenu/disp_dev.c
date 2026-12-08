/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu on the projector: framebuffer, virtual terminal, video plane.
 *
 * Framebuffer: /dev/fb0 in the console mode, 1280x720 ARGB8888 (hc16xx_fb),
 * mapped cached (HCFBIOSET_MMAP_CACHE) and written back with cacheflush() after
 * each frame; rows bottom-up.
 *
 * Virtual terminal: the menu takes a VT of its own (the first free one, usually
 * tty2) in KD_GRAPHICS and VT_PROCESS mode. The text console with the root
 * login stays untouched on tty1 behind it: the Console app is just a switch to
 * tty1, `luxmenu` (or `chvt N`, INPUT on the remote) switches back. Apps that
 * open /dev/tty1 themselves (luxdoom) change only tty1, which is in the
 * background, so nothing of the console flashes when they end.
 *
 * Video plane: the soft layer, 640x360 tiled YCbCr 4:2:0 in physical
 * 0x04B00000.. (via /dev/mem, O_SYNC), scaled by the engine to 1280x720 under
 * the graphics layer, page-flipped. The graphics layer blends over it with
 * straight per-pixel alpha (verified on the device). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>
#if defined(__mips__)
#include <sys/cachectl.h>
#endif
#include "../luxcast/vplane.h"
#include "../luxcast/vplane_coef.h"
#include "../luxcast/vplane_coef_sharp.h"
#include "libvfrt.h" /* clean_dev/linux_modern/vfrt: the second CPU */
#include "vfrt_menu.h"
#include "disp.h"
#include "geometry.h"
#include "lm.h"
#include "picture.h"

struct hcfb_scale {
  uint16_t h_div, v_div, h_mul, v_mul;
};
#define HCFBIOSET_SCALE _IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE _IO(13, 4)

#define VP_VC_PHYS 0x18809000u

static int fbfd = -1, ttyfd = -1, memfd = -1, our_vt, prev_vt = 1, vt_process,
           fg = 1, cached;
static uint32_t *fbm = MAP_FAILED;
static struct fb_var_screeninfo menu_var;
static uint8_t *pmem = MAP_FAILED;
static volatile uint32_t *vp_vc;
static int plane_ok, plane_shown, plane_cur = -1, plane_small,
                                  plane_pages = PLANE_CPU_PAGES;
static volatile sig_atomic_t sig_rel, sig_acq;

/* The bootloader leaves the HD->SD video-capture writeback (DE VC, 0x18809000)
 * enabled writing into 0x04BB8000..0x04D55FFF, overlapping video plane page 2.
 * Stop it using the vendor hold/disable/release sequence
 * (eLmBMgEs@hc_vc_drv:1318) and wait two display frames for any in-flight burst
 * to drain. If VC cannot be stopped, cap the plane to the two pages strictly
 * below 0x04BB5000. */
static void vc_stop(void) {
  if (!vp_vc) {
    plane_pages = 2;
    return;
  }
  if (vp_vc[0x04 / 4] & 1u) {
    uint32_t v0 = vp_vc[0x00 / 4];

    vp_vc[0x00 / 4] = v0 | (1u << 30);
    vp_vc[0x04 / 4] = vp_vc[0x04 / 4] & ~1u;
    vp_vc[0x00 / 4] = v0 & ~(1u << 30);
    __sync_synchronize();
    usleep(40000);
  }
  if (vp_vc[0x04 / 4] & 1u) {
    fprintf(stderr,
            "luxmenu: DE VC writeback still active (%#x @ %#x); limiting to 2 "
            "plane pages\n",
            vp_vc[0x04 / 4], vp_vc[0x20 / 4]);
    plane_pages = 2;
  } else {
    plane_pages = PLANE_CPU_PAGES;
  }
}

static void on_rel(int s) {
  (void)s;
  sig_rel = 1;
}
static void on_acq(int s) {
  (void)s;
  sig_acq = 1;
}
int disp_poll_vt_pending(void) { return sig_rel || sig_acq; }

static uint64_t now_us64(void) {
  struct timespec t;

  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000ULL + (uint64_t)(t.tv_nsec / 1000);
}

uint32_t now_us(void) { return (uint32_t)now_us64(); }

static uint64_t frozen_us, edge_us, last_out_us;
static int frozen_on, have_edge_ts;

/* A frame runs its screen function twice (record, draw): both must see the same
 * time, or a moving item could be drawn a little apart from where it was
 * recorded. When paced by a vsync edge, lock the frame timestamp to that exact
 * edge so animation steps stay uniform, and guarantee strict monotonicity so
 * elapsed-time checks never underflow. */
static uint64_t active_us64(void) {
  if (frozen_on)
    return frozen_us;
  uint64_t now = now_us64();
  uint64_t t = (have_edge_ts && now - edge_us < 12000ULL) ? edge_us : now;
  if (t < last_out_us)
    t = last_out_us;
  last_out_us = t;
  return t;
}

void time_freeze(int on) {
  frozen_on = 0;
  if (on) {
    frozen_us = active_us64();
    have_edge_ts = 0;
    frozen_on = 1;
  }
}

uint32_t frame_us(void) { return (uint32_t)active_us64(); }

uint32_t now_ms(void) { return (uint32_t)(active_us64() / 1000ULL); }

static void flush(void *p, size_t n) {
#if defined(__mips__)
  if (cached && n)
    cacheflush(p, (int)n, DCACHE);
#else
  (void)p;
  (void)n;
#endif
}

static int fb_mode(void) {
  struct fb_var_screeninfo v;

  if (ioctl(fbfd, FBIOGET_VSCREENINFO, &v))
    return -1;
  if (v.xres == SW && v.yres == SH && v.bits_per_pixel == 32 &&
      v.transp.length == 8 && !v.yoffset)
    return 0;
  v.xres = v.xres_virtual = SW;
  v.yres = v.yres_virtual = SH;
  v.xoffset = v.yoffset = 0;
  v.bits_per_pixel = 32;
  v.red = (struct fb_bitfield){16, 8, 0};
  v.green = (struct fb_bitfield){8, 8, 0};
  v.blue = (struct fb_bitfield){0, 8, 0};
  v.transp = (struct fb_bitfield){24, 8, 0};
  v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
  if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &v))
    return -1;
  {
    struct hcfb_scale unity = {SW, SH, SW, SH};

    ioctl(fbfd, HCFBIOSET_SCALE, &unity);
  }
  return 1;
}

/* An app that sets KD_GRAPHICS on the text console (tty1) and then dies leaves
 * it that way. While such a console (VT_AUTO) is the active one the kernel
 * refuses every switch away from it: harmless as long as the menu's VT is in
 * front, but the next time the menu lets go of it (`luxmenu restart`, the
 * Console app) nothing gets back, and a starting menu waits in VT_WAITACTIVE
 * for ever (a game that dies with SIGSEGV leaves exactly this). So: text mode
 * again for such a console, at two moments only: when the menu starts, for the
 * console in front (it could not start otherwise), and after an app the menu
 * ran is gone (disp_console_reset). Never while an app runs, never for a
 * console some process manages (VT_PROCESS), never the menu's own VT. */
static void console_unstick(int vt) {
  struct vt_mode m;
  char path[32];
  int kd = KD_TEXT, fd;

  snprintf(path, sizeof(path), "/dev/tty%d", vt);
  fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    return;
  if (!ioctl(fd, VT_GETMODE, &m) && m.mode == VT_AUTO &&
      !ioctl(fd, KDGETMODE, &kd) && kd == KD_GRAPHICS)
    ioctl(fd, KDSETMODE, KD_TEXT);
  close(fd);
}

static void vt_setup(void) {
  struct vt_stat st;
  struct vt_mode m;
  char path[32];
  int t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC), n = -1;

  if (t0 >= 0) {
    if (!ioctl(t0, VT_GETSTATE, &st))
      prev_vt = st.v_active;
    if (ioctl(t0, VT_OPENQRY, &n) || n < 2)
      n = -1;
    close(t0);
  }
  if (getenv("LUXMENU_NO_VT"))
    n = -1;
  if (n > 0) {
    snprintf(path, sizeof(path), "/dev/tty%d", n);
    ttyfd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
  }
  {
    struct sigaction sa;

    /* VT switch signals; without a VT of our own, `luxmenu` sends SIGUSR2 to
     * come back */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_rel;
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = on_acq;
    sigaction(SIGUSR2, &sa, NULL);
  }
  if (ttyfd >= 0) {
    ioctl(ttyfd, KDSETMODE,
          KD_GRAPHICS); /* before it is shown: fbcon never draws it */
    memset(&m, 0, sizeof(m));
    m.mode = VT_PROCESS;
    m.relsig = SIGUSR1;
    m.acqsig = SIGUSR2;
    vt_process = !ioctl(ttyfd, VT_SETMODE, &m);
    our_vt = n;
    if (prev_vt != n)
      console_unstick(prev_vt);
    ioctl(ttyfd, VT_ACTIVATE, n);
    ioctl(ttyfd, VT_WAITACTIVE, n);
    {
      FILE *f = fopen("/run/luxmenu.vt", "w");

      if (f) {
        fprintf(f, "%d\n", n);
        fclose(f);
      }
    }
    return;
  }
  /* no VT of our own: draw over tty1 with its text output switched off */
  ttyfd = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);
  if (ttyfd >= 0)
    ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
  our_vt = 0;
}

int disp_open(int want_plane) {
  /* CONFIG_HZ=100 adds 1-3 ms default timer slack to usleep/ppoll; clamp to 1
   * ns for tight vsync wakeups. */
  prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
  disp_common_init();
  fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
  if (fbfd < 0) {
    perror("luxmenu: /dev/fb0");
    return -1;
  }
  vt_setup();
  if (fb_mode() < 0) {
    fprintf(stderr, "luxmenu: cannot set 1280x720x32\n");
    return -1;
  }
  ioctl(fbfd, FBIOGET_VSCREENINFO, &menu_var);
  cached = !getenv("LUXMENU_UNCACHED") && !ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
  fbm = mmap(NULL, (size_t)SW * SH * 4, PROT_READ | PROT_WRITE, MAP_SHARED,
             fbfd, 0);
  ioctl(fbfd, HCFBIOSET_MMAP_CACHE,
        0); /* device-wide flag, only read at mmap time */
  if (fbm == MAP_FAILED) {
    perror("luxmenu: mmap /dev/fb0");
    return -1;
  }
  /* the display engine's registers: the video plane, and the frame toggle used
   * as vsync */
  memfd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
  if (memfd >= 0) {
    vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
                 VP_DE_PHYS);
    if ((void *)vp_de == MAP_FAILED)
      vp_de = NULL;
    vp_vc = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
                 VP_VC_PHYS);
    if ((void *)vp_vc == MAP_FAILED)
      vp_vc = NULL;
  }
  if (vp_de)
    vp_graphics(1); /* an app or killed receiver may have left the fb0 layer disabled */
  if (want_plane && vp_de) {
    pmem = mmap(NULL, PLANE_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
                PLANE_PHYS);
    if (pmem != MAP_FAILED) {
      if (opt_intro) {
        uint32_t y = vp_de[0x164 / 4], y2 = vp_de[0x168 / 4];
        uint32_t c = vp_de[0x16c / 4], c2 = vp_de[0x170 / 4];
        uint32_t size = vp_de[0x17c / 4];
        uint32_t winx = vp_de[0x180 / 4], winy = vp_de[0x184 / 4];
        int saved = y == PLANE_PHYS + PLANE_Y(0) && y2 == y &&
                    c == PLANE_PHYS + PLANE_C(0) && c2 == c &&
                    size == (PH << 16 | PW) && winx == SW - 1 && winy == SH - 1;
        FILE *bl = fopen("/run/lux-boot.log", "a");

        if (saved)
          soft_inherit(pmem + PLANE_Y(0), pmem + PLANE_C(0));
        if (bl) {
          fprintf(bl,
                  "plane at start: ctrl %08x y %08x src %08x win x %08x y %08x"
                  " scale %08x %08x y2 %08x c %08x c2 %08x inherited=%d\n",
                  vp_de[0x190 / 4], y, size, winx, winy, vp_de[0x110 / 4],
                  vp_de[0x114 / 4], y2, c, c2, saved);
          fclose(bl);
        }
      }
      vc_stop();
      memcpy(pmem, vplane_coef, sizeof(vplane_coef));
      if (vp_coef_sharp_on())	/* 640x360 (or 320x180) to the panel: the taps for that ratio */
        vp_coef_scaler(pmem, PW >> plane_small, PH >> plane_small, SW, SH, 2);
      plane_ok = 1;
    }
  }
  if (want_plane && !plane_ok)
    fprintf(stderr, "luxmenu: video plane not available (%s); graphics-only\n",
            strerror(errno));
  gfx_plane = plane_ok;
  fprintf(stderr, "luxmenu: %s, %s framebuffer, VT %d%s\n",
          plane_ok ? "plane mode" : "graphics-only",
          cached ? "cached" : "uncached", our_vt,
          vt_process ? " (VT_PROCESS)" : "");
  return 0;
}

void disp_plane_off(void) {
  if (plane_shown) {
    vp_off();
    plane_shown = 0;
  }
}

void disp_plane_on(void) {
  if (plane_ok && fg && plane_cur >= 0 && !plane_shown) {
    vp_show(PLANE_PHYS + PLANE_Y(plane_cur), PLANE_PHYS + PLANE_C(plane_cur),
            PLANE_PHYS, PW >> plane_small, PH >> plane_small, 0, 0, SW, SH);
    plane_shown = 1;
  }
}

/* ---------------------------------------------------------------- the second
 * CPU as the writer of drift pages (interface in disp.h, the kernel in
 * clean_dev/linux_modern/vfrt/kernels_menu.c). The lease on it (libvfrt's
 * client lock) is held only while the menu is in front: a game, a player or the
 * HDMI viewer must find the second CPU free. The waits here are bounded: 2 ms
 * to see its heartbeat and up to 20 ms for HELLO when the lease is taken (once
 * per visit to the menu; 200 ms more if a client that died left a job running:
 * vfrt_claim), up to 60 ms for a page in flight when it is given back; a page
 * is otherwise only polled. */
static struct {
  struct vfrt v;
  int state; /* 0 closed, 1 open (lease held), -2 this firmware has no such kernel */
  int page;  /* the page it is writing, -1: none */
  int lost;  /* 1: gave up on that page; it stays reserved until the job ends */
  uint32_t ticket, t_start, retry_at;
} scpu = {.page = -1};

static uint32_t scpu_ms(void) { return (uint32_t)(now_us64() / 1000); }

static void scpu_unreserve(void) {
  scpu.page = -1;
  scpu.lost = 0;
  vfrt_flock(scpu.v.ringfd, LOCK_UN);
}

/* give the second CPU back (an app starts, another VT comes to the front, the
 * menu ends); a page in flight gets 60 ms to finish, then it is abandoned (the
 * next client waits for the ring to drain: vfrt_claim) */
static void scpu_drop(void) {
  if (scpu.state != 1)
    return;
  for (int i = 0; scpu.page >= 0 && !vfrt_done(&scpu.v, scpu.ticket) && i < 60;
       i++)
    vfrt_msleep(1);
  vfrt_close(&scpu.v);
  scpu.state = 0;
  scpu.page = -1;
  scpu.lost = 0;
  scpu.retry_at = scpu_ms() + 2000;
}

int disp_scpu_open(uint8_t **base, struct vfrt_menu_light **light) {
  uint32_t now = scpu_ms();

  if (scpu.state == 1 && !scpu.lost && (int32_t)(now - scpu.retry_at) >= 0) {
    *base = (uint8_t *)scpu.v.app + (VFRT_MENU_BASE - VFRT_APP_PHYS);
    *light = (struct vfrt_menu_light *)((uint8_t *)scpu.v.app +
                                        (VFRT_MENU_LIGHT - VFRT_APP_PHYS));
    return 0;
  }
  if (scpu.state || (int32_t)(now - scpu.retry_at) < 0 || !plane_ok || !fg ||
      plane_pages < PLANE_CPU_PAGES || getenv("LUXMENU_NO_SCPU"))
    return -1;
  scpu.retry_at = now + 10000; /* (not there, or busy: look again in 10 s) */
  if (vfrt_open(&scpu.v) < 0 || !vfrt_ready(&scpu.v) ||
      scpu.v.sh->version != VFRT_VERSION ||
      scpu.v.ring->nkernels <= VFRT_MENU_HELLO || vfrt_claim(&scpu.v) < 0) {
    /* an image older than the menu kernels: never (until the menu starts again) */
    if (scpu.v.ring && scpu.v.sh->magic == VFRT_MAGIC && scpu.v.sh->state == 1 &&
        scpu.v.ring->nkernels <= VFRT_MENU_HELLO)
      scpu.state = -2;
    vfrt_close(&scpu.v);
    return -1;
  }
  { /* HELLO returns a constant and touches no memory; an empty slot answers ~0 */
    uint32_t t = 0, r = 0;
    int i, ok = !vfrt_flock(scpu.v.ringfd, LOCK_EX | LOCK_NB) &&
                scpu.v.ring->head == scpu.v.ring->tail;

    if (ok) {
      t = vfrt_submit(&scpu.v, VFRT_MENU_HELLO, NULL);
      for (i = 0; !vfrt_done(&scpu.v, t) && i < 40; i++)
        usleep(500);
      ok = vfrt_done(&scpu.v, t);
      if (ok)
        r = scpu.v.ring->job[t % VFRT_JOBS].ret;
      vfrt_flock(scpu.v.ringfd, LOCK_UN);
    }
    if (!ok || r != VFRT_MENU_ABI) {
      if (ok)
        scpu.state = -2; /* answered, and has no drift kernel */
      vfrt_close(&scpu.v);
      if (opt_verbose)
        fprintf(stderr, "luxmenu: second CPU: %s\n",
                ok ? "its firmware has no menu drift kernel" : "no answer");
      return -1;
    }
  }
  scpu.state = 1;
  scpu.page = -1;
  scpu.lost = 0;
  scpu.retry_at = now;
  if (opt_verbose)
    fprintf(stderr, "luxmenu: second CPU writes the drift pages\n");
  return disp_scpu_open(base, light);
}

int disp_scpu_start(int k) {
  uint32_t r;

  if (scpu.state != 1 || scpu.page >= 0 || k < 0 || k >= PLANE_PAGES ||
      vfrt_flock(scpu.v.ringfd, LOCK_EX | LOCK_NB) < 0)
    return -1;
  if (scpu.v.ring->head != scpu.v.ring->tail) { /* somebody's job is running */
    vfrt_flock(scpu.v.ringfd, LOCK_UN);
    return -1;
  }
  for (r = 0; r < PH; r += 40) { /* nine bands of about 2 ms */
    uint32_t a[6] = {VFRT_MENU_BASE,  r | 40u << 10, VFRT_MENU_LIGHT, 0, 0,
                     PLANE_PHYS + PLANE_Y(k)};

    scpu.ticket = vfrt_submit(&scpu.v, VFRT_MENU_DRIFT, a);
  }
  scpu.page = k;
  scpu.t_start = scpu_ms();
  return 0;
}

int disp_scpu_poll(void) {
  if (scpu.state != 1 || scpu.page < 0)
    return -1;
  if (vfrt_done(&scpu.v, scpu.ticket)) {
    int ok = !scpu.lost;

    for (uint32_t i = 0; i < PH / 40; i++) /* every band answers with its rows */
      ok &= scpu.v.ring->job[(scpu.ticket - i) % VFRT_JOBS].ret == 40;
    scpu_unreserve();
    return ok ? 1 : -1;
  }
  if (!scpu.lost && scpu_ms() - scpu.t_start > 250) {
    scpu.lost = 1; /* no answer: the caller goes on without it */
    scpu.retry_at = scpu_ms() + 30000;
    if (opt_verbose)
      fprintf(stderr, "luxmenu: second CPU: a drift page took over 250 ms\n");
    return -1;
  }
  return scpu.lost ? -1 : 0;
}

/* The display may still be scanning the old page while the shadow registers
 * hold the next one. A third page lets composition proceed across that edge;
 * the fourth is in the rotation only while the second CPU has the lease. */
int disp_plane_begin(void) {
  if (!plane_ok || !fg)
    return -1;
  if (scpu.lost)
    disp_scpu_poll(); /* (frees the page once the late job has ended) */
  uint32_t y = vp_active_y(), c = VP_RD(0x96c);
  int n = plane_pages + (scpu.state == 1 && plane_pages == PLANE_CPU_PAGES);
  for (int i = 1; i <= n; i++) {
    int k = (plane_cur + i) % n;
    if (k != plane_cur && k != scpu.page && y != PLANE_PHYS + PLANE_Y(k) &&
        c != PLANE_PHYS + PLANE_C(k))
      return k;
  }
  return -1;
}

void disp_plane_y(int k, int r, int mb0, int mb1, const uint8_t *src) {
  plane_put_y(pmem + PLANE_Y(k), r, mb0, mb1, src);
}
void disp_plane_c(int k, int r, int mb0, int mb1, const uint8_t *u,
                  const uint8_t *v) {
  plane_put_c(pmem + PLANE_C(k), r, mb0, mb1, u, v);
}
void disp_plane_y_drift(int k, int r, int mb0, int mb1, const uint8_t *src,
                        const uint32_t *f, uint32_t d) {
  plane_put_y_drift(pmem + PLANE_Y(k), r, mb0, mb1, src, f, d);
}
void disp_plane_c_drift(int k, int r, int mb0, int mb1, const uint8_t *u,
                        const uint8_t *v, const uint32_t *const f[4],
                        uint32_t d) {
  plane_put_c_drift(pmem + PLANE_C(k), r, mb0, mb1, u, v, f, d);
}

static void submit_plane(int k, int small) {
  __sync_synchronize();
  plane_cur = k;
  if (small != plane_small) {
    plane_shown = 0;
    if (vp_coef_sharp_on())
      vp_coef_scaler(pmem, PW >> small, PH >> small, SW, SH, 2);
  }
  plane_small = small;
  if (!plane_shown)
    disp_plane_on();
  else
    vp_flip(PLANE_PHYS + PLANE_Y(k), PLANE_PHYS + PLANE_C(k));
}

void disp_plane_end(int k) { submit_plane(k, 0); }

int disp_fold_supported(void) { return plane_ok && fg; }

/* The warped plate contains only defocused light. Send its sample grid to
 * the display scaler directly. The separate text and lens stay at 1280x720. */
int disp_fold_page(const uint8_t *y, const uint8_t *u, const uint8_t *v,
                   unsigned shift) {
  if (shift != 1 && shift != 2)
    return 0;
  const unsigned width = PW >> shift, height = PH >> shift, mb = vp_wmb(width);
  int k = disp_plane_begin();
  if (k < 0)
    return 0;
  uint8_t *yp = pmem + PLANE_Y(k), *cp = pmem + PLANE_C(k);
  for (unsigned row = 0; row < height; row++)
    vp_put_y_row(yp, mb, height - 1 - row, y + row * width, 0);
  for (unsigned row = 0; row < height / 2; row++)
    vp_put_c_row(cp, mb, height / 2 - 1 - row, u + row * width / 2,
                 v + row * width / 2, 0);
  plane_bytes += width * height * 3 / 2;
  submit_plane(k, (int)shift);
  return 1;
}

/* ---------------------------------------------------------------- frame pacing
 * The fb driver's FBIO_WAITFORVSYNC only times out (its vblank comes from the
 * disabled AVP core). The display engine itself exposes both the progressive
 * frame toggle (VOUT+0x004 bit 19, flipping at line 1) and the live scanline
 * counter (VOUT+0x008[27:16], 0..vtotal-1; active page latches at line 17,
 * active scanout starts at line 21; panel ~63.85 Hz = 15661 us). Using the live
 * scanline lets us sleep accurately right up to line 1 without timer-slack
 * overshoot, even on the very first frame after waking from idle. */
#define FRAME_US 15661
static uint64_t vs_last;
static int vs_bit = -1;
static unsigned vs_period = FRAME_US;

static inline int frame_bit(void) { return (int)(vp_de[0x004 / 4] >> 19) & 1; }
static inline unsigned vout_line(void) {
  return (vp_de[0x008 / 4] >> 16) & 0xfffu;
}
static inline unsigned vout_vtotal(void) {
  unsigned vt = (vp_de[0x00c / 4] >> 16) & 0xfffu;
  return vt >= 500 && vt <= 2500 ? vt : 760u;
}

static void vblank_commit_hw(void) {
  picture_flush_vblank();
  geometry_flush_vblank();
}

int disp_frame_wait(const int *fds, int n) {
  struct pollfd pf[24];
  uint64_t now = now_us64(), start = now;
  int i, b;

  for (i = 0; i < n && i < 24; i++) {
    pf[i].fd = fds[i];
    pf[i].events = POLLIN;
  }
  n = n < 24 ? n : 24;
  if (!vp_de) {
    uint64_t next = vs_last + vs_period;
    if (now - vs_last > 3 * (uint64_t)FRAME_US)
      next = now + FRAME_US;
    int ms = next > now ? (int)((next - now + 999) / 1000) : 0;

    vs_last = next;
    edge_us = next;
    have_edge_ts = 1;
    return poll(pf, (nfds_t)n, ms) > 0;
  }
  unsigned vtotal = vout_vtotal();
  b = frame_bit();
  /* If the preceding frame already crossed the line-1 edge (within a recent
   * paced sequence), recover the true edge timestamp from the current scanline
   * and return immediately. */
  if (vs_bit >= 0 && now - vs_last < 3 * (uint64_t)vs_period &&
      (b != vs_bit || now - vs_last >= 2 * (uint64_t)vs_period + 1200)) {
    unsigned line = vout_line();
    unsigned since = line >= 1 && line < vtotal ? line - 1 : 0;
    uint64_t est = now - (uint64_t)since * vs_period / vtotal;
    vs_last = est;
    edge_us = est;
    have_edge_ts = 1;
    vs_bit = b;
    vblank_commit_hw();
    return 0;
  }
  int near = 0;
  while (frame_bit() == b && now_us64() - start < 2 * (uint64_t)FRAME_US) {
    unsigned line = vout_line();
    if (frame_bit() != b)
      break;
    if (!near && (line < 2 || line >= vtotal)) {
      usleep(60);
      continue;
    }
    unsigned rem = (line >= 1 && line < vtotal) ? (vtotal - line + 1) : 1;
    uint32_t rem_us = (uint32_t)((uint64_t)rem * vs_period / vtotal);

    if (!near && rem_us > 1400) {
      uint32_t nap = rem_us - 1000;
      struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)nap * 1000L};
      int r = ppoll(pf, (nfds_t)n, &ts, NULL);
      if (r > 0) {
        if (input_pending() || disp_poll_vt_pending()) {
          have_edge_ts = 0;
          return 1;
        }
        for (i = 0; i < n; i++)
          if (pf[i].revents && !input_is_dev(pf[i].fd)) {
            have_edge_ts = 0;
            return 1;
          }
      }
    } else {
      /* Once within ~1.4 ms of line 1, never re-enter ppoll: vout_line() can
       * advance to line 1 slightly before bit 19 toggles, which would otherwise
       * compute rem = vtotal and sleep an entire extra 14.6 ms frame. */
      near = 1;
      if (line >= vtotal - 80 && line < vtotal && rem_us > 140)
        usleep(80);
      else
        __asm__ __volatile__("" ::: "memory");
    }
  }
  vs_bit = frame_bit();
  now = now_us64();
  {
    unsigned line = vout_line();
    unsigned since = line >= 1 && line < vtotal / 2 ? line - 1 : 0;
    uint64_t est = now - (uint64_t)since * vs_period / vtotal;
    uint64_t period = est - vs_last;
    if (vs_bit != b && period >= 14000 && period <= 18500)
      vs_period = (unsigned)((vs_period * 7 + (unsigned)period + 4) / 8);
    vs_last = est;
    edge_us = est;
  }
  have_edge_ts = 1;
  vblank_commit_hw();
  return 0;
}

void disp_boot_overlay(int alpha, int force) {
  size_t lo, hi;

  if (fg && fbm != MAP_FAILED) {
    present_boot_overlay(fbm, alpha, force, &lo, &hi);
    if (hi > lo)
      flush((uint8_t *)fbm + lo, hi - lo);
  }
}

static int defer_present;
static rect def_rects[48];
static int n_def_rects;

static void def_add(rect r) {
  for (int i = 0; i < n_def_rects; i++) {
    rect *e = &def_rects[i];
    if (r.x0 >= e->x0 && r.y0 >= e->y0 && r.x1 <= e->x1 && r.y1 <= e->y1)
      return;
    if (e->x0 >= r.x0 && e->y0 >= r.y0 && e->x1 <= r.x1 && e->y1 <= r.y1) {
      *e = r;
      return;
    }
  }
  if (n_def_rects < 48) {
    def_rects[n_def_rects++] = r;
    return;
  }
  rect *last = &def_rects[47];
  if (r.x0 < last->x0)
    last->x0 = r.x0;
  if (r.y0 < last->y0)
    last->y0 = r.y0;
  if (r.x1 > last->x1)
    last->x1 = r.x1;
  if (r.y1 > last->y1)
    last->y1 = r.y1;
}

void disp_defer_present(int on) {
  defer_present = on;
  if (!on && n_def_rects)
    disp_flush_present();
}

int disp_has_pending_present(void) { return n_def_rects > 0; }

void disp_flush_present(void) {
  size_t lo, hi;

  if (!n_def_rects)
    return;
  if (!fg || fbm == MAP_FAILED) {
    n_def_rects = 0;
    return;
  }
  present_rects_list(fbm, def_rects, n_def_rects, &lo, &hi);
  if (hi > lo)
    flush((uint8_t *)fbm + lo, hi - lo);
  n_def_rects = 0;
}

void disp_present(void) {
  size_t lo, hi;

  if (!fg || fbm == MAP_FAILED || !dirty_count())
    return;
  if (defer_present) {
    const rect *D = dirty_rects();
    int n = dirty_count();
    for (int i = 0; i < n; i++)
      def_add(D[i]);
    return;
  }
  present_rects_list(fbm, dirty_rects(), dirty_count(), &lo, &hi);
  if (hi > lo)
    flush((uint8_t *)fbm + lo, hi - lo);
}

static void fb_clear(void) {
  n_def_rects = 0;
  memset(fbm, 0, (size_t)SW * SH * 4);
  flush(fbm, (size_t)SW * SH * 4);
  present_cleared();
}

/* HDMI owns the video plane while its source selector uses only the ARGB layer.
 */
void disp_hdmi_overlay(int visible) {
  if (vp_de && fg)
    vp_graphics(visible);
}

/* ---- Overlays over an app on the second graphics layer (GMA-F) -------------------
 * The display engine has two graphics layers; the kernel driver uses the first (fb0, which
 * the app owns). The drawer and the volume mark go to the second one at 1280x720, mixed by
 * the hardware above the app's picture: they stay sharp whatever mode the app chose, and a
 * running app cannot draw over them. The layer's block header is a copy of fb0's header
 * taken while the menu still had the screen (same format and picture settings).
 * Memory: the bitmap takes the menu's own video plane pages and the unused space after them,
 * 0x04B01000-0x04E85000 (the plane is off while an app or a receiver has the screen, and the
 * menu rewrites it when it comes back; the plane's coefficient table below 0x04B01000 is
 * left alone); the header sits at 0x04F00000, below the second CPU's stage 0 (0x04F70000).
 * Until 2026-12-05 the layer lived at 0x06C00000, inside the decoders' copy area: during a
 * Miracast or DLNA stream the decoder wrote its frames there and every drawer or volume mark
 * came up in grey bands (seen on the projector). The bitmap is cleared at every start.
 * Registers: CTL 0x380, DMBA 0x384, K 0x388 under the hold bit 0x3d0 (fb0's are
 * 0x300/0x304/0x308/0x350); the mixer order 0x1e8 is changed while the layer is on. */
#include "../dma_window.h"
#define OSD_PHYS 0x04B00000u /* the start of the mapping (the plane's coefficients: not written) */
#define OSD_LEN 0x00401000u
#define OSD_BITMAP 0x1000u
#define OSD_HEADER 0x00400000u
_Static_assert(OSD_PHYS + OSD_BITMAP == PLANE_PHYS + 0x1000u, "the bitmap starts after the plane's coefficients");
_Static_assert(OSD_PHYS + OSD_BITMAP + 1280u * 720u * 4u <= OSD_PHYS + OSD_HEADER, "bitmap below the header");
_Static_assert(OSD_PHYS + OSD_LEN <= 0x04F70000u, "clear of the second CPU's stage 0");
static struct {
  uint32_t tmpl[160];
  int have_tmpl, on, fd;
  uint32_t order; /* the mixer order found when the layer was switched on */
  uint8_t *mem;
  rect shown[2];
  int vis[2];
} osd = {.fd = -1};

static void osd_reg(uint32_t off, uint32_t v) {
  vp_de[0x3d0 / 4] |= 1u;
  vp_de[off / 4] = v;
  vp_de[0x3d0 / 4] &= ~1u;
}

/* fb0's block header while the menu owns it: 1280x720 ARGB8888, not scaled */
static void osd_capture(void) {
  if (!vp_de || memfd < 0)
    return;
  uint32_t phys = vp_de[0x304 / 4] & 0x0fffffffu;
  uint8_t *m = mmap(NULL, 0x2000, PROT_READ, MAP_SHARED, memfd, phys & ~0xfffu);
  if (m == MAP_FAILED)
    return;
  const uint32_t *h = (const uint32_t *)(m + (phys & 0xfffu));
  if ((h[4] & 0xfff) == SW && ((h[4] >> 16) & 0xfff) == SH &&
      ((h[5] >> 16) & 0x3fff) == SW * 4 && !(h[0] & 4u)) {
    memcpy(osd.tmpl, h, sizeof(osd.tmpl));
    osd.have_tmpl = 1;
  }
  munmap(m, 0x2000);
}

static void osd_flush(void) {
#if defined(__mips__)
  cacheflush(osd.mem + OSD_BITMAP, (size_t)SW * SH * 4, DCACHE);
  cacheflush(osd.mem + OSD_HEADER, 0x1000, DCACHE);
#endif
}

static int osd_begin(void) {
  if (!osd.have_tmpl || !vp_de || getenv("LUXMENU_NO_OSD_LAYER") ||
      (vp_de[0x380 / 4] & 1u) ||
      !lux_dma_window_free(OSD_PHYS, OSD_PHYS + OSD_LEN))
    return -1;
  if (osd.fd < 0) /* without O_SYNC: a cached mapping, written back by osd_flush() */
    osd.fd = open("/dev/mem", O_RDWR | O_CLOEXEC);
  if (osd.fd < 0)
    return -1;
  osd.mem = mmap(NULL, OSD_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, osd.fd, OSD_PHYS);
  if (osd.mem == MAP_FAILED) {
    osd.mem = NULL;
    return -1;
  }
  uint32_t *hdr = (uint32_t *)(osd.mem + OSD_HEADER);
  memcpy(hdr, osd.tmpl, sizeof(osd.tmpl));
  hdr[0] |= 1u; /* the only block */
  hdr[6] = 0;
  hdr[7] = (osd.tmpl[7] & 0xf0000000u) | (OSD_PHYS + OSD_BITMAP);
  /* always from transparent: these pages held the menu's plane (or anything) since last time */
  memset(osd.mem + OSD_BITMAP, 0, (size_t)SW * SH * 4);
  osd_flush();
  osd.vis[0] = osd.vis[1] = osd.on = 0;
  return 0;
}

static void osd_area(int slot, rect box, int show) {
  uint32_t *bitmap = (uint32_t *)(osd.mem + OSD_BITMAP);
  if (osd.vis[slot] && (!show || memcmp(&osd.shown[slot], &box, sizeof(box)))) {
    rect old = osd.shown[slot];
    for (int y = old.y0; y < old.y1; y++)
      memset(bitmap + (size_t)(SH - 1 - y) * SW + old.x0, 0, (size_t)(old.x1 - old.x0) * 4);
    osd.vis[slot] = 0;
  }
  if (!show)
    return;
  for (int y = box.y0; y < box.y1; y++) /* rows bottom-up, as in fb0 */
    memcpy(bitmap + (size_t)(SH - 1 - y) * SW + box.x0, cv + (size_t)y * SW + box.x0,
           (size_t)(box.x1 - box.x0) * 4);
  osd.shown[slot] = box;
  osd.vis[slot] = 1;
}

static void osd_compose(int pane, int hud, int full) {
  static const rect areas[] = {{738, 0, SW, SH}, {40, 574, 502, 658}};
  osd_area(0, full ? (rect){0, 0, SW, SH} : areas[0], pane != 0);
  osd_area(1, areas[1], hud && !full);
  osd_flush();
  int want = osd.vis[0] || osd.vis[1];
  if (want && !osd.on) {
    /* Mixer order 0x1e8, larger = nearer the viewer: bits 1:0 the video plane, 5:4 this
     * layer, 9:8 fb0's layer. The reset value 0x3210 puts this layer UNDER fb0 (seen on the
     * projector: visible only through the menu's transparent pixels). 0x3120 = video plane,
     * fb0, this layer. */
    osd.order = vp_de[0x1e8 / 4];
    vp_de[0x1e8 / 4] = (osd.order & ~0x0ff0u) | 0x0120u;
    osd_reg(0x388, vp_de[0x308 / 4]);
    osd_reg(0x384, (vp_de[0x304 / 4] & 0xf0000000u) | (OSD_PHYS + OSD_HEADER));
    osd_reg(0x380, vp_de[0x300 / 4] | 1u);
  } else if (!want && osd.on) {
    osd_reg(0x380, vp_de[0x380 / 4] & ~1u);
    vp_de[0x1e8 / 4] = osd.order;
  }
  osd.on = want;
}

static void osd_end(void) {
  osd_compose(0, 0, 0);
  munmap(osd.mem, OSD_LEN);
  osd.mem = NULL;
}

int disp_app_layered(void) { return osd.mem != NULL; }

/* Without the second layer (LUXMENU_NO_OSD_LAYER, or the layer is not available):
 * apps may own fb0 in RGB565 or ARGB8888. Keep only the two OSD rectangles,
 * at the app's actual resolution. Never restore over a later app frame. */
struct overlay_patch {
  rect box;
  uint32_t *under, *last;
  int valid;
};
static struct {
  struct fb_var_screeninfo v;
  struct fb_fix_screeninfo f;
  size_t size;
  uint8_t *pixels;
  struct overlay_patch patches[2];
  int hidden, full;
} overlay;

static int same_surface(void) {
  struct fb_var_screeninfo v;
  return !ioctl(fbfd, FBIOGET_VSCREENINFO, &v) && v.xres == overlay.v.xres &&
         v.yres == overlay.v.yres && v.xoffset == overlay.v.xoffset &&
         v.yoffset == overlay.v.yoffset &&
         v.bits_per_pixel == overlay.v.bits_per_pixel;
}

int disp_app_begin(void) {
  struct fb_var_screeninfo *v = &overlay.v;
  if (!osd_begin())
    return 0;
  struct fb_fix_screeninfo *f = &overlay.f;
  if (ioctl(fbfd, FBIOGET_VSCREENINFO, v) ||
      ioctl(fbfd, FBIOGET_FSCREENINFO, f) || !v->xres || !v->yres ||
      v->xres > SW || v->yres > SH || v->xoffset || v->yoffset ||
      (v->bits_per_pixel != 16 && v->bits_per_pixel != 32) ||
      f->line_length < v->xres * (v->bits_per_pixel / 8))
    return -1;
  if ((v->bits_per_pixel == 16 &&
       (v->red.offset != 11 || v->green.offset != 5 || v->blue.offset)) ||
      (v->bits_per_pixel == 32 &&
       (v->red.offset != 16 || v->green.offset != 8 || v->blue.offset)))
    return -1;
  overlay.size = (size_t)f->line_length * v->yres;
  if (overlay.size > f->smem_len)
    return -1;
  overlay.hidden = vp_de && !(vp_de[0x300 / 4] & 1);
  ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);
  overlay.pixels =
      mmap(NULL, overlay.size, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
  if (overlay.pixels == MAP_FAILED) {
    overlay.pixels = NULL;
    return -1;
  }
  return 0;
}

static uint32_t mix_app_pixel(uint32_t under, uint32_t over, int bits) {
  uint32_t a = over >> 24, inv = 255 - a, r, g, b, alpha = 255;
  if (!a)
    return under;
  if (bits == 16) {
    r = (under >> 11) * 255 / 31;
    g = (under >> 5 & 63) * 255 / 63;
    b = (under & 31) * 255 / 31;
  } else {
    r = under >> 16 & 255;
    g = under >> 8 & 255;
    b = under & 255;
    alpha = under >> 24;
  }
  r = (over >> 16 & 255) + (r * alpha * inv + 32512) / 65025;
  g = (over >> 8 & 255) + (g * alpha * inv + 32512) / 65025;
  b = (over & 255) + (b * alpha * inv + 32512) / 65025;
  if (bits == 16)
    return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3);
  alpha = a + (alpha * inv + 127) / 255;
  if (alpha < 255) {
    r = (r * 255 + alpha / 2) / alpha;
    g = (g * 255 + alpha / 2) / alpha;
    b = (b * 255 + alpha / 2) / alpha;
  }
  return alpha << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 |
         (b > 255 ? 255 : b);
}

static void patch_pixels(struct overlay_patch *p, rect box, int show) {
  struct fb_var_screeninfo *v = &overlay.v;
  int bits = v->bits_per_pixel;
  for (int y = box.y0; y < box.y1; y++) {
    size_t i =
        (size_t)(y - p->box.y0) * (p->box.x1 - p->box.x0) + box.x0 - p->box.x0;
    uint8_t *line = overlay.pixels + (v->yres - 1 - y) * overlay.f.line_length;
    uint32_t *src = cv + (size_t)(y * SH / v->yres) * SW;
    for (int x = box.x0; x < box.x1; x++, i++) {
      uint32_t cur = bits == 16 ? ((uint16_t *)line)[x] : ((uint32_t *)line)[x];
      if (!p->valid || cur != p->last[i])
        p->under[i] = cur;
      uint32_t over = src[x * SW / v->xres];
      uint32_t out = p->under[i];
      if (show && (over >> 24) == 255)
        out = bits == 32 ? over
                         : ((over >> 8) & 0xf800) | ((over >> 5) & 0x7e0) |
                               ((over >> 3) & 31);
      else if (show)
        out = mix_app_pixel(out, over, bits);
      if (cur != out) {
        if (bits == 16)
          ((uint16_t *)line)[x] = (uint16_t)out;
        else
          ((uint32_t *)line)[x] = out;
      }
      p->last[i] = out;
    }
  }
}

static void app_patch(int slot, int show) {
  static const rect areas[] = {{738, 0, SW, SH}, {40, 574, 502, 658}};
  struct overlay_patch *p = &overlay.patches[slot];
  struct fb_var_screeninfo *v = &overlay.v;
  if (!p->under) {
    if (!show)
      return;
    rect b = slot == 0 && overlay.full ? (rect){0, 0, SW, SH} : areas[slot];
    p->box = (rect){b.x0 * (int)v->xres / SW, b.y0 * (int)v->yres / SH,
                    (b.x1 * (int)v->xres + SW - 1) / SW,
                    (b.y1 * (int)v->yres + SH - 1) / SH};
    size_t count = (size_t)(p->box.x1 - p->box.x0) * (p->box.y1 - p->box.y0);
    p->under = malloc(count * 2 * sizeof(uint32_t));
    if (!p->under)
      return;
    p->last = p->under + count;
  }
  if (show && slot == 0 && overlay.full && p->valid) {
    rect changes[48];
    int n = dirty_save(changes);
    for (int k = 0; k < n; k++) {
      rect b = changes[k];
      rect region = {b.x0 * (int)v->xres / SW, b.y0 * (int)v->yres / SH,
                     (b.x1 * (int)v->xres + SW - 1) / SW,
                     (b.y1 * (int)v->yres + SH - 1) / SH};
      patch_pixels(p, region, 1);
    }
  } else
    patch_pixels(p, p->box, show);
  p->valid = 1;
  if (!show) {
    free(p->under);
    *p = (struct overlay_patch){0};
  }
}

int disp_app_full(int enable) {
  if (enable == overlay.full)
    return 0;
  if (osd.mem) {
    osd_compose(0, 0, 0);
    overlay.full = enable;
    return 0;
  }
  if (!overlay.pixels || !same_surface())
    return -1;
  /* Remove both overlays before changing their bounds. The full canvas
   * includes the HUD, so there is only one owner for overlapping pixels. */
  app_patch(1, 0);
  app_patch(0, 0);
  overlay.full = enable;
  if (enable) {
    struct overlay_patch *p = &overlay.patches[0];
    size_t count = (size_t)overlay.v.xres * overlay.v.yres;
    p->under = malloc(count * 2 * sizeof(*p->under));
    if (!p->under) {
      overlay.full = 0;
      return -1;
    }
    p->box = (rect){0, 0, (int)overlay.v.xres, (int)overlay.v.yres};
    p->last = p->under + count;
  }
  return 0;
}

void disp_app_compose(int pane, int hud) {
  if (osd.mem) {
    osd_compose(pane, hud, overlay.full);
    return;
  }
  if (!overlay.pixels || !same_surface())
    return;
  app_patch(0, pane);
  if (!overlay.full)
    app_patch(1, hud);
  if (overlay.hidden && vp_de)
    vp_graphics(1);
}

void disp_app_end(void) {
  if (osd.mem) {
    osd_end();
    overlay.full = 0;
    return;
  }
  if (!overlay.pixels)
    return;
  if (same_surface()) {
    if (overlay.hidden && vp_de)
      vp_graphics(0);
    app_patch(0, 0);
    app_patch(1, 0);
  }
  for (int i = 0; i < 2; i++) {
    free(overlay.patches[i].under);
    overlay.patches[i] = (struct overlay_patch){0};
  }
  munmap(overlay.pixels, overlay.size);
  overlay.pixels = NULL;
  overlay.full = 0;
}

int disp_release(void) {
  osd_capture(); /* fb0 is still the menu's: its block header is the second layer's template */
  defer_present = 0;
  n_def_rects = 0;
  scpu_drop(); /* the app may want the second CPU */
  disp_plane_off();
  fb_clear();
  return 0;
}

/* after an app has ended (apps.c: its process is reaped), however it ended */
void disp_console_reset(void) {
  if (our_vt != 1)
    console_unstick(1);
  if (prev_vt != 1 && prev_vt != our_vt)
    console_unstick(prev_vt);
}

int disp_reclaim(void) {
  fb_mode();
  if (ttyfd >= 0)
    ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
  fb_clear();
  if (vp_de)
    vp_graphics(1); /* restore fb0 layer if HDMI/cast or panel_finish disabled it */
  if (plane_ok)
    vc_stop();
  soft_force(); /* the plane is rewritten at the next frame */
  return 0;
}

int disp_console(int on) {
  if (our_vt) {
    if (on) {
      scpu_drop();
      disp_plane_off();
      ioctl(ttyfd, VT_ACTIVATE, prev_vt != our_vt ? prev_vt : 1);
    } else {
      ioctl(ttyfd, VT_ACTIVATE, our_vt);
    }
    return 0;
  }
  if (on) { /* no VT of our own: hand tty1 back to the text console */
    scpu_drop();
    disp_plane_off();
    fb_clear();
    ioctl(ttyfd, KDSETMODE, KD_TEXT);
    fg = 0;
    disp_memlock(0);
  } else {
    ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
    fg = 1;
    disp_memlock(1);
    disp_reclaim();
    return 1;
  }
  return 0;
}

int disp_poll_vt(void) {
  if (sig_rel) {
    sig_rel = 0;
    if (!our_vt)
      return 0;
    scpu_drop();
    disp_plane_off(); /* the console's background is transparent */
    fg = 0;
    ioctl(ttyfd, VT_RELDISP, 1);
    disp_memlock(0); /* in the background it may swap like anything else */
    return -1;
  }
  if (sig_acq) {
    sig_acq = 0;
    if (our_vt)
      ioctl(ttyfd, VT_RELDISP, VT_ACKACQ);
    else
      ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
    fg = 1;
    disp_memlock(1);
    disp_reclaim();
    return 1;
  }
  return 0;
}

int disp_foreground(void) { return fg; }

/* The system swaps (zram, then the stick): an idle menu's canvas and decoded
 * stills get pushed out, and the first key after a while waits for them to come
 * back. lock=1 keeps the menu's ~14 MiB in RAM while it is in front; for an app
 * they are unlocked (and mostly freed), behind another VT they may swap like
 * anything else. Off by default: RAM is tight (60 MiB), and a program started
 * over SSH while the menu is in front would find 14 MiB it cannot have. */
int opt_lock;
static int locked;

void disp_memlock(int on) {
  if (!on && locked) {
    munlockall();
    locked = 0;
  } else if (on && opt_lock && !locked) {
    if (!mlockall(MCL_CURRENT | MCL_FUTURE))
      locked = 1;
    else if (opt_verbose)
      perror("luxmenu: mlockall");
  }
}

/* A crash must not leave the plane on (it would shine through the console's
 * transparent background) nor the screen in graphics mode: undo both, then die
 * as intended. Only register writes and ioctl() here (async-signal-safe). */
static void on_fatal(int sig) {
  struct vt_mode m;

  if (plane_shown && vp_de && (void *)vp_de != MAP_FAILED)
    vp_off();
  if (ttyfd >= 0) {
    memset(&m, 0, sizeof(m));
    m.mode = VT_AUTO;
    ioctl(ttyfd, VT_SETMODE, &m);
    ioctl(ttyfd, KDSETMODE, KD_TEXT);
    if (our_vt)
      ioctl(ttyfd, VT_ACTIVATE, prev_vt != our_vt ? prev_vt : 1);
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

void disp_fatal_handlers(void) {
  signal(SIGSEGV, on_fatal);
  signal(SIGBUS, on_fatal);
  signal(SIGILL, on_fatal);
  signal(SIGFPE, on_fatal);
  signal(SIGABRT, on_fatal);
}

void disp_close(void) {
  struct vt_mode m;

  if (fbfd < 0)
    return;
  scpu_drop();
  disp_plane_off();
  if (fbm != MAP_FAILED && fg)
    fb_clear();
  if (ttyfd >= 0) {
    memset(&m, 0, sizeof(m));
    m.mode = VT_AUTO;
    ioctl(ttyfd, VT_SETMODE, &m);
    ioctl(ttyfd, KDSETMODE, KD_TEXT);
    if (our_vt && fg) {
      ioctl(ttyfd, VT_ACTIVATE, prev_vt != our_vt ? prev_vt : 1);
      ioctl(ttyfd, VT_WAITACTIVE, prev_vt != our_vt ? prev_vt : 1);
    }
    close(ttyfd);
    ttyfd = -1;
    if (our_vt) {
      int t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);

      if (t0 >= 0) {
        ioctl(t0, VT_DISALLOCATE, our_vt);
        close(t0);
      }
      unlink("/run/luxmenu.vt");
    }
  }
  close(fbfd);
  fbfd = -1;
}

void disp_shot(const char *path) { (void)path; }
