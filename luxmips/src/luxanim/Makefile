# luxanim: plays an LXA1 delta-frame animation on /dev/fb0 (static mipsel)
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
CFLAGS = -O2 -march=74kc -std=gnu11 -Wall -Wextra -Wno-format-truncation

.PHONY: all install clean
all: luxanim

luxanim: luxanim.c
	$(CC_MIPS) $(CFLAGS) -static -s -o $@ luxanim.c

install: luxanim
	install -D -m 0755 luxanim $(DESTDIR)/usr/local/bin/luxanim

clean:
	rm -f luxanim
