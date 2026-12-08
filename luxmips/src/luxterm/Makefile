# LuxTerm: SSH sessions mirrored on the wall (design 9.6). Use /usr/bin/make.
#   make            luxtermd, luxterm, luxterm-relay (static mipsel) and the host simulation
#   make assets     luxterm.dat from the design generator (~10 s; Pillow + raqm, numpy, scipy, fontTools)
#   make sim        host simulation: screenshots into scratchpad/luxterm-test/
#   make fpu-check  the MIPS objects must not contain FPU instructions
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
OBJDUMP_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-buildroot-linux-gnu-objdump
CFLAGS_MIPS = -O2 -march=74kc -mdsp -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing
CFLAGS_HOST = -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing
OUT = ../../../scratchpad/luxterm-test

WALL = localpty.c keyboard.c wall.c gfx.c emu.c anim.c assets.c qrcodegen.c
HDRS = keyboard_graphics.h localpty.h ../luxmenu/keyboard.c ../luxmenu/keyboard.h lt.h proto.h qrcodegen.h anim_tables.h

all: luxtermd luxterm luxterm-relay luxterm-sim

luxtermd: $(WALL) luxtermd.c disp_dev.c $(HDRS)
	mkdir -p build
	for f in $(WALL) luxtermd.c disp_dev.c; do \
		$(CC_MIPS) $(CFLAGS_MIPS) -c $$f -o build/$${f%.c}.o || exit 1; done
	$(CC_MIPS) -static -s -o $@ $(addprefix build/,$(WALL:.c=.o)) build/luxtermd.o build/disp_dev.o

luxterm: luxterm.c proto.h
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -c luxterm.c -o build/luxterm.o
	$(CC_MIPS) -static -s -o $@ build/luxterm.o

luxterm-relay: relay.c proto.h
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -c relay.c -o build/relay.o
	$(CC_MIPS) -static -s -o $@ build/relay.o

luxterm-sim: $(WALL) sim.c disp_sim.c $(HDRS)
	$(CC) $(CFLAGS_HOST) -o $@ $(WALL) sim.c disp_sim.c

# the daemon, relay and app built for the host: protocol and login tests on the laptop
host-test: $(WALL) luxtermd.c disp_sim.c relay.c luxterm.c $(HDRS)
	mkdir -p build/host
	$(CC) $(CFLAGS_HOST) -o build/host/luxtermd $(WALL) luxtermd.c disp_sim.c
	$(CC) $(CFLAGS_HOST) -o build/host/luxterm-relay relay.c
	$(CC) $(CFLAGS_HOST) -o build/host/luxterm luxterm.c

check-keyboard: $(WALL) $(HDRS) sim/test_keyboard.c disp_sim.c
	mkdir -p build/test-keyboard
	$(CC) $(CFLAGS_HOST) -DLUXTERM_PTY_TEST -o build/test-keyboard/host $(WALL) sim/test_keyboard.c disp_sim.c
	$(CC_MIPS) $(CFLAGS_MIPS) -DLUXTERM_PTY_TEST -static -o build/test-keyboard/mips $(WALL) sim/test_keyboard.c disp_sim.c
	build/test-keyboard/host luxterm.dat build/test-keyboard/host.png
	qemu-mipsel-static -cpu 74Kf build/test-keyboard/mips luxterm.dat build/test-keyboard/mips.png
	cmp build/test-keyboard/host.png build/test-keyboard/mips.png

luxterm.dat: mkassets.py ../../tools/design/luxmenu_mock.py lang/*.lang ../luxmenu/lang/*.lang
	python3 mkassets.py $@

assets: luxterm.dat

sim/streams/one.bin: sim/streams.py
	python3 sim/streams.py

sim: luxterm-sim luxterm.dat sim/streams/one.bin
	mkdir -p $(OUT)
	./luxterm-sim -d luxterm.dat -s sim/streams -o $(OUT)
	python3 sim/compare.py $(OUT)

fpu-check: luxtermd luxterm luxterm-relay
	@! $(OBJDUMP_MIPS) -d build/*.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in the LuxTerm objects"

clean:
	rm -rf build luxtermd luxterm luxterm-relay luxterm-sim

.PHONY: all assets sim fpu-check clean host-test check-keyboard
