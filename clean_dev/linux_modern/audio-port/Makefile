# Audio userland (vf-play, vf-audio-probe, vf-companiond, vf-companionctl, the libraries) and
# its tests, for the host or, with CC/AR/OUT set, for MIPS. `make check` runs the core suites,
# `make check-all` every suite. snd-vf320 itself is built from kernel/ by Kbuild.
CC ?= cc
AR ?= ar
OUT ?= build/host
CPPFLAGS += -Iinclude
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror
SRC = src/companion.c src/companion_fd.c
OBJ = $(SRC:src/%.c=$(OUT)/%.o)

.PHONY: all check clean
all: $(OUT)/libvfcompanion.a
all: $(OUT)/libvfaudio.a
all: $(OUT)/vf-audio-probe
all: $(OUT)/vf-play
all: $(OUT)/vf-companiond $(OUT)/vf-companionctl
all: $(OUT)/libvfcompanion_client.a
$(OUT):
	mkdir -p $@
$(OUT)/%.o: src/%.c include/vfcompanion.h | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(OUT)/libvfcompanion.a: $(OBJ)
	$(AR) rcs $@ $^
$(OUT)/audio_hw.o: src/audio_hw.c include/vfaudio_hw.h | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(OUT)/libvfaudio.a: $(OUT)/audio_hw.o
	$(AR) rcs $@ $^
$(OUT)/test_audio_hw: tests/test_audio_hw.c $(OUT)/libvfaudio.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/libvfaudio.a $(LDFLAGS) -o $@
$(OUT)/vf-audio-probe: src/audio_probe.c $(OUT)/libvfaudio.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/libvfaudio.a $(LDFLAGS) -o $@
LUXSOUND = ../../../luxmips/src/luxsound.h
$(OUT)/vf-play: src/vf_play.c include/vf_playback.h $(LUXSOUND) | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) -o $@
$(OUT)/test_audio_probe: tests/test_audio_probe.c src/audio_probe.c $(OUT)/libvfaudio.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/libvfaudio.a $(LDFLAGS) -o $@
.PHONY: check-probe
check-probe: $(OUT)/test_audio_probe
	$(OUT)/test_audio_probe
$(OUT)/test_kernel_release: tests/test_kernel_release.c src/companion_daemon.c src/companion_platform.c $(OUT)/companion_owner.o $(OUT)/companion_server.o $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/companion_owner.o $(OUT)/companion_server.o $(OUT)/libvfcompanion.a $(LDFLAGS) -o $@
.PHONY: check-release
check-release: $(OUT)/test_kernel_release
	$(OUT)/test_kernel_release
$(OUT)/test_companion: tests/test_companion.c $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/libvfcompanion.a $(LDFLAGS) -o $@
$(OUT)/test_companion_fd: tests/test_companion_fd.c $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(OUT)/libvfcompanion.a $(LDFLAGS) -pthread -o $@
$(OUT)/test_companion_owner: tests/test_companion_owner.c $(OUT)/companion_owner.o $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDFLAGS) -o $@
OWNER_OBJ = $(OUT)/companion_owner.o $(OUT)/companion_platform.o $(OUT)/companion_server.o
$(OWNER_OBJ): include/vfcompanion_owner.h
$(OUT)/owner_fixture: tests/owner_fixture.c $(OWNER_OBJ) $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDFLAGS) -o $@
$(OUT)/vf-companiond: src/companion_daemon.c $(OWNER_OBJ) $(OUT)/libvfcompanion.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDFLAGS) -o $@
$(OUT)/companion_client_api.o: include/vfcompanion_client.h
$(OUT)/libvfcompanion_client.a: $(OUT)/companion_client_api.o
	$(AR) rcs $@ $^
$(OUT)/vf-companionctl: src/companion_client.c $(OUT)/libvfcompanion_client.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDFLAGS) -o $@
$(OUT)/test_companion_client: tests/test_companion_client.c $(OUT)/libvfcompanion_client.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ $(LDFLAGS) -pthread -o $@
.PHONY: check-client
check-client: $(OUT)/test_companion_client
	$(OUT)/test_companion_client
.PHONY: check-owner
check-owner: $(OUT)/test_companion_owner $(OUT)/owner_fixture $(OUT)/vf-companionctl
	$(OUT)/test_companion_owner
	python3 tests/test_owner_pty.py --fixture $(OUT)/owner_fixture
$(OUT)/test_tone: tests/test_tone.c include/vf_tone.h include/vf_tone_coefficients.h | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) -lm -o $@
$(OUT)/test_spin: tests/test_spin.c kernel/vf320_spin.c kernel/vf320_spin.h | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) -o $@
$(OUT)/test_player_busy: tests/test_player_busy.c src/vf_play.c include/vf_playback.h $(LUXSOUND) | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -Wl,--wrap=open,--wrap=close,--wrap=ioctl $(LDFLAGS) -o $@
$(OUT)/test_player_stream: tests/test_player_stream.c src/vf_play.c include/vf_playback.h $(LUXSOUND) | $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -Wl,--wrap=open,--wrap=close,--wrap=ioctl,--wrap=read,--wrap=write,--wrap=poll,--wrap=mlockall,--wrap=sched_setscheduler $(LDFLAGS) -o $@
check: $(OUT)/test_companion $(OUT)/test_companion_fd $(OUT)/test_audio_hw $(OUT)/test_tone $(OUT)/test_spin $(OUT)/test_player_busy $(OUT)/test_player_stream
	$(OUT)/test_companion
	$(OUT)/test_companion_fd
	$(OUT)/test_audio_hw
	$(OUT)/test_tone
	$(OUT)/test_spin
	$(OUT)/test_player_busy
	$(OUT)/test_player_stream
# Every test target in this file, including the companion owner/client/diagnostic suites.
.PHONY: check-all
check-all: check check-probe check-release check-client check-owner check-diagnostic
clean:
	rm -rf build

# The installed vf-play: static glibc, stripped, for the 74Kc (DSP ASE rev 2 for luxsound's
# multiplies). fpu-check: luxsound.h's run-time code (init, conf, process), built alone with the
# same flags, has no FPU instruction (vf-play's own floats are in report(), printed once).
TOOLCHAIN ?= ../toolchain-7x/bin/mipsel-linux-
MIPS_OUT ?= build/mips-release
MIPS_CFLAGS = -O2 -march=74kc -mdspr2 -static
FPU_RE = \s(add|sub|mul|div|mov|cvt|c\.[a-z]+)\.(s|d)\s|\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1)\s
.PHONY: vf-play-mips fpu-check
vf-play-mips: $(MIPS_OUT)/vf-play
$(MIPS_OUT)/vf-play: src/vf_play.c include/vf_playback.h $(LUXSOUND)
	mkdir -p $(MIPS_OUT)
	$(TOOLCHAIN)gcc $(MIPS_CFLAGS) -Iinclude src/vf_play.c -o $@.unstripped
	$(TOOLCHAIN)strip -o $@ $@.unstripped
fpu-check: $(MIPS_OUT)/vf-play
	printf '#include "%s"\nint sound(struct luxsound *s, int16_t *p, int n)\n{ struct luxsound_cfg c; int d = luxsound_conf(&c, "/etc/luxaud.conf", "VF_PLAY"); c.night = n & 1; luxsound_init(s, &c); luxsound_night(s, d == 2); luxsound_process(s, p, n); return d; }\n' \
		"$(abspath $(LUXSOUND))" > $(MIPS_OUT)/luxsound_fpu.c
	$(TOOLCHAIN)gcc $(MIPS_CFLAGS) -c $(MIPS_OUT)/luxsound_fpu.c -o $(MIPS_OUT)/luxsound_fpu.o
	@n=$$($(TOOLCHAIN)objdump -d --no-show-raw-insn $(MIPS_OUT)/luxsound_fpu.o | grep -cE '$(FPU_RE)'); \
	echo "fpu-check: $$n FPU instructions in luxsound's code"; test "$$n" = 0
