# luxdoom = doomgeneric (third-party source, not in the repo) + doomgeneric_vf320.c
# make DG=<path to doomgeneric/doomgeneric>   (use /usr/bin/make)
DG ?= ../../../scratchpad/third_party/dl-doomgeneric/doomgeneric/doomgeneric
CC = ../../../clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-gcc
# -mno-abicalls -fno-pic: absolute addresses and direct calls (the toolchain's default is PIC
# code even in this static binary). libc stays PIC: ld puts la25 stubs in front of its
# functions and warns "linking abicalls files with non-abicalls files", which is expected.
ARCH = -O2 -march=74kc -mdspr2 -fno-strict-aliasing -mno-abicalls -fno-pic
CFLAGS = $(ARCH) -w -DNORMALUNIX -DLINUX -D_DEFAULT_SOURCE \
	-DFEATURE_SOUND -DCMAP256 -DDOOMGENERIC_RESX=432 -DDOOMGENERIC_RESY=200 -Ibuild/src -Istub
SRC = dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop d_main d_mode d_net f_finale \
	f_wipe g_game hu_lib hu_stuff info i_cdmus i_endoom i_joystick i_scale i_sound i_system i_timer memio \
	m_argv m_bbox m_cheat m_config m_controls m_fixed m_menu m_misc m_random p_ceilng p_doors p_enemy \
	p_floor p_inter p_lights p_map p_maputl p_mobj p_plats p_pspr p_saveg p_setup p_sight p_spec p_switch \
	p_telept p_tick p_user r_bsp r_data r_draw r_main r_plane r_segs r_sky r_things sha1 sounds statdump \
	st_lib st_stuff s_sound tables v_video wi_stuff w_checksum w_file w_main w_wad z_zone w_file_stdc \
	i_input i_video doomgeneric mus2mid
OBJ = $(addprefix build/,$(addsuffix .o,$(SRC))) build/doomgeneric_vf320.o build/i_sound_vf320.o

# The engine is linked with LTO (FixedMul and the small renderer functions inline across
# files); the two platform files are not, so the study shim's --wrap still sees DG_DrawFrame
# and DG_GetTicksMs. The column drawers are unrolled (-funroll-loops, r_draw.c only).
LTO = -flto
CFLAGS_r_draw = -funroll-loops
luxdoom: $(OBJ)
	$(CC) -static $(ARCH) -flto=auto -w -o $@ $(OBJ) -lm -lpthread
# doomgeneric is copied and patched (patches/: widescreen as in Crispy Doom), the original stays untouched
build/src/.patched: $(wildcard patches/*.patch) | build
	rm -rf build/src && cp -r $(DG) build/src
	for p in patches/*.patch; do patch -s -d build/src -p1 < $$p || exit 1; done
	touch $@
build/%.o: build/src/.patched
	$(CC) $(CFLAGS) $(LTO) $(CFLAGS_$*) -c build/src/$*.c -o $@
build/doomgeneric_vf320.o: doomgeneric_vf320.c ../luxpadmap.h ../luxgame.h ../luxmenu/gamepad_focus.h build/src/.patched
	$(CC) $(CFLAGS) -Wall -c $< -o $@
build/i_sound_vf320.o: i_sound_vf320.c ../luxgame.h build/src/.patched
	$(CC) $(CFLAGS) -Wall -c $< -o $@
build:
	mkdir -p build
clean:
	rm -rf build luxdoom
