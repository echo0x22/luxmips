# LuxMIPS local Media player. `make install DESTDIR=<rootfs>` stages a MIPS binary.
BUILD_DIR ?= build
PREFIX ?= /usr/local
CAST := ../luxcast
VFH := ../../../clean_dev/linux_modern/vfh264
VFRT := ../../../clean_dev/linux_modern/vfrt
SOURCES := luxplay.c player_rx.h vplane.h vplane_coef.h build-rx.sh faad-dependency.sh \
           $(CAST)/lxrx.c $(CAST)/lxrx.h ../luxsound.h ../luxtempo.h $(CAST)/lxscreen.c $(CAST)/lxscreen.h \
           $(CAST)/lxui.c $(CAST)/lxui.h $(CAST)/lxfont.h $(CAST)/vplane.h $(CAST)/vplane_coef.h $(CAST)/vplane_coef_sharp.h \
           ../luxterm/qrcodegen.c ../luxterm/qrcodegen.h $(VFH)/vfh264.c $(VFH)/vfh264.h \
           ../luxmtp/mtp_stream.h ../luxpadmap.h \
           $(VFRT)/libvfrt.h $(VFRT)/vfrt.h $(VFRT)/vfrt_audio.h $(VFRT)/vfrt_audio_client.h

.PHONY: all install check soft
all: $(BUILD_DIR)/luxplay-rx

$(BUILD_DIR)/luxplay-rx: $(SOURCES)
	./build-rx.sh "$(BUILD_DIR)"

install: all
	install -D -m 0755 "$(BUILD_DIR)/luxplay-rx" "$(DESTDIR)$(PREFIX)/bin/luxplay"

check: $(SOURCES) test_player_rx.c
	HOST_TEST=1 ./build-rx.sh "$(BUILD_DIR)"
	ffmpeg -v error -y -f lavfi -i testsrc2=s=160x96:r=25 -f lavfi -i sine=frequency=440 \
		-t 2.4 -c:v libx264 -pix_fmt yuv420p -g 12 -bf 3 -c:a aac -ar 48000 -ac 2 \
		-movflags +faststart "$(BUILD_DIR)/check.mp4"
	LUXPLAY_LOG="$(abspath $(BUILD_DIR))/check.stages" "$(BUILD_DIR)/luxplay-rx-sim" \
		"$(BUILD_DIR)/check.mp4" >"$(BUILD_DIR)/check.log" 2>&1
	cat "$(BUILD_DIR)/check.log"
	grep -Eq '60 frames shown, 0 dropped; 60 submitted, 0 decode errors' "$(BUILD_DIR)/check.log"
	"$(BUILD_DIR)/test_player_rx" "$(BUILD_DIR)/check.mp4"
	LUXPLAY_SPEED=150 LUXPLAY_LOG=/dev/null "$(BUILD_DIR)/luxplay-rx-sim" "$(BUILD_DIR)/check.mp4" >"$(BUILD_DIR)/check150.log" 2>&1
	grep -Eq '60 frames shown, 0 dropped; 60 submitted, 0 decode errors; audio [0-9]+ packets, 0 late' "$(BUILD_DIR)/check150.log"
	# 2x with the projector's AAC decoding time (second CPU: 3.7 ms a packet, one in eight 15 ms):
	# decoding three packets per tempo step only when the FIFO ran dry gave 8 underruns here
	LUXPLAY_SPEED=200 LXRX_SIM_ADEC_US=3700 LXRX_SIM_ADEC_MAX_US=15000 LUXPLAY_LOG=/dev/null \
		"$(BUILD_DIR)/luxplay-rx-sim" "$(BUILD_DIR)/check.mp4" >"$(BUILD_DIR)/check200.log" 2>&1
	cat "$(BUILD_DIR)/check200.log"
	grep -Eq '60 frames shown, 0 dropped; 60 submitted, 0 decode errors; audio [0-9]+ packets, 0 late, [01] underruns' "$(BUILD_DIR)/check200.log"
	# A new speed or a seek restarts at the key frame before the place; in an open-GOP film that
	# is an I-picture, not an IDR: the fresh decoder waited for an IDR and showed nothing (black)
	ffmpeg -v error -y -f lavfi -i testsrc2=s=160x96:r=25 -f lavfi -i sine=frequency=440 \
		-t 4.8 -c:v libx264 -pix_fmt yuv420p -x264-params keyint=24:min-keyint=24:open-gop=1:bframes=3 \
		-c:a aac -ar 48000 -ac 2 -movflags +faststart "$(BUILD_DIR)/check-open.mp4"
	LUXPLAY_START_MS=2500 LUXPLAY_SPEED=200 LXRX_SIM_ADEC_US=3700 LXRX_SIM_ADEC_MAX_US=15000 LUXPLAY_LOG=/dev/null \
		"$(BUILD_DIR)/luxplay-rx-sim" "$(BUILD_DIR)/check-open.mp4" >"$(BUILD_DIR)/check-open.log" 2>&1
	cat "$(BUILD_DIR)/check-open.log"
	grep -Eq '[1-9][0-9] frames shown, [0-9] dropped; 66 submitted, 0 decode errors' "$(BUILD_DIR)/check-open.log"

soft:
	./build-soft.sh "$(BUILD_DIR)/soft"
