# luxdlna: the DLNA/UPnP media renderer (pupnp + lxmedia + lxrx). host and nettest build the
# simulated receivers that test_controller.py drives.
TOP := ../../..
CAST := ../luxcast
VFH := $(TOP)/clean_dev/linux_modern/vfh264
TC ?= $(TOP)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
TP := $(TOP)/scratchpad/third_party
UP := $(abspath build/upnp)
JPEG := $(abspath build/jpeg)
JSRC := $(TP)/libjpeg-turbo-dl/libjpeg-turbo-3.0.4
AUDIO := $(abspath build/audio)
AV := $(abspath $(CAST)/build/av-mips)
SOURCE := renderer.c $(CAST)/lxrx.c $(CAST)/lxmedia.c $(CAST)/lxscreen.c $(CAST)/lxui.c ../luxterm/qrcodegen.c $(VFH)/vfh264.c
HEADERS := $(wildcard $(CAST)/lx*.h) $(CAST)/vplane.h $(CAST)/vplane_coef.h $(VFH)/vfh264.h \
           $(TOP)/clean_dev/linux_modern/vfrt/vfrt_audio_client.h $(TOP)/clean_dev/linux_modern/vfrt/libvfrt.h \
           $(TOP)/clean_dev/linux_modern/vfrt/vfrt_audio.h ../luxterm/qrcodegen.h ../luxvol/luxvol.h ../luxi18n.h
COMMON := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O2 -DHAVE_JPEG -DHAVE_AAC -DHAVE_OPUS -I$(CAST) -I$(VFH)
all: build/luxdlna build/www/.ready
host: build/luxdlna-host build/www/.ready

build/www/.ready: description.py
	python3 $< build/www
	touch $@

$(UP)/.built: build-upnp.sh
	sh $< "$(UP)" "$(abspath $(TC))"
	touch $@

$(AV)/.built: $(CAST)/build-avformat.sh
	$(MAKE) -C $(CAST) $@

$(JPEG)/libjpeg.a: build-jpeg.sh
	sh $< "$(JPEG)" "$(abspath $(TC))"

$(AUDIO)/.built: build-audio.sh
	sh $< "$(AUDIO)" "$(abspath $(TC))"
	touch $@

TEST_WRAP := -Wl,--wrap=NeAACDecDecode,--wrap=opus_decode
nettest: build/luxdlna-nettest build/www/.ready
build/luxdlna-nettest: test_audio.c
build/luxdlna-nettest: TEST_SRC := test_audio.c $(TEST_WRAP)
build/luxdlna-nettest: CPPFLAGS += -DLXRX_SIM
build/luxdlna build/luxdlna-nettest: $(SOURCE) $(HEADERS) Makefile $(UP)/.built $(AV)/.built $(JPEG)/libjpeg.a $(AUDIO)/.built
	$(TC)gcc $(CPPFLAGS) $(COMMON) -march=74kc -I$(UP)/include/upnp -I$(AV)/include \
	  -I$(TOP)/clean_dev/linux_modern/vfrt -I$(JSRC) -I$(JPEG) -I$(TP)/dl-faad2/faad2/include -I$(TP)/dl-opus/opus-1.5.2/include \
	  -static -o $@ $(SOURCE) $(TEST_SRC) -L$(UP)/lib -lupnp -lixml -L$(AV)/lib -lavformat -lavcodec -lavutil \
	  $(JPEG)/libjpeg.a $(AUDIO)/faad/libfaad_fixed.a $(AUDIO)/opus/.libs/libopus.a -lm -lpthread
	$(TC)strip $@

build/luxdlna-host: test_audio.c $(SOURCE) $(HEADERS) Makefile
	mkdir -p build
	$(CC) $(COMMON) -DLXRX_SIM -g $$(pkg-config --cflags faad2 opus libupnp libavformat libavcodec libavutil) -o $@ \
	  $(SOURCE) test_audio.c $(TEST_WRAP) $$(pkg-config --libs faad2 opus libupnp libavformat libavcodec libavutil) -ljpeg -lm -lpthread

install: all
	install -Dm755 build/luxdlna "$(DESTDIR)/usr/local/bin/luxdlna"
	install -Dm644 dlna.app "$(DESTDIR)/usr/share/luxmips/apps/dlna.app"
	install -d "$(DESTDIR)/usr/share/luxmips/lang/luxdlna"
	install -m644 lang/*.lang "$(DESTDIR)/usr/share/luxmips/lang/luxdlna/"
	install -d "$(DESTDIR)/usr/share/luxmips/dlna"
	install -m644 build/www/*.xml "$(DESTDIR)/usr/share/luxmips/dlna/"
	install -Dm644 "$(TP)/dl-faad2/faad2/COPYING" "$(DESTDIR)/usr/share/doc/luxdlna/faad2-COPYING"
	install -Dm644 "$(TP)/dl-opus/opus-1.5.2/COPYING" "$(DESTDIR)/usr/share/doc/luxdlna/opus-COPYING"
	install -Dm644 "$(TP)/dl-luxdlna/pupnp/COPYING" "$(DESTDIR)/usr/share/doc/luxdlna/pupnp-COPYING"
	install -m644 "$(JSRC)/LICENSE.md" "$(DESTDIR)/usr/share/doc/luxdlna/libjpeg-turbo-LICENSE.md"
	install -m644 "$(JSRC)/README.ijg" "$(DESTDIR)/usr/share/doc/luxdlna/README.ijg"
	install -m644 "$(TP)/dl-luxav/ffmpeg-8.1.3/COPYING.LGPLv2.1" "$(DESTDIR)/usr/share/doc/luxdlna/"

lang-check:
	python3 ../../tools/luxi18n.py check lang

.PHONY: all host nettest install lang-check
