# luxspd = Shattered Pixel Dungeon (Java, third-party source, not in the repo) compiled to C by
# TeaVM (java/, Gradle) + the ls_*.c platform layer + FreeType, Tremor, gdx2d (third-party C).
# Use /usr/bin/make. Targets:
#   luxspd         static soft-float MIPS binary for the projector (stripped)      [default]
#   luxspd-host    the same for the laptop (stand-in display -> PNG, x86-64)
#   java           regenerate the C from the Java (gradle :lux:generateC)
#   assets         build/assets: SPD's assets for the device (sounds -> WAV, music -> small Ogg)
#   dist           dist/: everything that goes onto the projector
#   fetch          download/pin the third-party sources and apply patches/*.patch
#   check-softfloat  prove the MIPS binary has no FPU instructions
#   check-save-load  play, close like the menu, continue three times (luxspd-host; saves must load)
#   qemu-bench     LUXSPD_BENCH script under qemu-mipsel with instruction counts per frame
ROOT    := ../../..
TP      := $(ROOT)/scratchpad/third_party
SPD     := $(TP)/dl-spd/shattered-pixel-dungeon
SPD_COMMIT := 0fbf411d7e785c4cd99e2459d5361e2c534d65f6
GDXT    := $(TP)/dl-gdx-teavm/gdx-teavm
GDXT_COMMIT := 5e3db3d630d92056f1de14b6f25b8ab84ad48976
TEAVM   := $(TP)/dl-teavm/teavm
TEAVM_TAG := 0.16.0
FT      := $(TP)/dl-freetype/freetype-2.14.3
FT_URL  := https://download.savannah.gnu.org/releases/freetype/freetype-2.14.3.tar.xz
FT_SHA256 := 36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f
TREMOR  := $(TP)/dl-tremor/tremor
TREMOR_COMMIT := 820fb3237ea81af44c9cc468c8b4e20128e3e5ad
OGG     := $(TP)/dl-tremor/ogg
OGG_TAG := v1.3.5
MUSL    ?= $(TP)/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
CROSS   := $(MUSL)/bin/mipsel-linux-muslsf-
HOSTCC  ?= gcc
GRADLE  ?= gradle

GEN     := java/lux/build/generated/c
GDX2D   := $(GDXT)/backends/backend-shared/src/main/resources/external_cpp
FTC     := $(GDXT)/extensions/c/gdx-freetype-c/src/main/resources/external_cpp/freetype

OURS    := ls_display ls_input ls_panel ls_gl ls_audio ls_stubs ls_frames
# ls_frames.c times TeaVM's collections through the collector's own begin/end hooks (heaptrace.c)
GCWRAP  := -Wl,--wrap=teavm_gc_gcStarted -Wl,--wrap=teavm_gc_gcCompleted
# laptop stress builds: the virtual clock (LUXSPD_VCLOCK, ls_frames.c) in front of every time source
VCLOCKWRAP := $(foreach f,ls_now_us ls_sleep_us teavm_currentTimeMillis teavm_currentTimeNano teavm_waitFor \
		ls_last_present_us ls_mus_get ls_urandom teavm_rand ls_shutdown,-Wl,--wrap=$(f))
FT_SRC  := base/ftbase base/ftinit base/ftsystem base/ftglyph base/ftstroke base/ftbitmap base/ftdebug base/ftmm gzip/ftgzip \
	   truetype/truetype sfnt/sfnt smooth/smooth raster/raster psnames/psnames
TREMOR_SRC := block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis vorbisfile window
OGG_SRC := bitwise framing

# the second CPU's firmware interface (libvfrt.h, vfrt.h) and SPD's kernels there (vfrt_spd.h, kernels_spd.c)
VFRT    := ../../../clean_dev/linux_modern/vfrt
INC     := -I. -Iinclude -I$(GDX2D)/gdx -I$(GDX2D) -I$(GDX2D)/stb/include -I$(FTC) -I$(FT)/include -I$(TREMOR) -I$(OGG)/include -I$(VFRT)
# TeaVM's C: Java arithmetic wraps, objects are accessed through casts, null checks are explicit
TEAVM_FLAGS := -fwrapv -fno-strict-aliasing -fno-delete-null-pointer-checks -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -w \
	       -include $(GDX2D)/teavm_optimizations/teavm/teavm_optimizations.h -include $(FTC)/teavm_freetype.h
FT_FLAGS := -DFT2_BUILD_LIBRARY '-DFT_CONFIG_MODULES_H=<ls_ftmodule.h>' -w
# its gdx2d_load is wrapped by ls_stubs.c (pictures stored at reduced size: see there)
GDX2D_FLAGS := -include ls_pix.h -Dmalloc=ls_pix_malloc -Dfree=ls_pix_free -Drealloc=ls_pix_realloc -Dcalloc=ls_pix_calloc -w \
	       -Dgdx2d_load=gdx2d_load_gdx
COMMON  := -ffunction-sections -fdata-sections -fno-ident
# soft-float is the toolchain default (--with-float=soft); said again so nothing can override it.
# -fno-pic -mno-shared: non-PIC abicalls code (direct addressing, still links with musl's libc.a)
MIPSFLAGS := -O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -mno-dsp -mno-dspr2 -fno-pic -mno-shared $(COMMON)
HOSTFLAGS := -O1 -g $(COMMON)
WARN    := -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare

# ---- the generated C (its file list is only known after `make java`) ----
build/gen.mk: $(GEN)/all.txt
	mkdir -p build
	{ printf 'GEN_SRC :='; sed 's/^/ /' $< | tr -d '\n'; echo; } > $@
# Not for the goals that create or do not need the list: with the list missing (a failed
# generation removes it) the include would run `make java` from inside `make java` without end
# (one such loop reached about 3800 nested makes and 22 GiB of memory).
ifeq ($(filter check-pad-reports java fetch patched clean,$(MAKECMDGOALS)),)
-include build/gen.mk
endif

$(GEN)/all.txt:
	$(MAKE) java

java: patched
	cd java && $(GRADLE) :lux:generateC --console=plain -q
	@ls $(GEN)/all.txt
	@$(MAKE) --no-print-directory check-reflect-root check-fixheap check-wait-interrupt check-multiarray check-clone-root \
		check-reflect-by-name check-file-fsync

# A file written by the game is on the disk before close() returns (patches/teavm-0015): SPD saves
# X by writing X.spdtmp, closing it, deleting X and renaming X.spdtmp to X, with no fsync; after a
# power cut soon after that, X could point at data that never reached the USB stick. With the data
# synced at close, SPD's own check at the next start (FileUtils.cleanTempFiles) finds a good file.
check-file-fsync:
	@awk '/^int32_t teavm_file_close\(/ { f = 1 } f && /fsync\(fileno\(handle\)\)/ { s = 1 } f && /fclose\(/ { ok = s; exit } \
	      END { if (!ok) { print "check-file-fsync: a file written by the game is closed without fsync"; exit 1 } \
	      print "check-file-fsync: files written by the game are synced to the disk when closed" }' $(GEN)/file.c

# Every class SPD may find by name must be creatable by reflection (patches/teavm-0014): a save
# names each stored object's class and Bundle.get() creates it with Class.forName and its public
# no-argument constructor. TeaVM gave Class.forName only the classes found by name up to that
# point of its analysis; the rest (every Level: SewerLevel...) got no constructor data, so
# loading ANY save failed ("Cannot read save file ... corrupted"). Here: every public concrete
# class of the game with a no-argument constructor, and the five regular levels, have reflection.
check-reflect-by-name:
	@find $(GEN)/classes/com/shatteredpixel $(GEN)/classes/com/watabou -name '*.c' -print0 | xargs -0 cat | awk ' \
	      /^void meth_[A-Za-z0-9_]*__init_\(void\* teavm_this_\) \{/ { n = $$2; sub(/^meth_/, "", n); sub(/__init_.*/, "", n); init[n] = 1 } \
	      /_Cls = \{$$/ { cls = $$(NF-2); sub(/_Cls$$/, "", cls); mods = -1 } \
	      /^ *\.modifiers = / && cls != "" && mods < 0 { m = $$3; sub(/,/, "", m); mods = m + 0; M[cls] = mods } \
	      /^ *\.reflection = / && cls != "" { R[cls] = ($$3 != "NULL"); cls = "" } \
	      END { split("SewerLevel PrisonLevel CavesLevel CityLevel HallsLevel", lv, " "); \
	            for (i in lv) if (!R["cssl_" lv[i]]) { bad++; print "  no reflection: " lv[i] }; \
	            for (c in init) if ((c in M) && M[c] % 2 == 1 && int(M[c] / 512) % 4 == 0) { if (R[c]) ok++; else { bad++; print "  no reflection: " c } } \
	            if (bad) { print "check-reflect-by-name: " bad " classes found by name cannot be created (saves will not load)"; exit 1 } \
	            print "check-reflect-by-name: all " ok " public classes with a no-argument constructor can be created by name" }'

# The game's saves, closed like LuxMenu closes it (SIGTERM, SIGKILL after 2 s) and continued three
# times through SPD's own loader; every file checked with gzip -t and a JSON parser
check-save-load: luxspd-host assets
	sh tools/check_save_load.sh ./luxspd-host build/check-save-load

# Object.clone() of an array copies items of the array's item size, and keeps the original in a
# shadow stack root while it allocates the copy (patches/teavm-0013): TeaVM asked whether the
# array class was primitive (never), so every array was copied with pointer-sized items, past the
# end of the new array (float[] and int[] on the laptop, byte[] to char[] on the projector)
check-clone-root:
	@awk '/^void\* meth_jl_Object_cloneLowLevel\(/ { f = 1 } f && /TEAVM_GC_ROOT\(INT32_C\(0\), teavm_local_1\)/ { r = 1 } \
	      f && /meth_otr_Allocator_allocate/ && !r { bad = 1 } \
	      f && /meth_otr_RuntimeClass_isPrimitive\(TEAVM_FIELD\([a-z_0-9]*, TeaVM_Class, itemType\)\)/ { item = 1 } f && /^}/ { exit } \
	      END { if (!r || bad || !item) { print "check-clone-root: clone() copies with the wrong item size or an unrooted original"; exit 1 } \
	      print "check-clone-root: clone() copies by item size and roots the original while it allocates" }' $(GEN)/classes/java/lang/Object.c

# A multi-dimensional array is one allocation (patches/teavm-0010): allocating its inner arrays one
# by one could collect the outer one, which nothing roots yet, in the middle
check-multiarray:
	@awk '/^void\* meth_otr_Allocator_allocateMultiArray\(/ { f = 1 } f && /meth_otr_GC_alloc\(/ { n++ } \
	      f && /meth_otr_Allocator_allocate(Multi)?Array\(/ && !/^void/ { bad = 1 } f && /^}/ { exit } \
	      END { if (n != 1 || bad) { print "check-multiarray: multi-dimensional arrays are allocated piece by piece"; exit 1 } \
	      print "check-multiarray: a multi-dimensional array is one allocation" }' $(GEN)/classes/org/teavm/runtime/Allocator.c

# An interrupted wait() must leave the wait set (patches/teavm-0009): its listener is marked
# expired, or the next notify() is spent on it and the real waiter sleeps to its timeout
check-wait-interrupt:
	@awk '/^void meth_jl_Object_NotifyListenerImpl_interrupted\(/ { f = 1 } f && /fld_expired\) = INT32_C\(1\)/ { ok = 1 } f && /^}/ { exit } \
	      END { if (!ok) { print "check-wait-interrupt: an interrupted wait() stays in the wait set"; exit 1 } \
	      print "check-wait-interrupt: an interrupted wait() leaves the wait set" }' '$(GEN)/classes/java/lang/Object@dNotifyListenerImpl.c'

# GC.fixHeap() (every explicit collection: System.gc(), the idle collections) must not format a
# used-up current chunk: that header lands on the next, live object (patches/teavm-0008)
check-fixheap:
	@awk '/^void teavm_gc_fixHeap\(/ { f = 1 } f && /if \(/ { ok = index($$0, "sfld_otr_GC_currentChunkLimit") > 0; exit } \
	      END { if (!ok) { print "check-fixheap: fixHeap() writes over a used-up chunk"; exit 1 } print "check-fixheap: fixHeap() leaves a used-up chunk alone" }' \
	      $(GEN)/classes/org/teavm/runtime/GC.c

# Constructor.newInstance must hold the new object in the GC shadow stack while its constructor
# runs (patches/teavm-0007): in the generated C a TEAVM_GC_ROOT of the allocated object has to
# come between the allocation and teavm_reflection_callMethod, with no release in between.
check-reflect-root:
	@awk '/^void\* meth_jlr_Constructor_newInstance\(/ { f = 1 } f && /meth_otr_Allocator_allocate\(teavm_local_/ && !done { split($$1, a, " "); v = $$1; rooted = 0; seen = 1; next } \
	      f && seen && !done && /TEAVM_GC_ROOT\(/ && index($$0, v ")") { rooted = 1 } \
	      f && seen && !done && /TEAVM_GC_ROOT_RELEASE/ { } \
	      f && seen && !done && /teavm_reflection_callMethod/ { done = 1; ok = rooted } \
	      f && /^}/ { f = 0 } END { if (!ok) { print "check-reflect-root: the object under construction is not a GC root"; exit 1 } \
	      print "check-reflect-root: reflective construction keeps its object rooted" }' $(GEN)/classes/java/lang/reflect/Constructor.c

MIPS_OBJ := $(GEN_SRC:%.c=build/mips/gen/%.o) $(OURS:%=build/mips/%.o) build/mips/gdx2d.o build/mips/teavm_freetype.o build/mips/teavm_matrix4.o \
	    $(FT_SRC:%=build/mips/ft/%.o) $(TREMOR_SRC:%=build/mips/tremor/%.o) $(OGG_SRC:%=build/mips/ogg/%.o)
HOST_OBJ := $(MIPS_OBJ:build/mips/%=build/host/%)

.PHONY: check-pad-reports
check-pad-reports: build/host/test-pad-reports
	$<

build/mips/ls_input.o build/host/ls_input.o build/mips/ls_panel.o build/host/ls_panel.o: ../luxmenu/gamepad_focus.h
build/host/test-pad-reports: tools/test_pad_reports.c ls_input.c luxspd.h ../luxpadmap.h ../luxgame.h ../luxvol/luxvol.h ../luxmenu/gamepad_focus.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(WARN) $< -o $@

luxspd: build/mips/luxspd.unstripped
	$(CROSS)strip -o $@ $<
	@ls -l $@

build/mips/luxspd.unstripped: $(MIPS_OBJ)
	@echo "LD $@ ($(words $^) objects)"
	@$(CROSS)gcc -static -no-pie -Wl,--gc-sections $(GCWRAP) -o $@ $^ -lm -lpthread
	@$(CROSS)size $@

luxspd-host: $(HOST_OBJ) build/host/kernels_spd.o
	@echo "LD $@ ($(words $^) objects)"
	@$(HOSTCC) $(GCWRAP) -o $@ $^ -lm -lpthread
# the same with a collection forced before every Nth allocation (LUXSPD_GCSTRESS=N, ls_frames.c)
luxspd-host-gcstress: $(HOST_OBJ) build/host/kernels_spd.o build/host/ls_heapcheck.o
	@echo "LD $@ ($(words $^) objects)"
	@$(HOSTCC) $(GCWRAP) $(VCLOCKWRAP) -Wl,--wrap=meth_otr_GC_alloc -Wl,--wrap=meth_otr_ExceptionHandling_throwException -o $@ $^ -lm -lpthread

# the same with TeaVM's own heap map (TEAVM_MEMORY_TRACE in heaptrace.c and memory.c): every
# allocation, free, mark and move is checked against a shadow map of the heap, and the whole heap
# with every reference at the start, after the sweep and after the compaction of each collection
TRACE_GEN := heaptrace memory
luxspd-host-gctrace: $(filter-out $(TRACE_GEN:%=build/host/gen/%.o),$(HOST_OBJ)) $(TRACE_GEN:%=build/host-trace/%.o) \
		build/host/kernels_spd.o build/host/ls_heapcheck.o
	@echo "LD $@ ($(words $^) objects)"
	@$(HOSTCC) $(GCWRAP) $(VCLOCKWRAP) -Wl,--wrap=meth_otr_GC_alloc -Wl,--wrap=meth_otr_ExceptionHandling_throwException \
		-Wl,--wrap=meth_otr_Allocator_allocateMultiArray -o $@ $^ -lm -lpthread
build/host-trace/%.o: $(GEN)/%.c
	@mkdir -p $(@D)
	@$(HOSTCC) $(HOSTFLAGS) $(TEAVM_FLAGS) -DTEAVM_MEMORY_TRACE=1 -DTEAVM_HEAP_DUMP=0 -fpermissive -include $(GEN)/runtime.h $(INC) -c $< -o $@

# generated: one rule for both
# GEN_OPT: the game's Java (2-4 M instructions per frame) does not need -O2; -Os keeps the
# program small (fewer pages to read from the stick and keep in memory)
GEN_OPT ?= -Os
build/mips/gen/%.o: $(GEN)/%.c
	@mkdir -p $(@D)
	@$(CROSS)gcc $(MIPSFLAGS) $(GEN_OPT) $(TEAVM_FLAGS) -include $(GEN)/runtime.h $(INC) -c $< -o $@
# (-fpermissive: GCC 14 rejects TeaVM's int <-> pointer stores into GC roots; 32-bit MIPS GCC warns)
# the reference checker of the GC stress build (LUXSPD_GCVERIFY=2) reads TeaVM's own layouts
build/host/ls_heapcheck.o: ls_heapcheck.c $(GEN)/runtime.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(TEAVM_FLAGS) -include $(GEN)/runtime.h $(INC) -c $< -o $@
build/host/gen/%.o: $(GEN)/%.c
	@mkdir -p $(@D)
	@$(HOSTCC) $(HOSTFLAGS) $(TEAVM_FLAGS) -fpermissive -include $(GEN)/runtime.h $(INC) -c $< -o $@

# -g: line numbers for qemu-bench profiles (the installed binary is stripped; code is the same)
# laptop builds: the second CPU's present kernel, run on this CPU (LUXSPD_SCPU=emu)
build/host/kernels_spd.o: $(VFRT)/kernels_spd.c $(VFRT)/vfrt_spd.h $(VFRT)/vfrt_rt.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(WARN) -DVFRT_TEST -I$(VFRT) -c $< -o $@
build/mips/ls_display.o build/host/ls_display.o: $(VFRT)/vfrt_spd.h $(VFRT)/libvfrt.h $(VFRT)/vfrt.h
build/mips/%.o: %.c luxspd.h ../luxpadmap.h ../luxgame.h
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) -g $(WARN) $(INC) -c $< -o $@
build/host/%.o: %.c luxspd.h ../luxpadmap.h ../luxgame.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(WARN) $(INC) -c $< -o $@

build/mips/gdx2d.o: $(GDX2D)/gdx/gdx2d.c include/ls_pix.h
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) $(GDX2D_FLAGS) $(INC) -c $< -o $@
build/host/gdx2d.o: $(GDX2D)/gdx/gdx2d.c include/ls_pix.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(GDX2D_FLAGS) $(INC) -c $< -o $@

# its newMemoryFace is wrapped by ls_stubs.c (font data must not move: see there)
FTC_FLAGS := -w -Dc_Library_newMemoryFace=c_Library_newMemoryFace_teavm
build/mips/teavm_freetype.o: $(FTC)/teavm_freetype.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) $(FTC_FLAGS) $(INC) -c $< -o $@
build/host/teavm_freetype.o: $(FTC)/teavm_freetype.c
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(FTC_FLAGS) $(INC) -c $< -o $@

# gdx-teavm's Matrix4 in C (its TMatrix4 emulation): it includes TeaVM's runtime by a path of its own layout
build/teavm_matrix4.c: $(GDX2D)/teavm_optimizations/teavm/teavm_matrix4.c
	mkdir -p build
	sed -e 's|"../../../src/|"|' -e 's|"../pure/|"$(abspath $(GDX2D))/teavm_optimizations/pure/|' $< > $@
build/mips/teavm_matrix4.o: build/teavm_matrix4.c
	$(CROSS)gcc $(MIPSFLAGS) $(TEAVM_FLAGS) -iquote $(GEN) $(INC) -c $< -o $@
build/host/teavm_matrix4.o: build/teavm_matrix4.c
	$(HOSTCC) $(HOSTFLAGS) $(TEAVM_FLAGS) -iquote $(GEN) $(INC) -c $< -o $@

build/mips/ft/%.o: $(FT)/src/%.c include/ls_ftmodule.h
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) $(FT_FLAGS) $(INC) -c $< -o $@
build/host/ft/%.o: $(FT)/src/%.c include/ls_ftmodule.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) $(FT_FLAGS) $(INC) -c $< -o $@

build/mips/tremor/%.o: $(TREMOR)/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) -w $(INC) -c $< -o $@
build/host/tremor/%.o: $(TREMOR)/%.c
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) -w $(INC) -c $< -o $@
build/mips/ogg/%.o: $(OGG)/src/%.c
	@mkdir -p $(@D)
	$(CROSS)gcc $(MIPSFLAGS) -w $(INC) -c $< -o $@
build/host/ogg/%.o: $(OGG)/src/%.c
	@mkdir -p $(@D)
	$(HOSTCC) $(HOSTFLAGS) -w $(INC) -c $< -o $@

# No FPU instruction may be in the projector binary: the 74Kc has no FPU and every one would
# trap into the kernel's emulator.
FPU_RE := \b(lwc1|swc1|ldc1|sdc1|lwxc1|swxc1|ldxc1|sdxc1|mtc1|mfc1|mthc1|mfhc1|ctc1|cfc1|bc1[ft]l?|(add|sub|mul|div|abs|neg|mov|sqrt|recip|rsqrt|madd|msub|nmadd|nmsub|c\.[a-z]+|cvt\.[a-z]+|trunc\.[a-z]+|round\.[a-z]+|ceil\.[a-z]+|floor\.[a-z]+|mov[fnzt])\.(s|d|ps))\b
check-softfloat: build/mips/luxspd.unstripped luxspd
	@$(CROSS)readelf -h luxspd | grep -E 'Class|Machine|Flags'
	@$(CROSS)readelf -A luxspd | grep -E 'ISA|FP ABI|CPR1|ASEs'
	@if $(CROSS)readelf -l luxspd | grep -qE 'INTERP|DYNAMIC'; then echo "NOT static"; exit 1; \
	 else echo "static: no PT_INTERP, no PT_DYNAMIC"; fi
	@n=$$($(CROSS)objdump -d --no-show-raw-insn build/mips/luxspd.unstripped | grep -cE '$(FPU_RE)'); \
	 echo "FPU instructions in the binary: $$n"; test $$n -eq 0

# ---- assets: what SPD reads, converted for the device ----
# images/fonts/texts as they are (messages: English and Russian only); sound effects MP3 ->
# 16-bit mono 22050 Hz WAV (no MP3 decoder on the device); music Ogg -> mono 22050 Hz Ogg q0
# (Tremor's work per second is about a quarter of the stereo 44.1 kHz originals')
ASSETS := build/assets
assets: $(ASSETS)/.stamp
$(ASSETS)/.stamp: tools/mkassets.sh
	sh tools/mkassets.sh $(SPD)/core/src/main/assets $(ASSETS)
	touch $@

# ---- what goes onto the projector ----
SHARE := dist/usr/share/games/luxspd
dist: luxspd luxspd.sh spd.app assets
	rm -rf dist
	mkdir -p dist/usr/local/bin dist/usr/share/luxmips/apps $(SHARE)
	cp luxspd dist/usr/local/bin/luxspd-bin
	cp luxspd.sh dist/usr/local/bin/luxspd
	cp spd.app dist/usr/share/luxmips/apps/
	cp -r $(ASSETS) $(SHARE)/assets
	rm -f $(SHARE)/assets/.stamp
	cp $(SPD)/LICENSE.txt $(SHARE)/LICENSE.SPD.txt
	chmod 755 dist/usr/local/bin/*
	cd dist && tar czf ../luxspd-dist.tar.gz usr
	@du -sh dist $(SHARE)/assets/*

# ---- third-party sources (scratchpad/third_party, not in the repo) ----
fetch:
	test -d $(SPD) || (mkdir -p $(TP)/dl-spd && git clone https://github.com/00-Evan/shattered-pixel-dungeon.git $(SPD))
	cd $(SPD) && (git cat-file -e $(SPD_COMMIT) 2>/dev/null || git fetch --depth 1 origin $(SPD_COMMIT)) && git checkout -q $(SPD_COMMIT)
	test -d $(GDXT) || (mkdir -p $(TP)/dl-gdx-teavm && git clone https://github.com/xpenatan/gdx-teavm.git $(GDXT))
	cd $(GDXT) && (git cat-file -e $(GDXT_COMMIT) 2>/dev/null || git fetch --depth 1 origin $(GDXT_COMMIT)) && git checkout -q $(GDXT_COMMIT)
	test -d $(TEAVM) || (mkdir -p $(TP)/dl-teavm && git clone --depth 1 --branch $(TEAVM_TAG) https://github.com/konsoletyper/teavm.git $(TEAVM))
	test -d $(FT) || (mkdir -p $(TP)/dl-freetype && cd $(TP)/dl-freetype && curl -sSLO $(FT_URL) && \
		echo "$(FT_SHA256)  freetype-2.14.3.tar.xz" | sha256sum -c && tar xJf freetype-2.14.3.tar.xz)
	test -d $(TREMOR) || (mkdir -p $(TP)/dl-tremor && git clone https://gitlab.xiph.org/xiph/tremor.git $(TREMOR))
	cd $(TREMOR) && git checkout -q $(TREMOR_COMMIT)
	test -d $(OGG) || git clone --depth 1 --branch $(OGG_TAG) https://gitlab.xiph.org/xiph/ogg.git $(OGG)
	$(MAKE) -C ../luxcube fetch-toolchain 2>/dev/null || test -x $(CROSS)gcc
	$(MAKE) patched

# TeaVM fixes (patches/teavm-*.patch), applied once to the checkout (idempotent)
patched:
	@for p in $(sort $(wildcard patches/teavm-*.patch)); do \
		if git -C $(TEAVM) apply --check -R $(CURDIR)/$$p 2>/dev/null; then :; \
		else git -C $(TEAVM) apply $(CURDIR)/$$p && echo "applied: $$p" || exit 1; fi; \
	done

# ---- laptop: MIPS instructions per frame under QEMU (CPU model without FPU) ----
QEMU    ?= qemu-mipsel
QCPU    ?= 24KEc
build/ls_icount.so: tools/ls_icount.c
	mkdir -p build
	$(HOSTCC) -shared -fPIC -O2 $$(pkg-config --cflags glib-2.0) -o $@ $<
# QBENCH=script (LuxBench language) run under QEMU: instructions per frame (draw / update /
# present / between) and the top functions
QBENCH  ?= tools/title.lsb
QRUN    ?= build/qemu-run
qemu-bench: luxspd build/ls_icount.so assets
	rm -rf $(QRUN) && mkdir -p $(QRUN) && ln -s $(CURDIR)/$(ASSETS) $(QRUN)/assets
	$(CROSS)nm -n build/mips/luxspd.unstripped > build/luxspd.nm
	a() { awk -v s=$$1 '$$3 == s { print $$1 }' build/luxspd.nm; }; \
	P="frame=$$(a ls_qmark_frame),render=$$(a ls_qmark_drawn),present=$$(a ls_qmark_updated)"; \
	P="$$P,presented=$$(a ls_qmark_presented),profile=$(CURDIR)/build/qemu-profile.txt"; \
	cd $(QRUN) && LUXSPD_BENCH=$(CURDIR)/$(QBENCH) LUXSPD_SHOTS=. LUXSPD_DATA=./data $(QEMU) -cpu $(QCPU) \
		-plugin $(CURDIR)/build/ls_icount.so,$$P $(CURDIR)/luxspd 2>&1 | tee ../qemu-bench.log | grep -E 'BENCH|ls_icount'
	f=$$(sed -n 's/.*ls_icount: \([0-9]*\) frames measured.*/\1/p' build/qemu-bench.log); \
	python3 -I tools/ls_profile.py build/qemu-profile.txt build/luxspd.nm $$f 40

clean:
	rm -rf build dist luxspd luxspd-host luxspd-host-gcstress luxspd-host-gctrace luxspd-dist.tar.gz

.PHONY: java patched check-softfloat check-reflect-root check-fixheap check-wait-interrupt check-multiarray check-clone-root \
	check-reflect-by-name check-file-fsync check-save-load assets dist fetch clean
