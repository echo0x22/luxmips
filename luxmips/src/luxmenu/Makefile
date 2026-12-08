# LuxMenu: `make` builds the projector binary (static MIPS) and the host simulation.
#   make luxmenud       the projector binary: static mipsel (GCC 14 from the repo)
#   make sim            host build + every scripted screen into scratchpad/luxmenu-sim/
#   make assets         luxmenu.dat from the design generator (~25 s, Pillow + raqm, numpy, scipy, lz4)
#   make fpu-check      the MIPS objects must not contain FPU instructions
#   make check-luanti   Games > Luanti and the store in the simulation (check-luanti-mips: also under qemu)
# Use /usr/bin/make (as luxdoom).
CC_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
OBJDUMP_MIPS = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-buildroot-linux-gnu-objdump
# the second CPU's firmware interface (libvfrt.h, vfrt_menu.h: the drift at rest, see soft.c)
VFRT = ../../../clean_dev/linux_modern/vfrt
CFLAGS_MIPS = -O2 -march=74kc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing -I$(VFRT)
CFLAGS_HOST = -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing -DLUXMENU_SIM -I$(VFRT)
SIMDIR = ../../../scratchpad/luxmenu-sim

NET = ../../../clean_dev/linux_modern/golden-port
NET_SRC = $(NET)/src/network_state.c $(NET)/src/wpa_control.c
LVGL = ../../../SDK-rtos/components/liblvgl/source/lvgl
JPEG_DIR = $(LVGL)/src/extra/libs/sjpg
PHOTO_SRC = $(NET)/src/photo.c build/tjpgd_linux.c $(LVGL)/src/extra/libs/png/lodepng.c $(LVGL)/src/misc/lv_mem.c
PHOTO_CPP = -I$(LVGL) -I$(NET) -I$(JPEG_DIR) -DLV_CONF_INCLUDE_SIMPLE -DLV_KCONFIG_IGNORE -DLODEPNG_NO_COMPILE_DISK -DLODEPNG_NO_COMPILE_ENCODER -DLODEPNG_MAX_ALLOC=16777216
PHOTO_FLAGS = $(PHOTO_CPP) -ffunction-sections -fdata-sections
COMMON = i18n.c sound.c keyboard.c lamp.c geometry.c picture.c wifi.c games.c luanti.c luanti_ui.c gfx.c viz.c soft.c assets.c sys.c apps.c ui.c power.c disp_common.c main.c
QR = ../luxterm/qrcodegen.c
HDRS = ../luxsound.h $(wildcard ui/*.c) viz.h keymap.h gamepad_focus.h i18n.h sound.h power.h luanti.h ../luxcdb/luxcdb_proto.h ../luxaud/luxaud_proto.h ../luxcopy/luxcopy_proto.h ../luxhdmi/hdmi_status.h ../luxhdmi/hdmi_sharpness.h keyboard.h $(NET)/include/vfphoto.h lamp.h geometry.h settings_file.h picture.h $(NET)/include/vfnet.h wifi.h games.h lm.h ../luxterm/qrcodegen.h ../luxcast/lxlatency.h disp.h ../luxcast/vplane.h ../luxcast/vplane_coef.h ../luxcast/vplane_coef_sharp.h ../luxvol/luxvol.h ../luxpadmap.h $(VFRT)/libvfrt.h $(VFRT)/vfrt.h $(VFRT)/vfrt_menu.h

all: luxmenud luxmenu-sim

luxmenud: $(COMMON) $(QR) $(NET_SRC) $(PHOTO_SRC) disp_dev.c input_dev.c $(HDRS)
	mkdir -p build
	for f in $(COMMON) disp_dev.c input_dev.c; do \
		$(CC_MIPS) $(CFLAGS_MIPS) -I$(NET)/include -c $$f -o build/$${f%.c}.o || exit 1; done
	for f in $(NET_SRC) $(PHOTO_SRC); do $(CC_MIPS) $(CFLAGS_MIPS) $(PHOTO_FLAGS) -I$(NET)/include -c $$f -o build/$$(basename $$f .c).o || exit 1; done
	$(CC_MIPS) $(CFLAGS_MIPS) -c $(QR) -o build/qrcodegen.o
	$(CC_MIPS) -static -s -pthread -o $@ $(addprefix build/,$(COMMON:.c=.o)) build/qrcodegen.o $(addprefix build/,$(notdir $(NET_SRC:.c=.o) $(PHOTO_SRC:.c=.o))) -Wl,--gc-sections build/disp_dev.o build/input_dev.o

luxmenu-sim: $(COMMON) $(QR) $(NET_SRC) $(PHOTO_SRC) disp_sim.c input_sim.c $(HDRS)
	$(CC) $(CFLAGS_HOST) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -pthread -o $@ $(COMMON) $(QR) $(NET_SRC) $(PHOTO_SRC) disp_sim.c input_sim.c -lz

# the simulation built for MIPS (run under qemu-mipsel): its frames must equal the host build's
luxmenu-sim-mips: $(COMMON) $(QR) $(NET_SRC) $(PHOTO_SRC) disp_sim.c input_sim.c $(HDRS)
	$(CC_MIPS) $(CFLAGS_MIPS) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -DLUXMENU_SIM -DLUXMENU_NO_ZLIB -static -pthread -o $@ $(COMMON) $(QR) $(NET_SRC) $(PHOTO_SRC) disp_sim.c input_sim.c

build/tjpgd_linux.c: $(JPEG_DIR)/tjpgd.c $(NET)/tools/prepare_decoder.py
	python3 $(NET)/tools/prepare_decoder.py $< $@

# LVGL (lodepng, TJpgDec, lv_mem) comes from outside this directory: say so when it is not there
$(JPEG_DIR)/tjpgd.c $(LVGL)/src/extra/libs/png/lodepng.c $(LVGL)/src/misc/lv_mem.c:
	@echo "luxmenu: no LVGL 8.3 sources at $(LVGL)" >&2
	@echo "luxmenu: git clone --depth 1 -b v8.3.2 https://github.com/lvgl/lvgl DIR, then make LVGL=DIR" >&2
	@false

luxmenu.dat: mkassets.py ../../tools/design/luxmenu_mock.py
	python3 mkassets.py $@

assets: luxmenu.dat

langs:
	python3 mklang.py

sounds:
	python3 mksounds.py

fpu-check: luxmenud
	@$(OBJDUMP_MIPS) -d build/*.o > /dev/null	# (a missing objdump must fail, not pass as "nothing found")
	@! $(OBJDUMP_MIPS) -d build/*.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in the LuxMenu objects"

check-present: sim/test_present.c disp_common.c lm.h disp.h
	mkdir -p build
	$(CC) -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -o build/test-present $<
	build/test-present

# soft.c on a display with reduced pages and a second CPU (as the projector's): page bookkeeping,
# paused fades, the pace of the drift at rest, drift pages from the second CPU's own kernel; with
# the sanitizers, as these paths do not run in luxmenu-sim
.PHONY: check-soft-pages
check-soft-pages: sim/test_soft_pages.c soft.c disp_common.c lm.h disp.h ../luxcast/vplane.h $(VFRT)/kernels_menu.c $(VFRT)/vfrt_menu.h
	mkdir -p build
	$(CC) -O1 -g -std=gnu11 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-strict-aliasing -I$(VFRT) -DVFRT_TEST -o build/test-soft-pages sim/test_soft_pages.c disp_common.c $(VFRT)/kernels_menu.c
	build/test-soft-pages
	$(CC) -O1 -g -std=gnu11 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-strict-aliasing -I$(VFRT) -DVFRT_TEST -DTEST_DRIFT_STORE -o build/test-soft-pages-drift sim/test_soft_pages.c disp_common.c $(VFRT)/kernels_menu.c
	build/test-soft-pages-drift

.PHONY: check-screen-transition
check-screen-transition: luxmenu-sim luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_screen_transition.py "$$out"

# the Settings remote routes and what they save, on the host and as a 74Kf under qemu-mipsel-static
.PHONY: check-settings
check-settings: luxmenu-sim luxmenu-sim-mips luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_settings.py "$$out"

# HDMI entry, retry, direct output and sharpness in both display modes (host)
.PHONY: check-hdmi
check-hdmi: luxmenu-sim luxmenu.dat
	sh sim/test_hdmi.sh

build/qr-matrix: sim/qr_matrix.c $(QR) ../luxterm/qrcodegen.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o $@ sim/qr_matrix.c $(QR)

# the pairing QR and the OK hold of Settings > Network > details (host; zbarimg also decodes it when installed)
.PHONY: check-pairing
check-pairing: luxmenu-sim luxmenu.dat build/qr-matrix
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_pairing.py "$$out"

# the phone's laser dot and Center ("laser X Y", "laser off", "pointer center" from luxremote), both display modes (host)
.PHONY: check-laser check-power check-firstrun check-youtube
check-laser: luxmenu-sim luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_laser.py "$$out"

check-power: luxmenu-sim luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_power.py "$$out"

check-firstrun: luxmenu-sim luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_firstrun.py "$$out"

check-youtube: luxmenu-sim luxmenu.dat
	@out=$$(mktemp -d) && trap 'rm -rf "$$out"' EXIT && python3 sim/test_youtube.py "$$out"

# Games > Luanti and its store (luxanti/DESIGN-content.md 17.3): scripted scenes against a stand-in
# luxcdb; screens in scratchpad/luxmenu-luanti/. check-luanti-mips: the host and the MIPS build (qemu)
LUANTI_OUT = ../../../scratchpad/luxmenu-luanti
.PHONY: check-luanti check-luanti-mips
check-luanti: luxmenu-sim luxmenu.dat
	python3 sim/test_luanti.py $(LUANTI_OUT)
check-luanti-mips: luxmenu-sim luxmenu-sim-mips luxmenu.dat
	python3 sim/test_luanti.py $(LUANTI_OUT) --mips

APP_SETTINGS_SRC = $(filter-out apps.c main.c,$(COMMON)) $(QR) $(NET_SRC) $(PHOTO_SRC) sim/test_app_settings.c disp_sim.c input_sim.c

build/test-app-settings: $(APP_SETTINGS_SRC) apps.c $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS_HOST) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -pthread -o $@ $(APP_SETTINGS_SRC) -lz

check-app-settings: build/test-app-settings luxmenu.dat
	@root=$$(mktemp -d) && trap 'rm -rf "$$root"' EXIT && sh sim/mkroot.sh "$$root" && build/test-app-settings "$$root"

build/test-app-settings-mips: $(APP_SETTINGS_SRC) apps.c $(HDRS)
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -DLUXMENU_SIM -DLUXMENU_NO_ZLIB -static -pthread -o $@ $(APP_SETTINGS_SRC)

check-app-settings-mips: build/test-app-settings-mips luxmenu.dat
	@root=$$(mktemp -d) && trap 'rm -rf "$$root"' EXIT && sh sim/mkroot.sh "$$root" && qemu-mipsel-static -cpu 74Kf build/test-app-settings-mips "$$root"

BOOT_FRAME_SRC = $(filter-out main.c,$(COMMON)) $(QR) $(NET_SRC) $(PHOTO_SRC) sim/test_boot_frame.c disp_sim.c input_sim.c

build/test-boot-frame: $(BOOT_FRAME_SRC) main.c $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS_HOST) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -pthread -o $@ $(BOOT_FRAME_SRC) -lz

build/test-boot-frame-mips: $(BOOT_FRAME_SRC) main.c $(HDRS)
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) $(PHOTO_FLAGS) -Wl,--gc-sections -I$(NET)/include -DLUXMENU_SIM -DLUXMENU_NO_ZLIB -static -pthread -o $@ $(BOOT_FRAME_SRC)

check-boot-intro: build/test-boot-frame luxmenu.dat
	python3 sim/test_boot_intro.py --display $<

check-boot-intro-mips: build/test-boot-frame-mips luxmenu.dat
	python3 sim/test_boot_intro.py --cc "$(CC_MIPS) -static" --runner "qemu-mipsel-static -cpu 74Kf" --display $<

.PHONY: check-boot-intro check-boot-intro-mips

check-keyboard: sim/test_keyboard.c keyboard.c keyboard.h lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o build/test-keyboard sim/test_keyboard.c
	build/test-keyboard

check-lamp: sim/test_lamp.c lamp.c lamp.h settings_file.h lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o build/test-lamp sim/test_lamp.c
	build/test-lamp --roundtrip

check-geometry: sim/test_geometry.c geometry.c geometry.h settings_file.h lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o build/test-geometry sim/test_geometry.c
	build/test-geometry --roundtrip

check-picture: sim/test_picture.c picture.c picture.h settings_file.h lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o build/test-picture sim/test_picture.c
	build/test-picture --roundtrip

.PHONY: check-sound
check-sound: sim/test_sound.c sound.c sound.h settings_file.h lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -o build/test-sound sim/test_sound.c
	build/test-sound

# the music player's picture alone: PPM frames of a made-up track, or its cost per frame (--time)
viz-preview: sim/viz_preview.c viz.c viz.h
	mkdir -p build
	$(CC) -O2 -g -std=gnu11 -Wall -Wextra -o build/viz-preview sim/viz_preview.c viz.c

sim: luxmenu-sim luxmenu.dat
	./sim/run.sh

clean:
	rm -rf build luxmenud luxmenu-sim luxmenu-sim-mips

# (sounds: the directory of that name exists, so without this make calls it up to date)
.PHONY: all assets langs sounds fpu-check check-present check-app-settings check-app-settings-mips check-keyboard check-lamp check-geometry check-picture sim clean

build/test-sys-run: sim/test_sys_run.c sys.c $(HDRS)
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -pthread -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ sim/test_sys_run.c sys.c

build/test-sys-run-mips: sim/test_sys_run.c sys.c $(HDRS)
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -DLUXMENU_SIM -pthread -static -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ sim/test_sys_run.c sys.c

check-sys-run: build/test-sys-run
	@set -e; $< normal; pids=""; for c in closed chatty inherited query; do $< $$c & pids="$$pids $$!"; done; \
	result=0; for p in $$pids; do wait $$p || result=1; done; exit $$result

.PHONY: check-sys-run

build/test-app-exit: sim/test_app_exit.c apps.c lm.h
	mkdir -p build
	$(CC) $(CFLAGS_HOST) -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ $<

build/test-app-exit-mips: sim/test_app_exit.c apps.c lm.h
	mkdir -p build
	$(CC_MIPS) $(CFLAGS_MIPS) -static -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ $<

check-app-exit: build/test-app-exit
	$<

check-app-exit-mips: build/test-app-exit-mips
	qemu-mipsel-static -cpu 74Kf $<

.PHONY: check-app-exit check-app-exit-mips
