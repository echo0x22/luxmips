# luxmdns: answers <hostname>.local with the Wi-Fi address (static mipsel)
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
CFLAGS = -O2 -march=74kc -std=gnu11 -Wall -Wextra -Wno-format-truncation

.PHONY: all install clean
all: luxmdns

luxmdns: luxmdns.c
	$(CC_MIPS) $(CFLAGS) -static -s -o $@ luxmdns.c

install: luxmdns
	install -D -m 0755 luxmdns $(DESTDIR)/usr/local/bin/luxmdns

clean:
	rm -f luxmdns
