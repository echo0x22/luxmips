# AirPlay audio receiver (luxairplay + Shairport Sync), host build and network tests. The video
# receiver, mirroring and the Cast menu group have their own Makefiles in video/, mirroring/ and
# presentation/.
TOP := ../../..
TC ?= $(TOP)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
PY_CLIENT ?= $(abspath $(TOP)/scratchpad/third_party/airplay/client/bin/python)
CAST := ../luxcast
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
FONT_BUILD := build
include font.mk
SRC := receiver.c $(CAST)/lxscreen.c $(CAST)/lxui.c ../luxterm/qrcodegen.c
HDR := $(CAST)/lxscreen.h $(CAST)/lxui.h $(FONT_HEADER) ../luxterm/qrcodegen.h ../luxi18n.h
CFLAGS := -O2 -Wall -Wextra -I$(CAST) -I../luxterm -I"$(dir $(FONT_HEADER))"
.PHONY: all audio host install test test-audio test-discovery lang-check
lang-check:
	python3 ../../tools/luxi18n.py check lang
all: audio build/luxairannounce
	$(MAKE) -C presentation all
	$(MAKE) -C mirroring all
audio: build/luxairplay build/shairport-sync build/NOTICES
build/luxairplay: $(SRC) $(HDR)
	@mkdir -p build
	$(if $(LUX_RELINK_DIR),python3 relink/capture.py luxairplay --) $(TC)gcc $(CFLAGS) -march=74kc -static -s $(SRC) -lm -o $@
build/deps/.avahi: debian-deps.sh
	sh $< avahi
	touch $@
build/deps/.audio: debian-deps.sh build/deps/.avahi
	sh $< audio
	touch $@
build/shairport-sync: build-shairport.sh shairport-avahi-core.patch announcement.c announcement.h mdns_avahi_core.c build/deps/.audio
	TC="$(abspath $(TC))" ./build-shairport.sh
build/luxairannounce: luxairannounce.c announcement.c announcement.h build/deps/.avahi
	$(if $(LUX_RELINK_DIR),python3 relink/capture.py luxairannounce --) $(TC)gcc $(CFLAGS) -march=74kc -static -s -Ibuild/deps/usr/include luxairannounce.c announcement.c \
		-Lbuild/deps/usr/lib/mipsel-linux-gnu -lavahi-core -lavahi-common -pthread -o $@
host: build/luxairplay-host
build/luxairplay-host: $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) -DLXRX_SIM $(SRC) -lm -o $@
build/NOTICES: notices.py build/shairport-sync
	python3 notices.py
test: test-audio test-discovery
test-discovery: audio build/luxairannounce
	QEMU_CPU=74Kf sh test-net.sh "$(PY_CLIENT)" test_discovery.py "$(abspath build/shairport-sync)"
test-audio: audio host
	QEMU_CPU=74Kf sh test-net.sh "$(PY_CLIENT)" test_audio.py "$(abspath build/shairport-sync)"
install: all
	test -n "$(DESTDIR)"
	install -Dm755 build/luxairplay "$(DESTDIR)/usr/local/lib/luxairplay/luxairplay"
	install -d "$(DESTDIR)/usr/local/bin"
	ln -sfn ../lib/luxairplay/luxairplay "$(DESTDIR)/usr/local/bin/luxairplay"
	install -Dm755 build/shairport-sync "$(DESTDIR)/usr/local/lib/luxairplay/shairport-sync"
	install -Dm644 airplay.app "$(DESTDIR)/usr/share/luxmips/apps/airplay.app"
	install -d "$(DESTDIR)/usr/share/luxmips/lang/luxairplay"
	install -m644 lang/*.lang "$(DESTDIR)/usr/share/luxmips/lang/luxairplay/"
	install -Dm644 build/NOTICES "$(DESTDIR)/usr/local/lib/luxairplay/NOTICES"
	install -Dm755 build/luxairannounce "$(DESTDIR)/usr/local/lib/luxairplay/luxairannounce"
	ln -sfn ../lib/luxairplay/luxairannounce "$(DESTDIR)/usr/local/bin/luxairannounce"
	$(MAKE) -C presentation install DESTDIR="$(abspath $(DESTDIR))"
	$(MAKE) -C mirroring install DESTDIR="$(abspath $(DESTDIR))"

# Package the matching DESTDIR, captured final links and corresponding sources.
.PHONY: release-kit
release-kit:
	@test -n "$(DESTDIR)" && test -n "$(LUX_RELINK_DIR)" && test -n "$(RELEASE_SOURCES)" && test -n "$(RELEASE_OUT)" || { echo "Set DESTDIR, LUX_RELINK_DIR, RELEASE_SOURCES and RELEASE_OUT (see RELINK.md)" >&2; exit 2; }
	python3 package-release.py --stage "$(DESTDIR)" --relink "$(LUX_RELINK_DIR)" --sources "$(RELEASE_SOURCES)" --output "$(RELEASE_OUT)"
