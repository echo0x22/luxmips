# luxhdmi (HDMI input control and viewer) for the projector, the hdmi-rx kernel module, and
# host + QEMU checks of the audio worker, presentation tickets, tile flip and sharpness.
CC_MIPS ?= ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
VFRT = ../../../clean_dev/linux_modern/vfrt
DRIVER = ../../../clean_dev/linux_modern/hdmi-rx
KERNEL_TREE ?= ../../../clean_dev/linux_modern/worktrees/linux-7.4-rc5
PROFILE = ../../distro/profile/etc/lux.d

all: luxhdmi

PLAYBACK = ../../../clean_dev/linux_modern/audio-port/include/vf_playback.h
luxhdmi: luxhdmi.c $(DRIVER)/hdmirx_present.h hdmi_audio.c hdmi_audio.h $(PLAYBACK) ../luxsound.h hdmi_1080_filter.h hdmi_status.h hdmi_sharpness.h hdmi_sharpness_hw.h tile_flip.h $(VFRT)/vfrt_hdmi_client.h $(VFRT)/vfrt_hdmi.h $(VFRT)/libvfrt.h $(VFRT)/vfrt.h ../luxplay/vplane.h ../luxplay/vplane_coef.h ../luxcast/vplane_coef_sharp.h
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -march=74kc -static -s -pthread -o $@ luxhdmi.c hdmi_audio.c

# test_audio checks that the samples reach the card byte for byte: without the sound stage
# (luxsound.h has its own tests in ../test_luxsound.c)
check-audio:
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && \
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -pthread test_audio.c -o "$$out/test" && LUXHDMI_DSP=0 "$$out/test" && \
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -Werror -march=74kc -static -pthread test_audio.c -o "$$out/test-mips" && \
	LUXHDMI_DSP=0 qemu-mipsel-static -cpu 74Kf "$$out/test-mips"

# luxsound.h's run-time code with luxhdmi's flags (glibc, hard-float ABI): no FPU instruction
FPU_RE = \s(add|sub|mul|div|mov|cvt|c\.[a-z]+)\.(s|d)\s|\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1)\s
fpu-check:
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && \
	printf '#include "%s"\nint sound(struct luxsound *s, int16_t *p, int n)\n{ struct luxsound_cfg c; int d = luxsound_conf(&c, "/etc/luxaud.conf", "LUXHDMI"); luxsound_init(s, &c); luxsound_night(s, n & 1); luxsound_process(s, p, n); return d; }\n' \
		"$(abspath ../luxsound.h)" > "$$out/fpu.c" && \
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -march=74kc -c "$$out/fpu.c" -o "$$out/fpu.o" && \
	n=$$($(dir $(CC_MIPS))mipsel-linux-objdump -d --no-show-raw-insn "$$out/fpu.o" | grep -cE '$(FPU_RE)'); \
	echo "fpu-check: $$n FPU instructions in luxsound's code"; test "$$n" = 0

check-present:
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && \
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -pthread test_present.c hdmi_audio.c -o "$$out/test" && "$$out/test" && \
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-function -march=74kc -static -pthread test_present.c hdmi_audio.c -o "$$out/test-mips" && \
	qemu-mipsel-static -cpu 74Kf "$$out/test-mips"

check-tile-flip:
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && \
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror test_tile_flip.c -o "$$out/test" && "$$out/test" && \
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -Werror -march=74kc -static test_tile_flip.c -o "$$out/test-mips" && \
	qemu-mipsel-static -cpu 74Kf "$$out/test-mips"

check-sharpness:
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && \
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror test_sharpness.c -o "$$out/test" && "$$out/test" && \
	$(CC_MIPS) -std=gnu11 -O2 -Wall -Wextra -Werror -march=74kc -static test_sharpness.c -o "$$out/test-mips" && \
	qemu-mipsel-static -cpu 74Kf "$$out/test-mips"

module:
	KDIR="$(abspath $(KERNEL_TREE))" $(DRIVER)/build.sh

install: luxhdmi module
	test -n "$(DESTDIR)"
	install -Dm755 luxhdmi "$(DESTDIR)/usr/local/bin/luxhdmi"
	install -Dm644 "$(DRIVER)/hc16xx-hdmirx.ko" "$(DESTDIR)/lib/modules/$$(cat $(KERNEL_TREE)/include/config/kernel.release)/extra/hc16xx-hdmirx.ko"
	install -Dm755 "$(PROFILE)/52-hdmi.sh" "$(DESTDIR)/etc/lux.d/52-hdmi.sh"

.PHONY: all module install check-audio check-present check-tile-flip check-sharpness fpu-check
