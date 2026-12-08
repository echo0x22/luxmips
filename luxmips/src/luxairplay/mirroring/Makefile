# AirPlay Screen Mirroring: the UxPlay-based supervisor (luxairmirror) and its renderer
# (luxairmirror-render, soft-float musl with FFmpeg's AAC decoder for AAC-ELD), plus their tests.
OUT ?= $(CURDIR)/build
TOP := $(abspath ../../../..)
TC ?= $(TOP)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
MUSL := $(TOP)/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
SOFT_TC ?= $(MUSL)/bin/mipsel-linux-muslsf-
AV := $(abspath $(OUT))/ffmpeg-soft
FF := ffmpeg-8.1.3
FF_ARCHIVE := $(FF).tar.xz
FF_HASH := 7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
CAST := $(TOP)/luxmips/src/luxcast
.DEFAULT_GOAL := all
FONT_BUILD := $(OUT)
include ../font.mk
VFH := $(TOP)/clean_dev/linux_modern/vfh264
RENDER_SRC := render.c $(CAST)/lxrx.c $(CAST)/lxscreen.c $(CAST)/lxui.c $(CAST)/../luxterm/qrcodegen.c $(VFH)/vfh264.c
RENDER_FLAGS := -O2 -pthread -static -s -march=74kc -I$(CAST) -I$(VFH) -I$(TOP)/clean_dev/linux_modern/vfrt
.PHONY: all install renderer test-audio
all:
	@./build.sh "$(abspath $(OUT))"

$(AV)/.built: Makefile
	@mkdir -p "$(AV)/obj" "$(OUT)/download"
	@set -eu; archive="$(abspath $(OUT))/download/$(FF_ARCHIVE)"; \
	if ! test -f "$$archive"; then \
	  cached="$(TOP)/scratchpad/third_party/dl-luxav/$(FF_ARCHIVE)"; \
	  if test -f "$(MIRROR_CACHE)/$(FF_ARCHIVE)"; then cp "$(MIRROR_CACHE)/$(FF_ARCHIVE)" "$$archive.part"; \
	  elif test -f "$$cached"; then cp "$$cached" "$$archive.part"; \
	  else curl -fLsS --retry 2 "https://ffmpeg.org/releases/$(FF_ARCHIVE)" -o "$$archive.part"; fi; \
	  echo "$(FF_HASH)  $$archive.part" | sha256sum -c -; mv "$$archive.part" "$$archive"; fi; \
	echo "$(FF_HASH)  $$archive" | sha256sum -c -; tar -xf "$$archive" -C "$(AV)"; cd "$(AV)/obj"; \
	"$(AV)/$(FF)/configure" --prefix="$(AV)" --cross-prefix="$(abspath $(SOFT_TC))" --arch=mipsel --cpu=74kc \
	  --target-os=linux --enable-cross-compile --disable-everything --disable-autodetect --disable-programs \
	  --disable-doc --disable-avdevice --disable-avfilter --disable-avformat --disable-swscale --disable-swresample \
	  --disable-debug --disable-mipsfpu --disable-mipsdsp --disable-mipsdspr2 --disable-network \
	  --enable-small --enable-static --disable-shared --enable-decoder=aac --extra-cflags=-msoft-float
	$(MAKE) -C "$(AV)/obj" -j4 DESTDIR= install-libs install-headers
	touch "$@"

renderer: $(AV)/.built $(FONT_HEADER)
	$(if $(LUX_RELINK_DIR),python3 ../relink/capture.py luxairmirror-render --) $(SOFT_TC)gcc $(RENDER_FLAGS) -msoft-float -I"$(dir $(FONT_HEADER))" -I$(AV)/include $(RENDER_SRC) \
	  -L$(AV)/lib -lavcodec -lavutil -lm -o "$(OUT)/luxairmirror-render"
	@mkdir -p "$(OUT)/notices"
	cp "$(AV)/$(FF)/COPYING.LGPLv2.1" "$(OUT)/notices/FFmpeg-LGPL-2.1"
test-audio: all
	SOFT_TC="$(abspath $(SOFT_TC))" sh ../test-net.sh python3 test_audio.py "$(abspath $(OUT))"
install: all
	@test -n "$(DESTDIR)"
	install -Dm755 "$(OUT)/luxairmirror" "$(DESTDIR)/usr/local/lib/luxairplay/luxairmirror"
	install -Dm755 "$(OUT)/luxairmirror-render" "$(DESTDIR)/usr/local/lib/luxairplay/luxairmirror-render"
	install -d "$(DESTDIR)/usr/local/share/doc/luxairmirror" "$(DESTDIR)/var/lib/luxmips"
	install -m644 "$(OUT)"/notices/* "$(DESTDIR)/usr/local/share/doc/luxairmirror/"
