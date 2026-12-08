# luxcast: the cast receiver (luxcastd) for the projector, and a host simulation of it for tests.
# Use /usr/bin/make (the shell's `make` may be an alias).
#   all (default)  build/luxcastd: static mipsel, H.264 (vfh264) + MJPEG + AAC + Opus
#   host           build/host/luxcastd-sim (no hardware: decode/plane/ALSA simulated) + liblxcrypto.so
#   test           crypto vectors + the end-to-end LXC2 test against luxcastd-sim
#   fonts          regenerate lxfont.h and the glyph packs lang/*.lxp from the catalogs of every
#                  program that draws through lxui (needs Pillow, Inter and the Noto fonts)
#   lang-check     the catalogs lang/*.lang: all LuxMenu languages, same keys and conversions
#   install        luxcastd and the catalogs + packs (DESTDIR, default build/root)
#   fpu-check      no FPU instructions in our objects (the 74Kc has none; the kernel would emulate)
#   luxcast-rx     the older MJPEG-only receiver (unchanged)
TOP	:= ../../..
TC	?= $(TOP)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
VFH	:= $(TOP)/clean_dev/linux_modern/vfh264
TP	:= $(TOP)/scratchpad/third_party
FAAD	:= $(TP)/dl-faad2
OPUS	:= $(TP)/dl-opus
JPEG	:= $(TP)/libjpeg-turbo-build-dsp
JSRC	:= $(TP)/libjpeg-turbo-src
B	:= build
WARN	:= -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation
AVDIR   := $(abspath $(B)/av-mips)
AVLIB   := $(addprefix $(AVDIR)/lib/lib,avformat.a avcodec.a avutil.a)
SRC	:= luxcastd.c lxsess.c lxscreenstream44.c lxmedia.c lxrx.c lxscreen.c lxui.c lxcrypto.c ../luxterm/qrcodegen.c $(VFH)/vfh264.c
HDR	:= ../luxi18n.h ../luxsound.h ../luxtempo.h lxscreenstream44.h lxmedia.h ../luxnet.h $(TOP)/clean_dev/linux_modern/vfrt/vfrt_audio_client.h luxcastd.h lxproto.h lxlatency.h lxrx.h lxscreen.h lxui.h lxcrypto.h lxfont.h vplane.h vplane_coef.h vplane_coef_sharp.h

WSDIR := $(abspath $(B)/ws-mips)
WSHOST := $(abspath $(B)/ws-host)

MIPS_DEF  := -DHAVE_AAC -DHAVE_OPUS -DHAVE_JPEG
MIPS_INC  := -I$(WSDIR)/include -I$(AVDIR)/include -I$(VFH) -I$(TOP)/clean_dev/linux_modern/vfrt -I$(FAAD)/faad2/include -I$(OPUS)/opus-1.5.2/include -I$(JSRC) -I$(JPEG)
MIPS_LIBS := $(WSDIR)/lib/libcurl.a $(AVLIB) -lm $(FAAD)/build-fixed/libfaad_fixed.a $(OPUS)/build-mips/.libs/libopus.a $(JPEG)/libjpeg.a -lpthread

all: $(B)/luxcastd

$(AVDIR)/.built: build-avformat.sh
	sh $< $(AVDIR) $(abspath $(TC))
	touch $@

$(WSDIR)/.built: build-screenstream-ws.sh
	sh $< $(WSDIR) $(abspath $(TC))
	touch $@

$(WSHOST)/include/jsmn.h: build-screenstream-ws.sh
	sh $< $(WSHOST)

$(B)/luxcastd: $(SRC) $(HDR) $(AVDIR)/.built $(WSDIR)/.built | $(B)
	$(TC)gcc $(WARN) -O2 -march=74kc -static $(MIPS_DEF) $(MIPS_INC) -o $@ $(SRC) $(MIPS_LIBS)
	$(TC)strip $@

host: $(B)/host/luxcastd-sim $(B)/host/liblxcrypto.so

$(B)/host/luxcastd-sim: $(SRC) $(HDR) $(WSHOST)/include/jsmn.h | $(B)/host
	cc $(WARN) -O2 -g -I$(WSHOST)/include -DLXRX_SIM -DHAVE_OPUS -DHAVE_JPEG -I$(VFH) $$(pkg-config --cflags opus libavformat libavcodec libavutil libcurl) -o $@ $(SRC) \
		$$(pkg-config --libs opus libavformat libavcodec libavutil libcurl) -ljpeg -lpthread

$(B)/host/liblxcrypto.so: lxcrypto.c lxcrypto.h | $(B)/host
	cc $(WARN) -O2 -shared -fPIC -o $@ lxcrypto.c

test: host
	python3 test/test_crypto.py $(B)/host/liblxcrypto.so
	sh test/rotation.sh
	sh test/netns.sh $(MAKE) --no-print-directory test-network

# the tests read the catalogs from a staged root (luxi18n.h: LUXMIPS_ROOT)
test-network: host $(B)/root/.lang
	LUXMIPS_ROOT=$(abspath $(B)/root) python3 test/test_e2e.py $(B)/host/luxcastd-sim
	LUXMIPS_ROOT=$(abspath $(B)/root) python3 test/test_screenstream.py $(B)/host/luxcastd-sim
	LUXMIPS_ROOT=$(abspath $(B)/root) python3 test/test_media.py $(B)/host/luxcastd-sim

$(B)/root/.lang: $(wildcard lang/*.lang lang/*.lxp)
	install -d $(B)/root/usr/share/luxmips/lang/luxcast
	install -m644 lang/*.lang lang/*.lxp $(B)/root/usr/share/luxmips/lang/luxcast/
	touch $@

fonts:
	python3 mkfont.py lxfont.h lang

lang-check:
	python3 ../../tools/luxi18n.py check lang

DESTDIR ?= $(abspath $(B)/root)
install: all
	install -Dm755 $(B)/luxcastd "$(DESTDIR)/usr/local/bin/luxcastd"
	install -d "$(DESTDIR)/usr/share/luxmips/lang/luxcast"
	install -m644 lang/*.lang lang/*.lxp "$(DESTDIR)/usr/share/luxmips/lang/luxcast/"

fpu-check: $(AVDIR)/.built $(WSDIR)/.built | $(B)
	@mkdir -p $(B)/obj && for f in $(SRC); do $(TC)gcc $(WARN) -O2 -march=74kc $(MIPS_DEF) $(MIPS_INC) -c -o $(B)/obj/$$(basename $$f .c).o $$f || exit 1; done
	@! $(TC)objdump -d $(B)/obj/*.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in the luxcastd objects"

luxcast-rx: luxcast-rx.c vplane.h vplane_coef.h vplane_coef_sharp.h | $(B)
	$(TC)gcc -O2 -march=74kc -static -I$(JSRC) -I$(JPEG) -o $(B)/luxcast-rx luxcast-rx.c $(JPEG)/libjpeg.a

$(B) $(B)/host:
	mkdir -p $@

clean:
	rm -rf $(B)

.PHONY: all host test test-network fonts lang-check install fpu-check luxcast-rx clean
