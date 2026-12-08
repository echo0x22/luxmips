# LuxRetro: lightweight native libretro runner for VF320 / HiChip D3100.
TC = ../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-
CC_MIPS = $(TC)gcc
STRIP_MIPS = $(TC)strip
OBJDUMP_MIPS = $(TC)objdump

CFLAGS_MIPS = -O2 -march=74kc -msoft-float -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing
LDFLAGS_MIPS = -rdynamic -ldl -lm -Wl,-rpath,/usr/lib/luxretro -Wl,--dynamic-linker=/usr/lib/luxretro/ld-musl-mipsel-sf.so.1

CFLAGS_HOST = -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing
LDFLAGS_HOST = -rdynamic -ldl -lm

all: luxretro luxretro-host

luxretro: luxretro.c libretro.h font8x8.h ../luxpadmap.h ../luxgame.h
	$(CC_MIPS) $(CFLAGS_MIPS) -o $@ luxretro.c $(LDFLAGS_MIPS)
	$(STRIP_MIPS) $@

luxretro-host: luxretro.c libretro.h font8x8.h ../luxpadmap.h ../luxgame.h
	cc $(CFLAGS_HOST) -o $@ luxretro.c $(LDFLAGS_HOST)

fpu-check: luxretro
	@! $(OBJDUMP_MIPS) -d luxretro | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in luxretro"

clean:
	rm -f luxretro luxretro-host

.PHONY: all fpu-check clean

luxretro luxretro-host: ../luxmenu/gamepad_focus.h
