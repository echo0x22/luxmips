# SPDX-License-Identifier: GPL-2.0-only
CROSS ?= ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
CC_MIPS := $(CROSS)gcc
STRIP_MIPS := $(CROSS)strip
CFLAGS := -O2 -std=gnu11 -Wall -Wextra -Wno-format-truncation

all: luxmtp

luxmtp: luxmtp.c
	$(CC_MIPS) $(CFLAGS) -march=74kc -static -o $@ $<
	$(STRIP_MIPS) $@

host: luxmtp.c
	cc $(CFLAGS) -o luxmtp-host $<

clean:
	rm -f luxmtp luxmtp-host

.PHONY: all host clean
