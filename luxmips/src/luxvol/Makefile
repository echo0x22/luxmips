# luxvol: system volume, the volume keys and the on-screen bar (static mipsel)
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
CFLAGS = -O2 -march=74kc -std=gnu11 -Wall -Wextra -Wno-format-truncation

.PHONY: all install clean
all: luxvol

luxvol: luxvol.c luxvol.h
	$(CC_MIPS) $(CFLAGS) -static -s -o $@ luxvol.c

install: luxvol
	install -D -m 0755 luxvol $(DESTDIR)/usr/local/bin/luxvol

clean:
	rm -f luxvol
