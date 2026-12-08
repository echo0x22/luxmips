# luxmiracast: Miracast sink for LuxMIPS (static mipsel binary).
#   lang-check   the screen texts lang/*.lang (all LuxMenu languages, same keys and conversions)
#   install      binary, app entry and catalogs into DESTDIR (/usr/share/luxmips/lang/luxmiracast)
ROOT    ?= ../../..
CC      := $(ROOT)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
STRIP   := $(ROOT)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-strip
VFH264  := $(ROOT)/clean_dev/linux_modern/vfh264
FAAD    := $(ROOT)/scratchpad/third_party/dl-faad2
CFLAGS  := -O2 -march=74kc -Wall -Wextra -Wno-unused-parameter -I$(VFH264) -I../luxcast -I../luxterm -I$(FAAD)/faad2/include
HOSTFAAD ?= -lfaad
LDLIBS  := $(FAAD)/build-fixed/libfaad_fixed.a -lpthread

SRC := luxmiracast.c media.c $(VFH264)/vfh264.c ../luxcast/lxscreen.c ../luxcast/lxui.c ../luxterm/qrcodegen.c

build/luxmiracast: $(SRC) media.h ../luxi18n.h ../luxcast/lxfont.h
	mkdir -p build
	$(CC) $(CFLAGS) -static -o $@ $(SRC) $(LDLIBS)
	$(STRIP) $@

# laptop build for protocol tests (no hardware, no screen): build/luxmiracast-host --no-ui
build/luxmiracast-host: $(SRC) media.h ../luxi18n.h ../luxcast/lxfont.h
	mkdir -p build
	cc -O1 -g -DMC_HOST -DLXRX_SIM -Wall -I$(VFH264) -I../luxcast -I../luxterm -I$(FAAD)/faad2/include -o $@ $(SRC) $(HOSTFAAD) -lpthread

check-audio: build/luxmiracast-host
	tools/test_audio.py

lang-check:
	python3 ../../tools/luxi18n.py check lang

DESTDIR ?= build/root
install: build/luxmiracast
	install -Dm755 build/luxmiracast "$(DESTDIR)/usr/local/bin/luxmiracast"
	install -Dm644 miracast.app "$(DESTDIR)/usr/share/luxmips/apps/miracast.app"
	install -d "$(DESTDIR)/usr/share/luxmips/lang/luxmiracast"
	install -m644 lang/*.lang "$(DESTDIR)/usr/share/luxmips/lang/luxmiracast/"

clean:
	rm -rf build

.PHONY: clean check-audio lang-check install
