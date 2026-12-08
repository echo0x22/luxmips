"""Exercise link_probe's measurement, capture and cleanup against a selector-aware receiver."""
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE.parent / "hdmirx_main.c"
source = SOURCE.read_text()
start = source.index("md_h = readl(", source.index("static int link_probe(", source.index("static void check_training_clock")))
end = source.index("} else if (timing)", start)
body = source[start:end]

model = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
enum { DW_MD_HCTRL1, DW_MD_VCTRL };
struct hrx_timing { unsigned hact, vact, htot, vtot; };
struct core { struct hrx_timing t; };
struct hdmirx { struct core core; u32 ctrl[2]; };
static bool has_link;
static int capture_result, captures;
static u32 readl(u32 *reg) { return *reg; }
static void writel(u32 v, u32 *reg) { *reg = v; }
static bool hrx_signal_ok(struct core *h) { (void)h; return has_link; }
static void hrx_mode_selectors(struct core *h) {
    struct hdmirx *d = (struct hdmirx *)h;
    d->ctrl[0] &= ~0x20u;
    d->ctrl[1] &= ~0x12u;
    h->t = (struct hrx_timing){1280, 720, 1650, 750};
}
static int capture_with_audio(struct hdmirx *d) {
    ++captures;
    /* Real loss trace: totals and PLL match, but VCTRL=2 selected 344 lines. */
    unsigned height = (d->ctrl[1] & 2) ? 344 : 720;
    if ((d->ctrl[0] & 0x20) || height != d->core.t.vact || (d->ctrl[1] & 0x10))
        return -ENOLINK;
    return capture_result;
}
static int capture_frame(struct hdmirx *d, bool streaming, bool reset, bool continuous) {
    (void)streaming; (void)reset; (void)continuous;
    return capture_with_audio(d);
}
static int probe(struct hdmirx *d, bool streaming, bool shot) {
    struct hrx_timing mode;
    u32 hsize, vsize, ht, vt, md_h, md_v, md_bad;
    bool restored, reset = false, continuous = streaming, trialpcm = true;
    int ret = 0;
    @BODY@
    assert(restored);
    return ret;
}
int main(void) {
    for (unsigned bits=0; bits<8; ++bits) {
        u32 h=0x110 | ((bits&1)?0x20:0), v=((bits&2)?2:0) | ((bits&4)?0x10:0);
        for (int stream=0; stream<=1; ++stream) for (int shot=0; shot<=1; ++shot)
          for (int link=0; link<=1; ++link) for (int error=0; error<=1; ++error) {
            struct hdmirx d = {.ctrl={h,v}};
            captures=0; capture_result=error?-EIO:0; has_link=link;
            int ret=probe(&d, stream, shot);
            assert(ret == (link ? (shot ? capture_result : 0) : -ENOLINK));
            assert(captures == (link && shot));
            assert(d.ctrl[0]==h && d.ctrl[1]==v);
        }
    }
}
"""
with tempfile.TemporaryDirectory() as temp:
    path = Path(temp) / "selectors.c"
    exe = path.with_suffix("")
    path.write_text(model.replace("@BODY@", body))
    subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Werror", str(path), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, cwd=temp)
print("HDMI mode selectors: 128 capture, failure and restoration cases passed")
