# luxarcade: falling blocks, minesweeper and snake for LuxMIPS.  Use /usr/bin/make.
#   luxarcade        static soft-float MIPS binary for the projector (stripped)          [default]
#   luxarcade-host   the same for the laptop: no screen; LUXARCADE_KEYS script, shot:NAME -> NAME.ppm
#   check            game rules on the laptop (tools/rules_test.c) + scripted screens of all three
#   shots            build/shots/*.png: the screens to look at (needs ImageMagick)
#   install          DESTDIR=<root>: the binary and blocks.app, mines.app, snake.app
ROOT    := ../../..
# Inter 4.1, read from the build machine like every font (oss FONTS.md); FONT= to override
FONT    ?= /usr/share/fonts/inter/InterVariable.ttf
CROSS   := $(ROOT)/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-
WARN    := -Wall -Wextra -Wno-unused-parameter
SRC     := main.c look.c blocks.c mines.c snake.c input.c display.c gfx.c font.c
HDR     := arcade.h gfx.h ../luxi18n.h ../luxmenu/gamepad_focus.h ../luxpadmap.h
APPS    := blocks.app mines.app snake.app

all: luxarcade

font.c: mkfont.py $(FONT)
	python3 -I mkfont.py $(FONT) $@

luxarcade: $(SRC) $(HDR)
	$(CROSS)gcc -O2 -flto -march=74kc -mtune=74kc -msoft-float -static $(WARN) -o $@ $(SRC)
	$(CROSS)strip $@

luxarcade-host: $(SRC) $(HDR)
	cc -O2 -g -DLUXARCADE_HOST $(WARN) -o $@ $(SRC)

build/rules_test: tools/rules_test.c blocks.c mines.c snake.c $(HDR)
	mkdir -p build
	cc -O2 -g -DLUXARCADE_HOST -DLUXARCADE_RULES_TEST $(WARN) -o $@ tools/rules_test.c blocks.c mines.c snake.c look.c gfx.c font.c

check: luxarcade-host build/rules_test
	./build/rules_test
	sh tools/shots.sh build/check

shots: luxarcade-host
	sh tools/shots.sh build/shots png

fpu-check: luxarcade
	! $(CROSS)objdump -d luxarcade | grep -qE '\s(add|sub|mul|div|mov|cvt|c\.[a-z]+)\.(s|d)\s|\slwc1\s|\sswc1\s|\sldc1\s|\ssdc1\s|\smtc1\s|\smfc1\s' && echo "fpu-check: no FPU instructions"

install: luxarcade
	test -n "$(DESTDIR)" || { echo "usage: make install DESTDIR=<root of the image>"; exit 1; }
	install -D -m 0755 luxarcade $(DESTDIR)/usr/local/bin/luxarcade
	for a in $(APPS); do install -D -m 0644 $$a $(DESTDIR)/usr/share/luxmips/apps/$$a; done

clean:
	rm -rf build luxarcade luxarcade-host

.PHONY: all check shots install clean fpu-check
