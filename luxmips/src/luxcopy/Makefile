# luxcopy: a copy in the background for LuxMenu's Files screen (static mipsel; host build for the test)
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
CFLAGS = -O2 -std=gnu11 -Wall -Wextra -Wno-unused-function -Wno-format-truncation

.PHONY: all check install clean
all: luxcopy

luxcopy: luxcopy.c luxcopy_proto.h ../luxmtp/mtp_stream.h
	$(CC_MIPS) $(CFLAGS) -march=74kc -static -s -pthread -o $@ luxcopy.c

build/luxcopy-host: luxcopy.c luxcopy_proto.h ../luxmtp/mtp_stream.h
	mkdir -p build
	$(CC) $(CFLAGS) -g -fsanitize=address,undefined -pthread -o $@ luxcopy.c

check: build/luxcopy-host test_luxcopy.py
	python3 test_luxcopy.py build/luxcopy-host

install: luxcopy
	install -D -m 0755 luxcopy $(DESTDIR)/usr/local/bin/luxcopy

clean:
	rm -rf luxcopy build
