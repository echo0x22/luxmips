# luxairgroup, the Cast menu's AirPlay row (one PIN for all three receivers); check runs
# test_group.py on the host and under QEMU.
TOP := ../../../..
TC ?= $(TOP)/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-
WARN := -O2 -Wall -Wextra -Werror
.PHONY: all host install check
all: build/luxairgroup
	$(MAKE) -C ../video all
host: build/luxairgroup-host
build/luxairgroup: group.c
	@mkdir -p $(@D)
	$(if $(LUX_RELINK_DIR),python3 ../relink/capture.py luxairgroup --) $(TC)gcc $(WARN) -march=74kc -static -s $< -o $@
build/luxairgroup-host: group.c
	@mkdir -p $(@D)
	$(CC) $(WARN) $< -o $@
install: all
	test -n "$(DESTDIR)"
	$(MAKE) -C ../video install DESTDIR="$(abspath $(DESTDIR))"
	install -Dm755 build/luxairgroup "$(DESTDIR)/usr/local/bin/luxairgroup"
check: host build/luxairgroup
	python3 test_group.py build/luxairgroup-host
	QEMU_CPU=74Kf python3 test_group.py build/luxairgroup
