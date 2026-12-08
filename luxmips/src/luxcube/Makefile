# luxcube = ClassiCube (third-party source, not in the repo) + the lc_*.c platform layer.
# Use /usr/bin/make. Targets:
#   luxcube        static soft-float MIPS binary for the projector (stripped)      [default]
#   luxcube-host   the same platform layer for the laptop (stand-in display -> PNG)
#   luxcube-host-softgpu  laptop build with ClassiCube's own float renderer (reference)
#   dist           dist/: the files to install on the projector (binary, launcher, app entry, data)
#   fetch          download ClassiCube (pinned commit) and the musl soft-float toolchain
#   check-softfloat  prove the MIPS binary has no FPU instructions
#   qemu-bench / qemu-views  instructions per frame under qemu-mipsel (benchmark flight / settled views)
ROOT    := ../../..
TP      := $(ROOT)/scratchpad/third_party
CCDIR   ?= $(TP)/dl-classicube/ClassiCube
CC_COMMIT := 2b01bee867fe81331d0a898e7ad40a71882131de
MUSL    ?= $(TP)/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
MUSL_URL    := https://musl.cc/mipsel-linux-muslsf-cross.tgz
MUSL_SHA256 := a61c3bbf9fbb0be80fe2abdb4ea8b6f5afdf664b5b4104a3784a326270905216
CROSS   := $(MUSL)/bin/mipsel-linux-muslsf-
HOSTCC  ?= gcc

UPSTREAM := $(wildcard $(CCDIR)/src/*.c)
OURS     := lc_window lc_input lc_bench lc_audio lc_gfx lc_scpu_kern
HEADERS  := luxcube_config.h luxcube.h lc_font.h ../luxvol/luxvol.h ../luxpadmap.h ../luxgame.h lc_spans.h lc_spans_types.h
# the second CPU's firmware interface (libvfrt.h, vfrt.h, vfrt_rt.h, start.S, main.c, vfrt.ld)
VFRT    := $(ROOT)/clean_dev/linux_modern/vfrt

HEADERS += $(VFRT)/vfrt.h $(VFRT)/libvfrt.h

COMMON  := -include luxcube_config.h -I$(CCDIR)/src -I. -I$(VFRT) -fno-math-errno -fvisibility=hidden -fno-ident \
	   -ffunction-sections -fdata-sections
# soft-float is the toolchain default (--with-float=soft); said again so nothing can override it.
# -fno-pic -mno-shared: non-PIC abicalls code (direct addressing, still links with musl's libc.a)
MIPSFLAGS := -O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -mno-dsp -mno-dspr2 -fno-pic -mno-shared $(COMMON)
HOSTFLAGS := -O2 -g $(COMMON)
WARN    := -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-sign-compare -Wno-cast-function-type
# --wrap: the game clock stops in the system panel (lc_window.c), heap accounting and the
# offline policy (lc_bench.c)
WRAP    := -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
	   -Wl,--wrap=connect -Wl,--wrap=getaddrinfo
# lc_gfx.c: chunk/entity frustum test in fixed point (same results as ClassiCube's float one)
GFXWRAP := -Wl,--wrap=Frustum_CalcPlanes -Wl,--wrap=Frustum_TestSphere
# musl on 32-bit MIPS: time64, clock_gettime is the symbol __clock_gettime64
MIPSWRAP := $(WRAP) $(GFXWRAP) -Wl,--wrap=__clock_gettime64
HOSTWRAP := $(WRAP) -Wl,--wrap=clock_gettime
LDLIBS  := -lm -lpthread

MIPS_OBJ := $(patsubst $(CCDIR)/src/%.c,build/mips/cc/%.o,$(UPSTREAM)) $(OURS:%=build/mips/%.o) build/mips/la_softfp.o
HOST_OBJ := $(patsubst $(CCDIR)/src/%.c,build/host/cc/%.o,$(UPSTREAM)) $(OURS:%=build/host/%.o)
REF_OBJ  := $(patsubst $(CCDIR)/src/%.c,build/ref/cc/%.o,$(UPSTREAM)) $(filter-out build/ref/lc_gfx.o,$(OURS:%=build/ref/%.o))

# Upstream fixes we need, applied once to the downloaded tree (idempotent).
PATCHES := $(sort $(wildcard patches/*.patch))
build/patched.stamp: $(PATCHES)
	mkdir -p build
	for p in $(PATCHES); do \
		if git -C $(CCDIR) apply --check -R $(CURDIR)/$$p 2>/dev/null; then echo "already applied: $$p"; \
		else git -C $(CCDIR) apply $(CURDIR)/$$p && echo "applied: $$p" || exit 1; fi; \
	done
	touch $@

luxcube: build/mips/luxcube.unstripped
	$(CROSS)strip -o $@ $<
	@ls -l $@

build/mips/luxcube.unstripped: $(MIPS_OBJ)
	$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(MIPSWRAP) -o $@ $^ $(LDLIBS)

# the renderer and the present path use the 74Kc's DSP ASE rev 2 (integer SIMD/accumulators)
build/mips/lc_gfx.o build/mips/lc_window.o build/mprof/lc_gfx.o build/mprof/lc_window.o: MIPSFLAGS += -mdspr2
$(foreach arch,mips host mprof ref,$(addprefix build/$(arch)/,lc_input.o lc_window.o)): ../luxmenu/gamepad_focus.h

# Soft float: libgcc's routines are the generic soft-fp C code built for MIPS I (no clz) with
# full rounding-mode support; luxanti's la_softfp.c gives the same IEEE results (bit-exact, round
# to nearest even) in about half the instructions. Linked before libgcc, so it replaces those
# routines (add, sub, mul, compares, int conversions; libgcc keeps division and double).
SOFTFP  := ../luxanti/la_softfp.c
build/mips/la_softfp.o: $(SOFTFP) | build/mips/cc
	$(CROSS)gcc -O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -fno-pic -mno-shared -fno-ident \
		-ffunction-sections -fdata-sections $(WARN) -c $< -o $@

build/mips/cc/%.o: $(CCDIR)/src/%.c luxcube_config.h build/patched.stamp | build/mips/cc
	$(CROSS)gcc $(MIPSFLAGS) -w -c $< -o $@
build/mips/%.o: %.c $(HEADERS) | build/mips/cc
	$(CROSS)gcc $(MIPSFLAGS) $(WARN) -c $< -o $@

# The second CPU's kernels (split rendering, lc_scpu_kern.c) as a vfrt image. The 24KE reports
# MIPS32 Release 1 and traps on R2 instructions: -march=4kc, freestanding, no libgcc (R2 code);
# the image is checked for R2 instructions.
SCPUFLAGS := -march=4kc -mtune=24kc -EL -msoft-float -mno-abicalls -fno-pic -G0 -ffreestanding \
	     -fno-builtin -fno-stack-protector -O2 -I$(VFRT) -I. -DLC_SCPU_KERNEL
R2_RE   := \s(ext|ins|seb|seh|wsbh|rotr|rotrv|di|ei|ehb|rdhwr|synci|jalr\.hb|jr\.hb)\s
luxcube-scpu.bin: lc_scpu_kern.c lc_spans.h lc_spans_types.h $(VFRT)/start.S $(VFRT)/main.c $(VFRT)/vfrt.h $(VFRT)/vfrt_rt.h $(VFRT)/vfrt.ld
	mkdir -p build/scpu
	$(CROSS)gcc $(SCPUFLAGS) -c -o build/scpu/start.o $(VFRT)/start.S
	$(CROSS)gcc $(SCPUFLAGS) -w -c -o build/scpu/main.o $(VFRT)/main.c
	$(CROSS)gcc $(SCPUFLAGS) $(WARN) -c -o build/scpu/kern.o lc_scpu_kern.c
	$(CROSS)ld -T $(VFRT)/vfrt.ld -o build/scpu/luxcube-scpu.elf build/scpu/start.o build/scpu/main.o build/scpu/kern.o
	$(CROSS)objcopy -O binary build/scpu/luxcube-scpu.elf $@
	@if $(CROSS)objdump -d build/scpu/luxcube-scpu.elf | grep -qE '$(R2_RE)'; then \
		echo "R2 instructions in $@"; rm -f $@; exit 1; fi
	@ls -l $@

# profiling build: per-stage cycle counters (rdhwr $$2) printed by LUXCUBE_BENCH=1
PROF_OBJ := $(patsubst $(CCDIR)/src/%.c,build/mips/cc/%.o,$(UPSTREAM)) $(OURS:%=build/mprof/%.o) build/mips/la_softfp.o
luxcube-prof: $(PROF_OBJ)
	$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(MIPSWRAP) -o $@.unstripped $^ $(LDLIBS)
	$(CROSS)strip -o $@ $@.unstripped
build/mprof/%.o: %.c $(HEADERS) | build/mips/cc
	mkdir -p build/mprof
	$(CROSS)gcc $(MIPSFLAGS) -DLC_PROF $(WARN) -c $< -o $@

# test build: every chunk/entity frustum result of lc_gfx.c is compared with ClassiCube's float
# one (mismatches and a count on stderr; run it like luxcube, e.g. under qemu-mipsel)
build/luxcube-frcheck: $(MIPS_OBJ) lc_gfx.c $(HEADERS)
	$(CROSS)gcc $(MIPSFLAGS) -mdspr2 -DLC_FRUSTUM_CHECK $(WARN) -c lc_gfx.c -o build/mips/lc_gfx-frcheck.o
	$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(MIPSWRAP) -o $@ \
		$(filter-out build/mips/lc_gfx.o,$(MIPS_OBJ)) build/mips/lc_gfx-frcheck.o $(LDLIBS)

# test build: what occlusion culling (lc_gfx.c) skips is drawn anyway and every pixel it changes is
# reported; the summary at exit must say "check: 0 skips changed 0 pixels" (run it like luxcube)
build/luxcube-occcheck: $(MIPS_OBJ) lc_gfx.c $(HEADERS)
	$(CROSS)gcc $(MIPSFLAGS) -mdspr2 -DLC_OCC_CHECK $(WARN) -c lc_gfx.c -o build/mips/lc_gfx-occcheck.o
	$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(MIPSWRAP) -o $@ \
		$(filter-out build/mips/lc_gfx.o,$(MIPS_OBJ)) build/mips/lc_gfx-occcheck.o $(LDLIBS)

# test build: a hash of the 32-bit colour and depth buffers after every frame ("HASH c d" on
# stderr); builds that draw the same pictures print the same hashes (make qemu-views VIEWS_BIN=...)
build/luxcube-hash: $(MIPS_OBJ) lc_gfx.c $(HEADERS)
	$(CROSS)gcc $(MIPSFLAGS) -mdspr2 -DLC_FRAME_HASH $(WARN) -c lc_gfx.c -o build/mips/lc_gfx-hash.o
	$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(MIPSWRAP) -o $@ \
		$(filter-out build/mips/lc_gfx.o,$(MIPS_OBJ)) build/mips/lc_gfx-hash.o $(LDLIBS)

luxcube-host: $(HOST_OBJ)
	$(HOSTCC) $(HOSTWRAP) $(GFXWRAP) -o $@ $^ $(LDLIBS)

build/host/cc/%.o: $(CCDIR)/src/%.c luxcube_config.h build/patched.stamp | build/host/cc
	$(HOSTCC) $(HOSTFLAGS) -w -c $< -o $@
build/host/%.o: %.c $(HEADERS) | build/host/cc
	$(HOSTCC) $(HOSTFLAGS) $(WARN) -c $< -o $@

# reference: ClassiCube's own SoftGPU renderer (floating point) with the same platform layer
luxcube-host-softgpu: $(REF_OBJ)
	$(HOSTCC) $(HOSTWRAP) -o $@ $^ $(LDLIBS)
build/ref/cc/%.o: $(CCDIR)/src/%.c luxcube_config.h build/patched.stamp | build/ref/cc
	$(HOSTCC) $(HOSTFLAGS) -DLC_GFX_UPSTREAM=1 -w -c $< -o $@
build/ref/%.o: %.c $(HEADERS) | build/ref/cc
	$(HOSTCC) $(HOSTFLAGS) -DLC_GFX_UPSTREAM=1 $(WARN) -c $< -o $@

build/mips/cc build/host/cc build/ref/cc:
	mkdir -p $@

# No FPU instruction may be in the projector binary: the 74Kc has no FPU and every one would
# trap into the kernel's emulator.
FPU_RE := \b(lwc1|swc1|ldc1|sdc1|lwxc1|swxc1|ldxc1|sdxc1|mtc1|mfc1|mthc1|mfhc1|ctc1|cfc1|bc1[ft]l?|(add|sub|mul|div|abs|neg|mov|sqrt|recip|rsqrt|madd|msub|nmadd|nmsub|c\.[a-z]+|cvt\.[a-z]+|trunc\.[a-z]+|round\.[a-z]+|ceil\.[a-z]+|floor\.[a-z]+|mov[fnzt])\.(s|d|ps))\b
check-softfloat: build/mips/luxcube.unstripped luxcube
	@$(CROSS)readelf -h luxcube | grep -E 'Class|Machine|Flags'
	@$(CROSS)readelf -A luxcube | grep -E 'ISA|FP ABI|CPR1|ASEs'
	@if $(CROSS)readelf -l luxcube | grep -qE 'INTERP|DYNAMIC'; then echo "NOT static"; exit 1; \
	 else echo "static: no PT_INTERP, no PT_DYNAMIC"; fi
	@n=$$($(CROSS)objdump -d --no-show-raw-insn build/mips/luxcube.unstripped | grep -cE '$(FPU_RE)'); \
	 echo "FPU instructions in the binary: $$n"; test $$n -eq 0

# ---- what goes onto the projector ----
DATA := dist/usr/share/games/classicube
dist: luxcube classicube classicube.app options-default.txt
	rm -rf dist
	mkdir -p dist/usr/local/bin dist/usr/share/luxmips/apps $(DATA)/texpacks $(DATA)/audio
	cp luxcube classicube dist/usr/local/bin/
	cp classicube.app dist/usr/share/luxmips/apps/
	cp $(TP)/dl-classicube-assets/default.zip $(DATA)/texpacks/default.zip
	cp $(CCDIR)/misc/cc_audio.zip $(DATA)/audio/default.zip
	cp options-default.txt $(DATA)/options-default.txt
	cp $(CCDIR)/license.txt $(DATA)/LICENSE.ClassiCube.txt
	cp $(CCDIR)/doc/sound-credits.md $(DATA)/sound-credits.md
	chmod 755 dist/usr/local/bin/*
	cd dist && tar czf ../luxcube-dist.tar.gz usr
	@find dist -type f | sort | xargs ls -l

fetch:
	test -d $(CCDIR) || (mkdir -p $(TP)/dl-classicube && git clone https://github.com/ClassiCube/ClassiCube.git $(CCDIR))
	cd $(CCDIR) && { git fetch --depth 1 origin $(CC_COMMIT) 2>/dev/null; git checkout -q $(CC_COMMIT); }
	test -f $(TP)/dl-classicube-assets/default.zip || (mkdir -p $(TP)/dl-classicube-assets && \
		curl -sSL -o $(TP)/dl-classicube-assets/default.zip http://static.classicube.net/default.zip)
	test -x $(CROSS)gcc || (mkdir -p $(TP)/dl-toolchain-muslsf && cd $(TP)/dl-toolchain-muslsf && \
		curl -sSLO $(MUSL_URL) && echo "$(MUSL_SHA256)  mipsel-linux-muslsf-cross.tgz" | sha256sum -c && \
		tar xzf mipsel-linux-muslsf-cross.tgz)

# ---- laptop: count the MIPS instructions per benchmark frame under QEMU (no FPU CPU model) ----
QEMU    ?= qemu-mipsel
# 74Kf: the renderer uses the 74Kc's DSP ASE rev 2, which QEMU's 24KEc lacks (that model has
# no FPU either, but so the FPU check is check-softfloat's objdump, not this run)
QCPU    ?= 74Kf
QRUN    ?= build/qemu-run
build/lc_icount.so: tools/lc_icount.c
	mkdir -p build
	$(HOSTCC) -shared -fPIC -O2 $$(pkg-config --cflags glib-2.0) -o $@ $<
qemu-bench: luxcube build/lc_icount.so
	rm -rf $(QRUN) && mkdir -p $(QRUN)/texpacks $(QRUN)/audio
	cp $(TP)/dl-classicube-assets/default.zip $(QRUN)/texpacks/default.zip
	cp $(CCDIR)/misc/cc_audio.zip $(QRUN)/audio/default.zip
	cp options-default.txt $(QRUN)/
	$(CROSS)nm -n build/mips/luxcube.unstripped > build/luxcube.nm
	a() { awk -v s=$$1 '$$3 == s { print $$1 }' build/luxcube.nm; }; \
	P="frame=$$(a lc_qmark_frame),render=$$(a lc_qmark_render),present=$$(a lc_qmark_present)"; \
	P="$$P,presented=$$(a lc_qmark_presented),end=$$(a lc_qmark_end),profile=$(CURDIR)/build/qemu-profile.txt"; \
	python3 -I tools/lc_callers.py --leaf build/luxcube.nm > build/qemu-leaf.txt; \
	P="$$P,leaf=$(CURDIR)/build/qemu-leaf.txt,callers=$(CURDIR)/build/qemu-callers.txt"; \
	cd $(QRUN) && LUXCUBE_BENCH=1 LUXCUBE_SHOTS=. $(QEMU) -cpu $(QCPU) -plugin $(CURDIR)/build/lc_icount.so,$$P \
		$(CURDIR)/luxcube --singleplayer 2>&1 | tee ../qemu-bench.log | grep -E 'BENCH|memory|lc_icount'
	f=$$(sed -n 's/.*lc_icount: \([0-9]*\) frames measured.*/\1/p' build/qemu-bench.log); \
	t=$$(sed -n 's/.*lc_icount: *total *\([0-9]*\).*/\1/p' build/qemu-bench.log); \
	python3 -I tools/lc_profile.py build/qemu-profile.txt build/luxcube.nm $$f 30; \
	python3 -I tools/lc_callers.py build/qemu-callers.txt build/luxcube.nm $$f $$t 15

# ---- laptop: instructions per frame in seven settled views (the same frames in every build) ----
# make qemu-views [RES=216|360|...] [VIEWS_BIN=build/luxcube-hash]: tools/lc_views.lcs under
# qemu-mipsel with lc_fcount (instructions and modelled D-cache misses per view, per function);
# the texture pack without its animations and no singleplayer physics, so the views stand still.
# With VIEWS_BIN=build/luxcube-hash, $(VRUN)/hashes.txt has the buffer hash of every shot.
VIEWS_BIN ?= build/mips/luxcube.unstripped
RES     ?= 216
VRUN    ?= build/qemu-views
build/lc_fcount.so: tools/lc_fcount.c
	mkdir -p build
	$(HOSTCC) -shared -fPIC -O2 $$(pkg-config --cflags glib-2.0) -o $@ $<
qemu-views: $(VIEWS_BIN) build/lc_fcount.so
	rm -rf $(VRUN) && mkdir -p $(VRUN)/run/texpacks $(VRUN)/run/audio $(VRUN)/shots
	cp $(TP)/dl-classicube-assets/default.zip $(VRUN)/run/texpacks/default.zip
	zip -qd $(VRUN)/run/texpacks/default.zip animations.png animations.txt
	cp $(CCDIR)/misc/cc_audio.zip $(VRUN)/run/audio/default.zip
	cp options-default.txt $(VRUN)/run/
	echo singleplayerphysics=False > $(VRUN)/run/options.txt
	$(CROSS)nm -n $(VIEWS_BIN) > $(VRUN)/luxcube.nm
	a() { awk -v s=$$1 '$$3 == s { print $$1 }' $(VRUN)/luxcube.nm; }; \
	P="frame=$$(a Gfx_BeginFrame),toggle=$$(a lc_memory_report),profile=$(CURDIR)/$(VRUN)/profile.txt,cache=1"; \
	cd $(VRUN)/run && LUXCUBE_SCRIPT=$(CURDIR)/tools/lc_views.lcs LUXCUBE_SHOTS=../shots LUXCUBE_RES=$(RES) \
		LUXCUBE_SOUND=0 LUXCUBE_NOSAVE=1 $(QEMU) -cpu $(QCPU) -plugin $(CURDIR)/build/lc_fcount.so,$$P \
		$(CURDIR)/$(VIEWS_BIN) --singleplayer > ../log.txt 2>&1 || true
	grep -A1 ': shot ' $(VRUN)/log.txt | grep HASH > $(VRUN)/hashes.txt || true
	grep -E 'fcount|OCC' $(VRUN)/log.txt
	f=$$(sed -n 's/.*TOTAL \([0-9]*\) frames.*/\1/p' $(VRUN)/log.txt); \
	python3 -I tools/lc_profile.py $(VRUN)/profile.txt $(VRUN)/luxcube.nm $$f 30

clean:
	rm -rf build dist luxcube luxcube-scpu.bin luxcube-prof luxcube-prof.unstripped luxcube-host luxcube-host-softgpu luxcube-dist.tar.gz

.PHONY: check-softfloat dist fetch clean qemu-bench qemu-views
