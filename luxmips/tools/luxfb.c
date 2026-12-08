/* VF320 native framebuffer diagnostic, MIPS32 Linux. Uses mmap, not fbdev write().
 * Never touches MMIO or the bootloader; nonpersistent test on /dev/fb0.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static uint32_t component(unsigned x, const struct fb_bitfield *b)
{
    if (!b->length) return 0;
    return ((uint32_t)(x >> (8u - (b->length < 8 ? b->length : 8))) & ((1u << b->length) - 1u)) << b->offset;
}

static uint32_t color(const struct fb_var_screeninfo *v, unsigned r, unsigned g, unsigned b)
{
    return component(r,&v->red) | component(g,&v->green) | component(b,&v->blue)
        | (v->transp.length ? (((1u << v->transp.length) - 1u) << v->transp.offset) : 0);
}

/* Consume raw BGRA8888 scanlines, directly from a file or stdin (no path or "-").  A
 * compressed boot asset stays ~55 KiB on flash (gzip -dc | luxfb).  Each row is
 * copied into the mmap; /dev/fb0 does not implement write().  Returns the exit status. */
static int paint_image(uint8_t *fb, const struct fb_fix_screeninfo *fix,
                       const struct fb_var_screeninfo *var, const char *path)
{
    uint8_t row[1280 * 4];
    FILE *source = stdin;
    int status = 0;
    if (var->xres != 1280 || var->yres != 720 || var->xoffset != 0 ||
        var->yoffset != 0 || var->red.offset != 16 ||
        var->green.offset != 8 || var->blue.offset != 0 ||
        var->transp.offset != 24) {
        fprintf(stderr, "image requires exact 1280x720 BGRA8888 layout\n");
        return 6;
    }
    if (path && strcmp(path, "-") != 0) {
        source = fopen(path, "rb");
        if (!source) { perror("image input"); return 7; }
    }
    for (unsigned y = 0; y < 720; ++y) {
        if (fread(row, 1, sizeof(row), source) != sizeof(row)) {
            fprintf(stderr, "incomplete BGRA image at row %u\n", y);
            status = 8;
            break;
        }
        memcpy(fb + (size_t)y * fix->line_length,row,sizeof(row));
    }
    if (!status && fgetc(source) != EOF) {
        fprintf(stderr,"BGRA image has trailing data\n");
        status = 9;
    }
    if(source != stdin) fclose(source);
    return status;
}

/* Eight vertical colour bars, or the visible area all white or all black.  Returns the exit status. */
static int paint_pattern(uint8_t *fb, const struct fb_fix_screeninfo *fix,
                         const struct fb_var_screeninfo *var, const char *mode)
{
    const unsigned red[8]={255,0,0,255,0,255,0,255};
    const unsigned green[8]={0,255,0,255,0,255,255,0};
    const unsigned blue[8]={0,0,255,255,0,0,255,255};
    uint32_t palette[8];
    int fill = -1;      /* bars: the colour follows x */
    if(!strcmp(mode,"white")) fill=3;
    else if(!strcmp(mode,"black")) fill=4;
    else if(strcmp(mode,"bars")) {
        fprintf(stderr,"mode: bars|white|black|image [file|-] [hold]\n");
        return 6;
    }
    for(unsigned i=0;i<8;i++) palette[i]=color(var,red[i],green[i],blue[i]);
    for(unsigned y=0;y<var->yres;y++){
       volatile uint32_t *line=(volatile uint32_t *)(fb + (size_t)(y+var->yoffset)*fix->line_length);
       for(unsigned x=0;x<var->xres;x++)
          line[x+var->xoffset]=palette[fill<0 ? x*8u/var->xres : (unsigned)fill];
    }
    return 0;
}

int main(int argc,char **argv)
{
    const char *mode=argc>1?argv[1]:"bars";
    const int fd=open("/dev/fb0",O_RDWR|O_CLOEXEC);
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    int status;
    if (fd<0) { perror("open fb0"); return 2; }
    if (ioctl(fd,FBIOGET_VSCREENINFO,&var)<0 ||
        ioctl(fd,FBIOGET_FSCREENINFO,&fix)<0) { perror("fb ioctl");close(fd);return 3; }
    printf("fb=%s %ux%u virtual=%ux%u bpp=%u line=%u phys=0x%lx len=%u RGBA offsets=%u/%u/%u/%u\n",
        fix.id,var.xres,var.yres,var.xres_virtual,var.yres_virtual,var.bits_per_pixel,
        fix.line_length,fix.smem_start,fix.smem_len,var.red.offset,var.green.offset,
        var.blue.offset,var.transp.offset);
    /* Every pixel written below lies inside the mapping: the visible rows from yoffset on,
     * each xoffset + xres 32-bit pixels long within one line. */
    if(var.bits_per_pixel!=32 || !var.xres || !var.yres || !fix.smem_len ||
       (size_t)fix.line_length*((size_t)var.yoffset+var.yres)>fix.smem_len ||
       ((size_t)var.xoffset+var.xres)*4>fix.line_length ||
       var.xoffset+var.xres>var.xres_virtual) {
        fprintf(stderr,"incompatible framebuffer geometry\n"); close(fd); return 4;
    }
    uint8_t *fb=mmap(NULL,fix.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(fb==MAP_FAILED) { perror("mmap framebuffer");close(fd);return 5; }
    status = strcmp(mode, "image") ? paint_pattern(fb, &fix, &var, mode)
                                   : paint_image(fb, &fix, &var, argc > 2 ? argv[2] : NULL);
    if (status) { munmap(fb,fix.smem_len); close(fd); return status; }
    __sync_synchronize();
    if(ioctl(fd,FBIOBLANK,FB_BLANK_UNBLANK)<0) perror("FBIOBLANK: unblank");
    puts("VF320 framebuffer mmap fill completed");
    if ((argc > 2 && strcmp(argv[2],"hold")==0) ||
        (argc > 3 && strcmp(argv[3],"hold")==0)) {
        puts("holding framebuffer fd open; terminate process to release");
        fflush(stdout);
        for (;;) pause();
    }
    munmap(fb,fix.smem_len);
    close(fd);
    return 0;
}
