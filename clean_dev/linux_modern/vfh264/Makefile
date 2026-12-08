# vfh264: static MIPS device tool + host builds for the tests.  Use /usr/bin/make (the shell's `make`
# is an alias).  Targets:
#   all (default)  build/vfh264-test (static, mipsel), build/libvfh264.so and build/vfh264-test-host (host)
#   test           trace comparison against the vendor driver + output-order / untile / MD5 checks +
#                  slice headers with emulation-prevention bytes (mk_epb_streams.py streams)
#   clean
TC	?= ../toolchain-7x/bin/mipsel-linux-
HOSTCC	?= cc
CFLAGS	?= -O2
WARN	:= -std=c99 -Wall -Wextra -D_DEFAULT_SOURCE
B	:= build

all: $(B)/vfh264-test $(B)/libvfh264.so $(B)/vfh264-test-host

$(B)/vfh264-test: vfh264-test.c vfh264.c vfh264.h | $(B)
	$(TC)gcc $(WARN) $(CFLAGS) -static -o $@ vfh264-test.c vfh264.c
	$(TC)strip $@

$(B)/libvfh264.so: vfh264.c vfh264.h | $(B)
	$(HOSTCC) $(WARN) $(CFLAGS) -shared -fPIC -o $@ vfh264.c

$(B)/vfh264-test-host: vfh264-test.c vfh264.c vfh264.h | $(B)
	$(HOSTCC) $(WARN) $(CFLAGS) -o $@ vfh264-test.c vfh264.c

test: $(B)/libvfh264.so $(B)/vfh264-test-host
	python3 test_traces.py
	python3 test_output.py
	python3 test_epb.py

$(B):
	mkdir -p $@

clean:
	rm -rf $(B)

.PHONY: all test clean
