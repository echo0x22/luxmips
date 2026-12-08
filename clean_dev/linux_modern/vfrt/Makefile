# vfrt — firmware for the D3100's second CPU, and its Linux-side loader.
TC ?= ../toolchain-7x/bin/mipsel-linux-
CF := -mips32 -EL -msoft-float -mno-abicalls -fno-pic -G0 -ffreestanding -fno-builtin \
      -fno-stack-protector -O2 -Wall -Wextra

all: stage0.bin vfrt.bin vfrt-load

.PHONY: all r1-check install clean

stage0.bin: stage0.S
	$(TC)gcc $(CF) -c -o stage0.o stage0.S
	$(TC)ld -Ttext 0x84f70000 -e _start -o stage0.elf stage0.o
	$(TC)objcopy -O binary -j .text stage0.elf $@

# KERNELS: the kernel files of the image (vfrt_kernels[]). Default image: kernels_default.c (the merged
# table: demo 0x000, audio 0x100, menu 0x200) + its parts. An app's own image: KERNELS=my_kernels.c.
CUBE := ../../../luxmips/src/luxcube
KERNELS ?= kernels_default.c kernels_audio.c kernels_menu.c kernels_hdmi.c kernels_spd.c $(CUBE)/lc_scpu_kern.c
TP := ../../../scratchpad/third_party
ifneq ($(filter kernels_audio.c,$(KERNELS)),)
# the decoders, built for this core by ./build-audio-libs.sh
KINC  := -isystem include -I$(TP)/dl-faad2/faad2/include -I$(TP)/dl-opus/opus-1.5.2/include
KLIBS := $(TP)/dl-faad2/build-scpu/libfaad_scpu.a $(TP)/dl-opus/build-scpu/.libs/libopus.a
endif
KOBJS := $(patsubst %.c,k_%.o,$(notdir $(KERNELS)))
vfrt.bin: start.S main.c vfrt.h vfrt_rt.h vfrt_audio.h vfrt_hdmi.h vfrt_menu.h vfrt_spd.h vfrt.ld $(KERNELS) $(KLIBS) $(CUBE)/lc_spans.h $(CUBE)/lc_spans_types.h Makefile
	$(TC)gcc $(CF) -c -o start.o start.S
	$(TC)gcc $(CF) -c -o main.o main.c
	for k in $(KERNELS); do $(TC)gcc $(CF) -I. $(KINC) -DLC_SCPU_KERNEL -DLC_SCPU_RESIDENT -c -o k_$$(basename $$k .c).o $$k || exit 1; done
	$(TC)ld -T vfrt.ld --gc-sections -Map=vfrt.map -o vfrt.elf start.o main.o $(KOBJS) $(KLIBS) $$($(TC)gcc $(CF) -print-libgcc-file-name)
	@! grep -E "libgcc.a\((add|sub|mul|div|ge|le|lt|gt|eq|ne|unord|fix|floatsi|floatun|extend|trunc)[a-z]*[sd]f[0-9]?\.o\)" vfrt.map \
		|| { echo "floating point in the image: this core has no FPU"; exit 1; }
	$(TC)objcopy -O binary vfrt.elf $@
	@end=$$($(TC)nm vfrt.elf | awk '/ _image_end$$/{print $$1}'); \
	 echo "vfrt.bin: $$(stat -c %s $@) bytes, image + bss + stack up to 0x$$end (limit 0x850f0000)"; \
	 [ $$((0x$$end)) -le $$((0x850f0000)) ] || { echo "image too big"; exit 1; }

# the 24KE is MIPS32 Release 1: Release 2 instructions trap (libgcc of this toolchain has some)
r1-check: vfrt.bin
	@! $(TC)objdump -d vfrt.elf | grep -E '\s(ext|ins|seb|seh|wsbh|rotr|rotrv|di|ei|rdhwr|synci|rdpgpr|wrpgpr|mfhc1|mthc1|jalr\.hb|jr\.hb|lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.[a-z.]+|add\.[sd]|mul\.[sd]|div\.[sd])\s' \
		&& echo "r1-check: no MIPS32 Release 2 or FPU instructions in vfrt.elf"

vfrt-load: vfrt-load.c vfrt.h libvfrt.h
	$(TC)gcc -O2 -std=gnu11 -Wall -Wextra -static -o $@ vfrt-load.c
	$(TC)strip $@

# Prepare a LuxMIPS rootfs or distro/profile for the existing 15-vfrt boot hook.
install: all r1-check
	@test -n "$(DESTDIR)" || { echo "set DESTDIR to the LuxMIPS rootfs"; exit 1; }
	install -D -m 0755 vfrt-load "$(DESTDIR)/usr/local/bin/vfrt-load"
	install -D -m 0644 stage0.bin "$(DESTDIR)/usr/lib/vfrt/stage0.bin"
	install -D -m 0644 vfrt.bin "$(DESTDIR)/usr/lib/vfrt/vfrt.bin"

clean:
	rm -f *.o *.elf *.map vfrt.bin stage0.bin vfrt-load
