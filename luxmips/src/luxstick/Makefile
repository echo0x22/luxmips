# SPDX-License-Identifier: GPL-2.0-only
# luxstick: the guard that lets the system stick go away and come back (see luxstick.c).
# The MIPS binary is static and small (musl): it runs from the initramfs, stays locked in RAM
# and must not need anything from the stick. The toolchain is the one luxcube's `make fetch`
# downloads (musl.cc mipsel-linux-muslsf).
ROOT  := ../../..
MUSL  ?= $(ROOT)/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
CROSS ?= $(abspath $(MUSL))/bin/mipsel-linux-muslsf-
CFLAGS := -Os -Wall -Wextra -std=gnu11

all: luxstick

luxstick: luxstick.c
	$(CROSS)gcc $(CFLAGS) -march=74kc -mno-dsp -msoft-float -static -o $@ $<
	$(CROSS)strip $@

luxstick-host: luxstick.c
	$(CC) $(CFLAGS) -g -o $@ $<

clean:
	rm -f luxstick luxstick-host

.PHONY: all clean
