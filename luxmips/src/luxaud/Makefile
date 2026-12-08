CC_MIPS = ../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-gcc
STRIP_MIPS = ../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-strip
FF = ../../../scratchpad/luxaud-ffmpeg

CFLAGS_MIPS = -O2 -std=gnu11 -Wall -Wextra -Wno-format-truncation -march=74kc -mdspr2 -fno-pie -I$(FF)/include
LIBS_MIPS = $(FF)/lib/libavformat.a $(FF)/lib/libavcodec.a $(FF)/lib/libswresample.a $(FF)/lib/libavutil.a -lm -lpthread

HOSTCC ?= cc
CHECK  ?= build-check

.PHONY: all clean install check fpu-check tools

all: luxaud

# FFmpeg 8.1.3, audio only (build-ffmpeg.sh); built once into the scratchpad
$(FF)/lib/libavcodec.a:
	./build-ffmpeg.sh "$(abspath $(FF))" "$(abspath $(dir $(CC_MIPS)))/mipsel-linux-muslsf-"

luxaud: luxaud.c luxaud_proto.h ../luxsound.h ../luxtempo.h $(FF)/lib/libavcodec.a
	$(CC_MIPS) $(CFLAGS_MIPS) -static -no-pie -o $@ $< $(LIBS_MIPS)
	$(STRIP_MIPS) $@

# host tests of the sound stages (luxsound with UBSan: an overflow fails the test), and
# luxsound's tests again as the projector runs them (the DSP ASE code path) under qemu-mipsel
check: tools
	mkdir -p $(CHECK)
	$(HOSTCC) -O2 -Wall -Wextra -fsanitize=undefined -fno-sanitize-recover=all -o $(CHECK)/test_luxsound ../test_luxsound.c -lm
	$(HOSTCC) -O2 -Wall -o $(CHECK)/test_luxtempo ../test_luxtempo.c -lm
	$(CHECK)/test_luxsound
	$(CHECK)/test_luxtempo
	$(CC_MIPS) -O2 -Wall -Wextra -march=74kc -mdspr2 -static -o $(CHECK)/test_luxsound.mips ../test_luxsound.c -lm
	qemu-mipsel -cpu 74Kf $(CHECK)/test_luxsound.mips | tail -1 | grep -qx "all passed" && echo "test_luxsound (MIPS, DSP ASE): all passed"

# luxsound_wav: a WAV through luxsound on the laptop (render candidates with the real code)
tools:
	mkdir -p $(CHECK)
	$(HOSTCC) -O2 -Wall -Wextra -o $(CHECK)/luxsound_wav tools/luxsound_wav.c -lm

# the soft-float toolchain never emits FPU instructions; this proves it for the binary
FPU_RE = \s(add|sub|mul|div|mov|cvt|c\.[a-z]+)\.(s|d)\s|\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1)\s
fpu-check: luxaud
	@n=$$($(dir $(CC_MIPS))mipsel-linux-muslsf-objdump -d --no-show-raw-insn luxaud | grep -cE '$(FPU_RE)'); \
	echo "fpu-check: $$n FPU instructions in luxaud"; test "$$n" = 0

install: luxaud
	install -D -m 0755 luxaud $(DESTDIR)/usr/local/bin/luxaud

clean:
	rm -f luxaud
