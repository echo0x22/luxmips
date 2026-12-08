# Classic AirPlay video: luxairvideo (Go, soft-float) and luxairvideo-player (luxplay's loop with
# player/airplay-controls.patch), VIDEO-NOTICES, and the host / MIPS-simulation test builds.
BUILD ?= build
.DEFAULT_GOAL := all
CAST := ../../luxcast
FONT_BUILD := $(BUILD)
include ../font.mk
TC ?= $(abspath ../../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-)
CROSS_COMPILE ?= $(TC)
DEST := $(DESTDIR)/usr/local/lib/luxairplay
GOFLAGS := -tags nethttpomithttp2 -trimpath -buildvcs=false -ldflags "-s -w"
GOFILES := $(wildcard *.go) go.mod
PLAYER := player/build.sh tests/capture.c player/control.h player/airplay-controls.patch ../../luxplay/faad-dependency.sh $(FONT_HEADER) $(wildcard ../../luxplay/*.h ../../luxcast/*.h) ../../luxplay/luxplay.c ../../luxcast/lxrx.c ../../luxcast/lxscreen.c ../../luxcast/lxui.c ../../luxterm/qrcodegen.c ../../luxterm/qrcodegen.h $(wildcard ../../../../clean_dev/linux_modern/vfh264/vfh264.[ch])

.PHONY: all host mips-sim install check
all: $(BUILD)/luxairvideo $(BUILD)/luxairvideo-player $(BUILD)/VIDEO-NOTICES
$(BUILD)/luxairvideo: $(GOFILES)
	@mkdir -p $(@D)
	CGO_ENABLED=0 GOOS=linux GOARCH=mipsle GOMIPS=softfloat go build $(GOFLAGS) -o $@ .
$(BUILD)/luxairvideo-player: $(PLAYER)
	CROSS_COMPILE="$(CROSS_COMPILE)" sh player/build.sh "$(@D)" "$(abspath $(dir $(FONT_HEADER)))"
host: $(BUILD)/host/luxairvideo $(BUILD)/host/luxairvideo-player
$(BUILD)/host/luxairvideo: $(GOFILES)
	@mkdir -p $(@D)
	CGO_ENABLED=0 go build $(GOFLAGS) -o $@ .
$(BUILD)/host/luxairvideo-player: $(PLAYER)
	AIRVIDEO_BUILD=host sh player/build.sh "$(@D)" "$(abspath $(dir $(FONT_HEADER)))"
mips-sim: $(BUILD)/mips-sim/luxairvideo-player $(BUILD)/luxairvideo
	cp $(BUILD)/luxairvideo $(BUILD)/mips-sim/luxairvideo
$(BUILD)/mips-sim/luxairvideo-player: $(PLAYER)
	AIRVIDEO_BUILD=mips-sim CROSS_COMPILE="$(CROSS_COMPILE)" sh player/build.sh "$(@D)" "$(abspath $(dir $(FONT_HEADER)))"
INTER_OFL := $(or $(wildcard ../../../../licenses/OFL-1.1-Inter.txt),../../../../oss/linux/licenses/OFL-1.1-Inter.txt)
$(BUILD)/VIDEO-NOTICES: notices.sh $(INTER_OFL) $(BUILD)/luxairvideo-player
	sh notices.sh "$(INTER_OFL)" > $@.tmp && mv $@.tmp $@
install: all
	test -n "$(DESTDIR)"
	install -d "$(DEST)"
	install -m755 $(BUILD)/luxairvideo $(BUILD)/luxairvideo-player "$(DEST)/"
	install -m644 $(BUILD)/VIDEO-NOTICES "$(DEST)/"

$(BUILD)/silent.mp4:
	@mkdir -p $(@D)
	ffmpeg -nostdin -v error -f lavfi -i testsrc2=s=320x180:r=25 -t 4 -an -c:v libx264 -g 25 -bf 2 -pix_fmt yuv420p -movflags +faststart -y $@
check: host mips-sim $(BUILD)/silent.mp4
	go test ./...
	python3 tests/e2e.py $(BUILD)/host/luxairvideo $(BUILD)/silent.mp4 $(BUILD)/check-host $(CLIENT_ARG)
	python3 tests/e2e.py $(BUILD)/mips-sim/luxairvideo $(BUILD)/silent.mp4 $(BUILD)/check-mips $(CLIENT_ARG)
