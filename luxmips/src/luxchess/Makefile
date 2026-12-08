# luxchess: chess for LuxMIPS.  Use /usr/bin/make.
#   luxchess        static soft-float MIPS binary for the projector (stripped)       [default]
#   luxchess-host   the same for the laptop: no screen, LUXCHESS_KEYS script, shot:NAME -> NAME.ppm
#   check           engine checks on the laptop (perft, SAN, rules, mates, book) + a scripted UI run
#   check-ui        scripted screens (34 + 4 in each of 8 more languages) compared pixel for pixel
#                   with tools/ui_shots.sums (refactors); ui-shots-update writes that list again
#                   after an intended change of the look
#   lang-shots      4 screens in every language as PNG, build/lang-shots (translation review)
#   install         DESTDIR=<root>: binaries, chess.app, lang/*.lang + glyph packs lang/*.lcf
#   luxchess-sf     Stockfish 10 for the projector (stockfish/sf10-luxchess.patch; -Os is the fastest
#                   build on the 74Kc: its instruction cache, not the instruction count, limits it)
#   match           tools/match.c + build/sf-host: level strength matches on the laptop
#   fetch           the cburnett pieces (GPLv2+, via lichess, pinned commit) for assets.c
# Texts: lang/<code>.lang, all LuxMenu languages (../../tools/luxi18n.py check lang); mkassets.py
# makes assets.c and the glyph packs lang/<code>.lcf from them. Laptop runs read the catalogs
# through LUXMIPS_ROOT=build/root (a link to lang/).
ROOT    := ../../..
TP      := $(ROOT)/scratchpad/third_party/dl-chess-pieces
LILA    := 7170e95cab984e2f91b3a439463797754fe1a515
PIECES  := wK wQ wR wB wN wP bK bQ bR bB bN bP
# Inter 4.1, read from the build machine like every font (oss FONTS.md); FONT= to override
FONT    ?= /usr/share/fonts/inter/InterVariable.ttf
CROSS   := $(ROOT)/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-
WARN    := -Wall -Wextra -Wno-unused-parameter
SRC     := luxchess.c game.c board.c panel.c jobs.c input.c display.c gfx.c strings.c assets.c engine.c sf.c
HDR     := ui.h gfx.h engine.h sf.h levels.h ../luxi18n.h ../luxmenu/gamepad_focus.h ../luxpadmap.h
LANGS   := $(wildcard lang/*.lang)
I18N    := ../../tools/luxi18n.py
HOSTENV := LUXMIPS_ROOT=build/root
SFTAR   := $(ROOT)/scratchpad/third_party/dl-stockfish/sf_10.tar.gz
SFURL   := https://github.com/official-stockfish/Stockfish/archive/refs/tags/sf_10.tar.gz
SFSHA   := c19c5377daa6f92d798849a1295441d987d25a1b9ae44256e19907ee10c63dd3

all: luxchess luxchess-sf

build/sf/src/uci.cpp: stockfish/sf10-luxchess.patch
	test -f $(SFTAR) || { mkdir -p $(dir $(SFTAR)) && curl -sSfL -o $(SFTAR) $(SFURL); }
	echo "$(SFSHA)  $(SFTAR)" | sha256sum -c
	rm -rf build/sf && mkdir -p build/sf
	tar xzf $(SFTAR) -C build/sf --strip-components=1
	cd build/sf && patch -p1 -s < $(CURDIR)/stockfish/sf10-luxchess.patch
	touch $@

luxchess-sf: build/sf/src/uci.cpp
	$(CROSS)g++ -std=c++11 -Os -DNDEBUG -march=74kc -mtune=74kc -msoft-float -fno-rtti -fno-pic -mno-shared \
		-static -no-pie -pthread -w -o $@ build/sf/src/*.cpp build/sf/src/syzygy/tbprobe.cpp
	$(CROSS)strip $@

build/sf-host: build/sf/src/uci.cpp
	c++ -std=c++11 -O2 -DNDEBUG -DIS_64BIT -pthread -w -o $@ build/sf/src/*.cpp build/sf/src/syzygy/tbprobe.cpp

build/match: tools/match.c engine.c sf.c engine.h sf.h levels.h
	cc -O2 $(WARN) -o $@ tools/match.c engine.c sf.c

match: build/match build/sf-host

assets.c: mkassets.py $(FONT) $(LANGS) $(I18N)
	test -f $(TP)/cburnett/wK.svg || $(MAKE) fetch
	python3 -I mkassets.py $(FONT) $(TP)/cburnett $@ lang

build/root:
	mkdir -p build/root/usr/share/luxmips/lang
	ln -sfn $(CURDIR)/lang build/root/usr/share/luxmips/lang/luxchess

luxchess: $(SRC) $(HDR)
	$(CROSS)gcc -O2 -flto -march=74kc -mtune=74kc -msoft-float -static $(WARN) -o $@ $(SRC) -lpthread
	$(CROSS)strip $@

luxchess-host: $(SRC) $(HDR)
	cc -O2 -g -DLUXCHESS_HOST $(WARN) -o $@ $(SRC) -lpthread

engine_test: engine_test.c engine.c engine.h
	cc -O2 $(WARN) -o $@ engine_test.c engine.c

check: engine_test luxchess-host build/sf-host | build/root
	./engine_test quick
	python3 $(I18N) check lang
	rm -rf build/check && mkdir -p build/check
	$(HOSTENV) LUXCHESS_DATA=build/check LUXCHESS_LANG=ru LUXCHESS_KEYS=shot:build/check/0-new,ok,ok,up,up,ok,wait,sleep:800,shot:build/check/1-e4,quit ./luxchess-host
	grep -qE '^moves e2e4 [a-h][1-8][a-h][1-8]$$' build/check/state
	$(HOSTENV) LUXCHESS_DATA=build/check LUXCHESS_KEYS=undo,shot:build/check/2-undo,quit ./luxchess-host
	grep -q '^moves$$' build/check/state
	@echo "check: engine, a move, the computer's answer (Stockfish), take back: all passed"

check-ui: luxchess-host
	tools/ui_shots.sh build/ui-shots >/dev/null
	cd build/ui-shots && md5sum *.ppm | diff -u $(CURDIR)/tools/ui_shots.sums - && echo "check-ui: all screens as before"

ui-shots-update: luxchess-host
	tools/ui_shots.sh build/ui-shots >/dev/null
	cd build/ui-shots && md5sum *.ppm > $(CURDIR)/tools/ui_shots.sums

lang-shots: luxchess-host
	tools/lang_shots.sh build/lang-shots

install: luxchess luxchess-sf
	test -n "$(DESTDIR)" || { echo "usage: make install DESTDIR=<root of the image>"; exit 1; }
	install -D -m 0755 luxchess $(DESTDIR)/usr/local/bin/luxchess
	install -D -m 0755 luxchess-sf $(DESTDIR)/usr/local/bin/luxchess-sf
	install -D -m 0644 chess.app $(DESTDIR)/usr/share/luxmips/apps/chess.app
	install -d $(DESTDIR)/usr/share/luxmips/lang/luxchess
	install -m 0644 lang/*.lang lang/*.lcf $(DESTDIR)/usr/share/luxmips/lang/luxchess/

fetch:
	mkdir -p $(TP)/cburnett
	for p in $(PIECES); do curl -sSfL -o $(TP)/cburnett/$$p.svg \
		https://raw.githubusercontent.com/lichess-org/lila/$(LILA)/public/piece/cburnett/$$p.svg || exit 1; done
	cd $(TP)/cburnett && sha256sum -c $(CURDIR)/pieces.sha256

clean:
	rm -rf luxchess luxchess-sf luxchess-host engine_test engine_test.mips build lang/*.lcf

.PHONY: all check check-ui ui-shots-update lang-shots install fetch clean match
