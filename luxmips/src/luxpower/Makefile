# luxpower: sleep, wake and power off, and the panel keys (README.md). Use /usr/bin/make.
#   make            luxpower (static mipsel) and luxpower-host (registers in files, for the tests)
#   make test       test/test_luxpower.py: sleep, wake, off and the panel keys against the host build
#   make fpu-check  the MIPS object must not contain FPU instructions
TC = ../../../clean_dev/linux_modern/toolchain-7x/bin
CC_MIPS = $(TC)/mipsel-linux-gcc
OBJDUMP_MIPS = $(TC)/mipsel-buildroot-linux-gnu-objdump
CFLAGS_COMMON = -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing -D_GNU_SOURCE
CFLAGS_MIPS = -Os -march=74kc $(CFLAGS_COMMON)
CFLAGS_HOST = -O1 -g -DLUXPOWER_HOST -fsanitize=address,undefined $(CFLAGS_COMMON)

all: luxpower luxpower-host

luxpower: luxpower.c
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -c luxpower.c -o build/luxpower.o
	$(CC_MIPS) -static -s -o $@ build/luxpower.o

luxpower-host: luxpower.c
	$(CC) $(CFLAGS_HOST) -o $@ luxpower.c

test: luxpower-host
	python3 test/test_luxpower.py

fpu-check: luxpower
	@$(OBJDUMP_MIPS) -d build/luxpower.o > /dev/null
	@! $(OBJDUMP_MIPS) -d build/luxpower.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in luxpower"

clean:
	rm -rf build luxpower luxpower-host

.PHONY: all test fpu-check clean
