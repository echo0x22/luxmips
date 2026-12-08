#!/usr/bin/env python3
"""Run the framebuffer driver's mode check and private ioctls on hostile user values."""
import argparse
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[2] / 'worktrees/linux-7.4-rc5/drivers/video/fbdev/hc16xx-fb/hcfb.c'

PRELUDE = r'''
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t u32;
#define __user
#define check_mul_overflow(a, b, d) __builtin_mul_overflow(a, b, d)
#define fb_err(...) ((void)0)
#define SCALE_DIR_OFF 0
#define HCFBIOSET_SCALE 1
#define HCFBIOGET_SCALE_ONOFF 2
#define HCFBIOGET_ENHANCE 3
#define HCFBIOSET_ENHANCE 4
#define FBIO_WAITFORVSYNC 5
#define HCFBIOSET_MMAP_CACHE 6
#define HCFBIOSET_SET_LEFTTOP_POS 7
typedef enum { HCFB_MMAP_NO_CACHE, HCFB_MMAP_CACHE } hcfb_mmap_cache_e;
typedef struct { uint16_t h_div, v_div, h_mul, v_mul; } hcfb_scale_t;
typedef struct { uint16_t left, top; } hcfb_lefttop_pos_t;
typedef struct { int brightness; } hcfb_enhance_t;
struct fb_bitfield { u32 offset, length, msb_right; };
struct fb_var_screeninfo {
    u32 xres, yres, xres_virtual, yres_virtual, xoffset, yoffset, bits_per_pixel;
    struct fb_bitfield red, green, blue, transp;
};
struct hcfb_device {
    size_t fb_len;
    int scale_dir, enhance_coef[13];
    hcfb_enhance_t enhance;
    hcfb_mmap_cache_e mmap_cache;
    uint16_t left, top;
};
struct fb_info { void *par; struct fb_var_screeninfo var; };
/* The fixture's "user space" is this one object; anything else is a wild kernel dereference. */
static hcfb_lefttop_pos_t user_pos;
static hcfb_scale_t user_scale;
static int scale_calls, user_pointer_followed;
static unsigned long copy_from_user(void *to, const void *from, unsigned long n) { memcpy(to, from, n); return 0; }
static unsigned long copy_to_user(void *to, const void *from, unsigned long n) { memcpy(to, from, n); return 0; }
static void generate_enhance_coef(int *c, hcfb_enhance_t *e) { (void)c; (void)e; }
static int gma_dmba_update(struct hcfb_device *d) { (void)d; return 0; }
static int hcfb_waitforvblank(struct hcfb_device *d) { (void)d; return 0; }
static void hcfb_set_left_top(struct fb_info *info, hcfb_lefttop_pos_t *pos)
{
    struct hcfb_device *d = info->par;
    if (pos == &user_pos) user_pointer_followed = 1;
    d->left = pos->left; d->top = pos->top;
}
/* The driver's arithmetic on the four values (hcfb_set_scale and hcfb_update). */
static void hcfb_set_scale(struct fb_info *info, hcfb_scale_t *s)
{
    volatile u32 h_div = s->h_div, v_div = s->v_div, h_mul = s->h_mul, v_mul = s->v_mul, sink;
    (void)info;
    if (h_mul == h_div) h_mul = h_div = 1;
    if (v_mul == v_div) v_mul = v_div = 1;
    sink = h_div * 4096 / h_mul; sink = v_div * 4096 / v_mul;
    sink = 1280 * h_mul / h_div; sink = 720 * v_mul / v_div;
    (void)sink; scale_calls++;
}
'''
CASES = r'''
static sigjmp_buf trap;
static void on_fpe(int sig) { (void)sig; siglongjmp(trap, 1); }
static int scale(struct fb_info *info, uint16_t hd, uint16_t vd, uint16_t hm, uint16_t vm)
{
    user_scale = (hcfb_scale_t){ hd, vd, hm, vm };
    if (sigsetjmp(trap, 1)) return 1000;                 /* divided by zero */
    return hcfb_ioctl(info, HCFBIOSET_SCALE, (unsigned long)&user_scale);
}
int main(void)
{
    struct hcfb_device d = { .fb_len = 0x400000 };
    struct fb_info info = { .par = &d };
    struct fb_var_screeninfo v = { .xres = 1280, .yres = 720, .xres_virtual = 1280, .yres_virtual = 720,
                                   .bits_per_pixel = 32, .transp.length = 8 };
    signal(SIGFPE, on_fpe);
    assert(!hcfb_check_var(&v, &info));                  /* the panel mode */
    v.yres_virtual = 1456;                               /* 1280x1456x4 = 7.1 MiB > 4 MiB */
    assert(hcfb_check_var(&v, &info));
    v.xres_virtual = v.yres_virtual = 32768;             /* x4 wraps to 0 bytes */
    assert(hcfb_check_var(&v, &info));
    v.xres_virtual = 1280; v.yres_virtual = 720; v.xoffset = 0xffffffffu; v.xres = 8;
    assert(hcfb_check_var(&v, &info));                   /* xoffset + xres wraps to 7 */
    v.xoffset = 0; v.xres = 1280; v.yoffset = 0xfffffff0u; v.yres = 720;
    assert(hcfb_check_var(&v, &info));
    v.yoffset = 0; v.bits_per_pixel = 16; v.green.length = 6;
    assert(!hcfb_check_var(&v, &info));                  /* smaller formats still fit */
    d.fb_len = 0; v.bits_per_pixel = 32; v.yres_virtual = 1456;
    assert(!hcfb_check_var(&v, &info));                  /* probe: nothing allocated yet */

    assert(scale(&info, 1280, 720, 1280, 720) == 0 && scale_calls == 1);
    assert(scale(&info, 640, 360, 1280, 720) == 0 && scale_calls == 2);
    assert(scale(&info, 0, 0, 0, 0) == 0 && scale_calls == 3);   /* equal pairs are 1:1 */
    assert(scale(&info, 1280, 720, 0, 720) == -EINVAL);
    assert(scale(&info, 0, 720, 1280, 720) == -EINVAL);
    assert(scale(&info, 1280, 720, 1280, 0) == -EINVAL);
    assert(scale(&info, 1280, 0, 1280, 720) == -EINVAL && scale_calls == 3);

    user_pos = (hcfb_lefttop_pos_t){ 40, 30 };
    assert(!hcfb_ioctl(&info, HCFBIOSET_SET_LEFTTOP_POS, (unsigned long)&user_pos));
    assert(d.left == 40 && d.top == 30 && !user_pointer_followed);
    puts("fb mode size wrap, offset wrap, zero scale divisors and the left/top user pointer passed");
    return 0;
}
'''


def run_test(source, compiler, qemu):
    src = source.read_text()

    def section(begin, end):
        start = src.index(begin)
        return src[start:src.index(end, start)]

    valid = section('static bool hcfb_scale_valid(', 'static void hcfb_set_scale(') \
        if 'static bool hcfb_scale_valid(' in src else ''
    text = (PRELUDE + valid + section('static int hcfb_check_var(', 'static int hcfb_set_par(')
            + section('static int hcfb_ioctl(', 'static int hcfb_open(') + CASES)
    with tempfile.TemporaryDirectory() as tmp:
        main_c = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        main_c.write_text(text)
        cmd = [compiler, '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-but-set-variable',
               '-Wno-unused-parameter']
        if qemu:
            cmd += ['-march=74kc', '-static']
        subprocess.run([*cmd, str(main_c), '-o', str(exe)], check=True)
        runner = ['qemu-mipsel-static', '-cpu', '74Kf'] if qemu else []
        subprocess.run([*runner, str(exe)], check=True)


def test_fb_user_input():
    run_test(SOURCE, 'cc', False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--qemu', action='store_true')
    args = parser.parse_args()
    run_test(args.source, args.cc, args.qemu)
