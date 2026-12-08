# luxanti = Luanti 5.18.0 (third-party source, not in the repo) + the la_*.cpp platform layer.
# Use /usr/bin/make. Targets:
#   luxanti        static soft-float MIPS binary for the projector (stripped)      [default]
#   deps           Luanti's libraries for MIPS (zlib, zstd, sqlite, libpng, libjpeg-turbo, freetype, LuaJIT)
#   dist           dist/: the files to install on the projector (with luxcdb, ../luxcdb: content downloads)
#   fetch          download Luanti, Minetest Game, the library sources (pinned)
#   check-softfloat  prove the MIPS binary has no FPU instructions
#   qemu-bench     benchmark under qemu-mipsel (CPU 24KEc: no FPU) with instruction counts
#   softfp-test    la_softfp.c against the laptop's hardware float
#   run-test       luxanti-run and the catalogue's rangeNN word (tools/test_run_range.sh)
ROOT    := ../../..
TP      := $(ROOT)/scratchpad/third_party
LT      ?= $(TP)/dl-luanti/luanti
MTG     ?= $(TP)/dl-luanti/minetest_game
DEPS    ?= $(TP)/dl-luanti/deps
LT_TAG  := 5.18.0
LT_COMMIT  := e8f12bf1b93245cfc479ea21787beb1ec472cce9
MTG_COMMIT := 9e895af6e9feb98332fa1a778001442f5669bc20
MUSL    ?= $(TP)/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
CROSS   := $(abspath $(MUSL))/bin/mipsel-linux-muslsf-
SYSROOT := build/sysroot
HOSTCC  ?= gcc

include sources.mk
OURS    := la_device la_driver la_fb la_input la_keys la_bench la_settings la_sound la_jpeg
OURS_C  := la_softfp la_sha256
HEADERS := luxanti.h la_irr.h ../luxvol/luxvol.h ../luxpadmap.h ../luxgame.h ../luxcube/lc_font.h

ARCH    := -march=74kc -mtune=74kc -msoft-float -mno-mips16 -mno-dsp -mno-dspr2 -fno-pic -mno-shared
OPT     ?= -O2
COMMON  := $(ARCH) $(OPT) -MMD -MP -ffunction-sections -fdata-sections -fno-ident -DNDEBUG -fno-math-errno
CXXSTD  := -std=gnu++17
INC_LIB := -I$(SYSROOT)/include -I$(SYSROOT)/include/luajit-2.1 -I$(SYSROOT)/include/freetype2 \
	   -Icompat -I$(LT)/lib/jsoncpp -I$(LT)/lib/gmp
INC_IRR := -I$(LT)/irr/include -I$(LT)/irr/src -I$(LT)/lib/tiniergltf -I$(LT)/src $(INC_LIB)
INC_LT  := -Iconfig -I$(LT)/src -I$(LT)/src/script -I$(LT)/irr/include -I$(LT)/lib/lstrpack \
	   -I$(LT)/lib/tiniergltf $(INC_LIB)
DEF_IRR := -D_IRR_POSIX_API_
DEF_LT  := -DUSE_CMAKE_CONFIG_H -DLUXANTI
# --wrap: the game clock stops in the system panel (la_device.cpp), heap accounting (la_bench.cpp)
WRAP    := -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
	   -Wl,--wrap=__clock_gettime64
LIBS    := -L$(SYSROOT)/lib -lluajit -lfreetype -lpng -ljpeg -lzstd -lsqlite3 -lz -latomic -lpthread -lm

OBJ := $(patsubst %.cpp,build/mips/lt/%.o,$(LT_IRR) $(LT_COMMON) $(LT_CLIENT)) \
       $(patsubst %.c,build/mips/lt/%.o,$(LT_CLIB)) build/mips/gen/builtin_files.o \
       $(OURS:%=build/mips/%.o) $(OURS_C:%=build/mips/%.o)
CLIENT_OBJ := $(patsubst %.cpp,build/mips/lt/%.o,$(LT_CLIENT))

all: luxanti

-include $(OBJ:.o=.d)

luxanti: build/mips/luxanti.unstripped
	$(CROSS)strip -o $@ $<
	@ls -l $@

build/mips/luxanti.unstripped: $(OBJ)
	$(CROSS)g++ -static -no-pie -Wl,--gc-sections $(WRAP) -o $@ $^ $(LIBS)

build/mips/lt/irr/%.o: $(LT)/irr/%.cpp build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)g++ $(CXXSTD) $(COMMON) $(DEF_IRR) $(INC_IRR) -w -c $< -o $@
$(CLIENT_OBJ): build/mips/lt/%.o: $(LT)/%.cpp build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)g++ $(CXXSTD) $(COMMON) $(DEF_LT) -DMT_BUILDTARGET=1 $(INC_LT) -w -c $< -o $@
build/mips/lt/%.o: $(LT)/%.cpp build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)g++ $(CXXSTD) $(COMMON) $(DEF_LT) $(INC_LT) -w -c $< -o $@
build/mips/lt/%.o: $(LT)/%.c build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)gcc $(COMMON) $(DEF_LT) $(INC_LT) -w -c $< -o $@
# (the table follows the patched files: patch 0007 changes builtin/init.lua, outside builtin/*/)
build/mips/gen/builtin_files.cpp: tools/gen_builtin_files.py $(wildcard $(LT)/builtin/*/*.lua) $(LT)/builtin/init.lua \
		build/patched.stamp
	@mkdir -p $(dir $@)
	python3 -I tools/gen_builtin_files.py $(LT) $@
build/mips/gen/builtin_files.o: build/mips/gen/builtin_files.cpp
	$(CROSS)g++ $(CXXSTD) $(COMMON) $(DEF_LT) $(INC_LT) -w -c $< -o $@
build/mips/la_sound.o: CLIENT_DEF := -DMT_BUILDTARGET=1
build/mips/%.o: %.cpp $(HEADERS) build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)g++ $(CXXSTD) $(COMMON) $(DEF_IRR) $(DEF_LT) $(CLIENT_DEF) -Iconfig $(INC_IRR) -Wall -Wextra -Wno-unused-parameter \
		-Wno-missing-field-initializers -Wno-sign-compare -c $< -o $@

build/mips/%.o: %.c build/deps.stamp build/patched.stamp
	@mkdir -p $(dir $@)
	$(CROSS)gcc $(COMMON) -std=gnu11 -Wall -Wextra -c $< -o $@

# la_sha256.c (replaces Luanti's OpenSSL-licensed lib/sha256) against FIPS 180 vectors
sha256-test: la_sha256.c tools/sha256_test.c compat/my_sha256.h
	mkdir -p build
	$(HOSTCC) -O2 -Wall -o build/sha256_test tools/sha256_test.c la_sha256.c
	build/sha256_test
	$(CROSS)gcc -O2 -static -o build/sha256_test-mips tools/sha256_test.c la_sha256.c
	$(QEMU) -cpu 24KEc build/sha256_test-mips

# soft-float routines (la_softfp.c) against the laptop's hardware float
softfp-test: la_softfp.c tools/softfp_test.c
	$(HOSTCC) -O2 -DLA_SOFTFP_TEST -o build/softfp_test tools/softfp_test.c la_softfp.c -lm
	build/softfp_test $(or $(N),100000000)

# Luanti changes we need (patches/, see README), applied once to the downloaded tree (idempotent)
PATCHES := $(sort $(wildcard patches/*.patch))
build/patched.stamp: $(PATCHES)
	mkdir -p build
	for p in $(PATCHES); do \
		if git -C $(LT) apply --check -R $(CURDIR)/$$p 2>/dev/null; then echo "already applied: $$p"; \
		else git -C $(LT) apply $(CURDIR)/$$p && echo "applied: $$p" || exit 1; fi; \
	done
	touch $@

deps: build/deps.stamp
build/deps.stamp: deps.sh
	./deps.sh $(DEPS) $(SYSROOT) $(CROSS)
	touch $@

# No FPU instruction may be in the projector binary (the 74Kc has none; each would trap).
FPU_RE := \b(lwc1|swc1|ldc1|sdc1|lwxc1|swxc1|ldxc1|sdxc1|mtc1|mfc1|mthc1|mfhc1|ctc1|cfc1|bc1[ft]l?|(add|sub|mul|div|abs|neg|mov|sqrt|recip|rsqrt|madd|msub|nmadd|nmsub|c\.[a-z]+|cvt\.[a-z]+|trunc\.[a-z]+|round\.[a-z]+|ceil\.[a-z]+|floor\.[a-z]+|mov[fnzt])\.(s|d|ps))\b
check-softfloat: build/mips/luxanti.unstripped luxanti
	@$(CROSS)readelf -h luxanti | grep -E 'Class|Machine|Flags'
	@$(CROSS)readelf -A luxanti | grep -E 'ISA|FP ABI|CPR1|ASEs'
	@if $(CROSS)readelf -l luxanti | grep -qE 'INTERP|DYNAMIC'; then echo "NOT static"; exit 1; \
	 else echo "static: no PT_INTERP, no PT_DYNAMIC"; fi
	@n=$$($(CROSS)objdump -d --no-show-raw-insn build/mips/luxanti.unstripped | grep -cE '$(FPU_RE)'); \
	 echo "FPU instructions in the binary: $$n"; test $$n -eq 0

# ---- what goes onto the projector ----
SHARE := dist/usr/share/games/luxanti
LITE_DROP := stairs farming walls xpanes carts boats tnt mtg_craftguide binoculars map butterflies \
	     fireflies weather env_sounds bones dungeon_loot keys
LUXCDB := ../luxcdb
dist: luxanti luxanti-run luanti.app $(wildcard game-mods/*/*) $(LUXCDB)/catalog/catalog.tsv
	$(MAKE) -C $(LUXCDB) luxcdb
	rm -rf dist
	mkdir -p dist/usr/local/bin dist/usr/share/luxmips/apps $(SHARE)/fonts $(SHARE)/textures $(SHARE)/games \
		dist/usr/share/luxcdb
	cp luxanti luxanti-run $(LUXCDB)/luxcdb dist/usr/local/bin/
	# ContentDB: the curated catalogue and the CA bundle (Mozilla roots as curl publishes them)
	cp $(LUXCDB)/catalog/catalog.tsv dist/usr/share/luxcdb/
	cp $(TP)/dl-luxcdb/cacert-2026-11-05.pem dist/usr/share/luxcdb/cacert.pem
	cp luanti.app dist/usr/share/luxmips/apps/
	cp -r $(LT)/builtin $(SHARE)/builtin
	cp -r $(LT)/textures/base $(SHARE)/textures/base
	cp $(LT)/fonts/Arimo-Regular.ttf $(LT)/fonts/Arimo-Bold.ttf $(LT)/fonts/Arimo-Italic.ttf \
	   $(LT)/fonts/Arimo-BoldItalic.ttf $(LT)/fonts/Arimo-LICENSE.txt \
	   $(LT)/fonts/Cousine-Regular.ttf $(LT)/fonts/Cousine-LICENSE.txt $(SHARE)/fonts/
	rsync -a --exclude .git --exclude .github --exclude screenshot.png --exclude '*.md' $(MTG)/ $(SHARE)/games/minetest/
	# the GUI images bigger than 64x64 at half size (the picture is 288x216; gui_formbg alone
	# is 1 MB decoded), the 9-slice border of the form background with them
	for f in $$(cd $(SHARE)/games/minetest && python3 -I -c 'import glob,struct; [print(p) for p in glob.glob("mods/*/textures/*.png") if (lambda d: d[16:24] and struct.unpack(">II", d[16:24])[0] > 64 and struct.unpack(">II", d[16:24])[1] > 64)(open(p,"rb").read(24))]'); do \
		magick "$(SHARE)/games/minetest/$$f" -resize 50% "PNG32:$(SHARE)/games/minetest/$$f" || exit 1; done
	sed -i 's/gui_formbg.png;true;10]/gui_formbg.png;true;5]/' $(SHARE)/games/minetest/mods/default/init.lua
	cp -r game-mods/luxanti_tune $(SHARE)/games/minetest/mods/
	# "Minetest Game (lite)": the same game (mods linked) without the mods that cost the most
	# memory: about 3 MB less heap, half the Lua heap (README)
	mkdir -p $(SHARE)/games/minetest_lite/mods
	sed 's/^title = .*/title = Minetest Game (lite)/' $(SHARE)/games/minetest/game.conf > $(SHARE)/games/minetest_lite/game.conf
	for m in $(SHARE)/games/minetest/mods/*; do n=$$(basename $$m); case " $(LITE_DROP) " in *" $$n "*) ;; \
		*) ln -s ../../minetest/mods/$$n $(SHARE)/games/minetest_lite/mods/$$n;; esac; done
	# sound effects: Ogg Vorbis decoded here (float-heavy) to raw mono S16 22050 Hz for la_sound.cpp
	mkdir -p $(SHARE)/pcm
	for f in $$(find $(MTG)/mods -path '*/sounds/*.ogg'); do \
		ffmpeg -loglevel error -i "$$f" -ac 1 -ar 22050 -f s16le "$(SHARE)/pcm/$$(basename "$$f" .ogg).pcm" || exit 1; done
	cp $(LT)/LICENSE.txt $(SHARE)/LICENSE.Luanti.txt
	cp $(MTG)/LICENSE.txt $(SHARE)/games/minetest/LICENSE.txt 2>/dev/null || true
	chmod 755 dist/usr/local/bin/*
	cd dist && tar czf ../luxanti-dist.tar.gz usr
	@du -sh dist/usr/share/games/luxanti dist/usr/local/bin/*

fetch:
	test -d $(LT) || (mkdir -p $(TP)/dl-luanti && git clone --depth 1 --branch $(LT_TAG) https://github.com/luanti-org/luanti.git $(LT))
	test "$$(git -C $(LT) rev-parse HEAD)" = $(LT_COMMIT)
	test -d $(MTG) || git clone https://github.com/luanti-org/minetest_game.git $(MTG)
	git -C $(MTG) checkout -q $(MTG_COMMIT)
	mkdir -p $(DEPS) && cd $(DEPS) && \
	for u in https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz \
		 https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz \
		 https://www.sqlite.org/2025/sqlite-amalgamation-3500400.zip \
		 https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.0.4/libjpeg-turbo-3.0.4.tar.gz \
		 https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz; do \
		test -f $$(basename $$u) || curl -sSfLO $$u; done; \
	test -f libpng-1.6.50.tar.gz || curl -sSfL -o libpng-1.6.50.tar.gz https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.50.tar.gz; \
	test -d luajit || git clone -q --branch v2.1 https://github.com/LuaJIT/LuaJIT.git luajit; \
	git -C luajit checkout -q 63c8f1a9b479ba5518cf6a170ff7729178bc3cfd; \
	sha256sum -c $(CURDIR)/deps.sha256
	test -x $(CROSS)gcc || $(MAKE) -C ../luxcube fetch

# ---- laptop: MIPS instructions per benchmark frame under QEMU (no-FPU CPU model) ----
# A fresh world (fixed seed) is generated in build/qemu-run; the camera turns for 20 s.
QEMU    ?= qemu-mipsel
QRUN    := build/qemu-run
build/la_icount.so: tools/la_icount.c
	mkdir -p build
	$(HOSTCC) -shared -fPIC -O2 $$(pkg-config --cflags glib-2.0) -o $@ $<
qemu-bench: build/mips/luxanti.unstripped build/la_icount.so
	rm -rf $(QRUN) && mkdir -p $(QRUN)/bin $(QRUN)/games $(QRUN)/worlds/bench $(QRUN)/pcm
	cp build/mips/luxanti.unstripped $(QRUN)/bin/luanti
	for d in builtin textures fonts; do ln -s $(abspath $(LT))/$$d $(QRUN)/$$d; done
	ln -s $(abspath $(MTG)) $(QRUN)/games/minetest
	printf 'fixed_map_seed = 20261116\n' > $(QRUN)/minetest.conf
	printf 'gameid = minetest\nbackend = sqlite3\nplayer_backend = sqlite3\nauth_backend = sqlite3\ncreative_mode = true\n' > $(QRUN)/worlds/bench/world.mt
	$(CROSS)nm -n build/mips/luxanti.unstripped > build/luxanti.nm
	a() { awk -v s=$$1 '$$3 == s { print $$1 }' build/luxanti.nm; }; \
	P="frame=$$(a la_qmark_frame),render=$$(a la_qmark_render),present=$$(a la_qmark_present)"; \
	P="$$P,presented=$$(a la_qmark_presented),end=$$(a la_qmark_end),profile=$(CURDIR)/build/qemu-profile.txt"; \
	cd $(QRUN) && LUANTI_USER_PATH=$$PWD LUXANTI_BENCH=20 LUXANTI_SOUND=0 $(QEMU) -cpu 24KEc \
		-plugin $(CURDIR)/build/la_icount.so,$$P ./bin/luanti --world worlds/bench --go 2>&1 | \
		tee ../qemu-bench.log | grep -E 'BENCH|memory|la_icount'
	f=$$(sed -n 's/.*la_icount: \([0-9]*\) frames measured.*/\1/p' build/qemu-bench.log); \
	python3 -I tools/la_profile.py build/qemu-profile.txt build/luxanti.nm $$f 30

clean:
	rm -rf build/mips dist luxanti luxanti-dist.tar.gz

run-test:
	sh tools/test_run_range.sh

.PHONY: all deps check-softfloat dist fetch clean softfp-test qemu-bench run-test

build/mips/la_input.o: ../luxmenu/gamepad_focus.h
