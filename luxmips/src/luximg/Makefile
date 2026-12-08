CC_MIPS = ../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-gcc
STRIP_MIPS = ../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-strip
SYSROOT = ../luxsurf/build/sysroot

CFLAGS_MIPS = -O2 -std=gnu11 -Wall -Wextra -Wno-format-truncation -march=74kc -mdspr2 -fno-pie -I$(SYSROOT)/include
LIBS_MIPS = $(SYSROOT)/lib/libjpeg.a $(SYSROOT)/lib/libpng16.a $(SYSROOT)/lib/libwebpdemux.a $(SYSROOT)/lib/libwebpdecoder.a $(SYSROOT)/lib/libz.a -lm

.PHONY: all clean host install

all: luximg

luximg: luximg.c
	$(CC_MIPS) $(CFLAGS_MIPS) -static -no-pie -o $@ $< $(LIBS_MIPS)
	$(STRIP_MIPS) $@

host: luximg-host

luximg-host: luximg.c
	cc -O2 -std=gnu11 -Wall -Wextra -Wno-format-truncation -o $@ $< -ljpeg -lpng -lwebpdemux -lwebpdecoder -lz -lm

install: luximg
	install -D -m 0755 luximg $(DESTDIR)/usr/local/bin/luximg

clean:
	rm -f luximg luximg-host
