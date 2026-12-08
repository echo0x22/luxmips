# luxpad: controller setup. Use /usr/bin/make.
#   make            luxpad (static mipsel, the flags of the earlier hand builds)
#   make assets     luxpad.dat and the language packs luxpad-lang/*.lpt (mkassets.py: Pillow, fontTools,
#                   DejaVu Sans Bold, the Noto faces of luxmips/tools/luxi18n.py)
#   make install    DESTDIR=/path: the binary, the assets, the packs and the catalogs lang/*.lang
#   make fpu-check  the MIPS object must not contain FPU instructions
TC = ../../../clean_dev/linux_modern/toolchain-7x/bin
CC_MIPS = $(TC)/mipsel-linux-gcc
OBJDUMP_MIPS = $(TC)/mipsel-buildroot-linux-gnu-objdump
CFLAGS_MIPS = -Os -march=74kc -std=gnu11 -Wall -Wextra -Wno-format-truncation -fno-strict-aliasing

luxpad: luxpad.c ../luxpadmap.h ../luxi18n.h
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -c luxpad.c -o build/luxpad.o
	$(CC_MIPS) -static -s -o $@ build/luxpad.o

assets: mkassets.py lang/*.lang
	python3 mkassets.py

install: luxpad
	install -D -m755 luxpad $(DESTDIR)/usr/local/bin/luxpad
	install -D -m644 luxpad.dat $(DESTDIR)/usr/share/luxmips/luxpad.dat
	install -d $(DESTDIR)/usr/share/luxmips/luxpad-lang $(DESTDIR)/usr/share/luxmips/lang/luxpad
	install -m644 luxpad-lang/*.lpt $(DESTDIR)/usr/share/luxmips/luxpad-lang/
	install -m644 lang/*.lang $(DESTDIR)/usr/share/luxmips/lang/luxpad/

fpu-check: luxpad
	@! $(OBJDUMP_MIPS) -d build/luxpad.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in luxpad"

clean:
	rm -rf build

.PHONY: assets install fpu-check clean
