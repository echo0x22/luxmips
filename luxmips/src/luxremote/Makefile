# LuxRemote: the phone remote (HTTP + WebSocket server, uinput). Use /usr/bin/make.
#   make            luxremote (static mipsel) and luxremote-host (laptop build: events to stderr)
#   make web.h      the page and its files (mkweb.py; Pillow, numpy, fontTools + brotli)
#   make kmod       kmod/uinput.ko against the running kernel tree (drm1 has no CONFIG_INPUT_UINPUT)
#   make test       host protocol test (test/wsclient.py)
#   make qr-test    the page's QR encoder against ../luxterm/qrcodegen.c, bit for bit (node)
#   make page-test  the page in headless Chrome (test/pagetest.py: playwright, zbarimg)
#   make gyro-test  the air mouse and the pad's GYRO against simulated hand motion (test/gyrotest.py:
#                   playwright, numpy), in a network namespace of its own; GYRO_ARGS=--full: every trace
#   make fpu-check  the MIPS objects must not contain FPU instructions
#   make install-lang DESTDIR=/path   lang/*.lang to /usr/share/luxmips/lang/luxremote/ (the projector's
#                   language for the code screen and the page; the page's own words are in web.h)
TC = ../../../clean_dev/linux_modern/toolchain-7x/bin
CC_MIPS = $(TC)/mipsel-linux-gcc
OBJDUMP_MIPS = $(TC)/mipsel-buildroot-linux-gnu-objdump
KSRC = ../../../clean_dev/linux_modern/worktrees/linux-7.4-rc5
CFLAGS_COMMON = -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -fno-strict-aliasing -D_GNU_SOURCE
CFLAGS_MIPS = -O2 -march=74kc $(CFLAGS_COMMON)
CFLAGS_HOST = -O1 -g -DLR_HOST -Wno-unused-function $(CFLAGS_COMMON)

SRC = luxremote.c crypto.c uin.c screen.c apps.c ../luxterm/qrcodegen.c
HDRS = ../luxnet.h ../luxpadmap.h lr.h web.h ../luxvol/luxvol.h ../luxterm/qrcodegen.h

all: luxremote luxremote-host

web.h: mkweb.py web/index.html web/lang/*.lang lang/*.lang
	python3 mkweb.py web.h

luxremote: $(SRC) $(HDRS)
	mkdir -p build
	for f in $(SRC); do b=$$(basename $$f .c); \
		$(CC_MIPS) $(CFLAGS_MIPS) -c $$f -o build/$$b.o || exit 1; done
	$(CC_MIPS) -static -s -o $@ $(addprefix build/,$(notdir $(SRC:.c=.o)))

luxremote-host: $(SRC) $(HDRS)
	$(CC) $(CFLAGS_HOST) -fsanitize=address,undefined -o $@ $(SRC)

kmod:
	PATH=$(abspath $(TC)):$$PATH $(MAKE) -C $(KSRC) ARCH=mips CROSS_COMPILE=mipsel-linux- M=$(CURDIR)/kmod modules

test: luxremote-host
	python3 test/wsclient.py

qr-test:
	python3 test/qrtest.py

page-test: luxremote-host
	python3 test/pagetest.py

# (the server listens on every interface and the page wants an address that is not loopback)
gyro-test: luxremote-host
	unshare -rn sh -c 'ip link set lo up && ip link add dummy0 type dummy && ip addr add 10.77.0.2/24 dev dummy0 && \
		ip link set dummy0 up && exec python3 test/gyrotest.py $(GYRO_ARGS)'

fpu-check: luxremote
	@! $(OBJDUMP_MIPS) -d build/*.o | grep -E '\s(lwc1|swc1|ldc1|sdc1|mtc1|mfc1|cvt\.|add\.[sd]|sub\.[sd]|mul\.[sd]|div\.[sd]|c\.[a-z]+\.[sd]|mov\.[sd])\s' \
		&& echo "fpu-check: no FPU instructions in the LuxRemote objects"

clean:
	rm -rf build luxremote luxremote-host
	cd kmod && rm -f *.o *.ko *.mod *.mod.c .*.cmd modules.order Module.symvers .module-common.o

install-lang:
	install -d $(DESTDIR)/usr/share/luxmips/lang/luxremote
	install -m644 lang/*.lang $(DESTDIR)/usr/share/luxmips/lang/luxremote/

.PHONY: all kmod test qr-test page-test gyro-test fpu-check install-lang clean
