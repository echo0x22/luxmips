# SPDX-License-Identifier: GPL-2.0-only
# luxcdb: Luanti content from ContentDB on the projector (../luxanti/DESIGN-content.md, README.md).
# Use /usr/bin/make. Targets:
#   luxcdb           static soft-float MIPS32r2 binary for the projector (stripped)          [default]
#   luxcdb-host      the same sources and pinned libraries for x86, with test hooks (-DLUXCDB_TEST)
#   deps             fetch (pinned, checked) and build Mbed TLS, curl, jsmn for MIPS and the host
#   check            host tests: JSON, settings files, zip (hostile corpus), network
#                    against a local HTTPS mirror, install/recover with a crash at every step, worlds
#   check-mips       the unit suite and an install from the mirror with the MIPS binary (qemu-mipsel)
#   fuzz             libFuzzer drivers (clang), FUZZ_TIME seconds each (default 600)
#   check-softfloat  no FPU instruction in the MIPS binary
#   licence-check    no Everest (Hacl_) or OpenSSL symbol in the binary; SPDX headers on our sources
#                    (git's file list, or find outside a checkout) and on ../luxanti/luxanti-run
#   catalog          catalog/catalog.tsv from census/census-2026-11-23.json and catalog/overrides.tsv
#   catalog-check    (network) releases that moved since the catalogue, games new on ContentDB
#   uikeys           build/uikeys: scripted remote/pad keys through uinput, for device tests
ROOT    := ../../..
TP      := $(ROOT)/scratchpad/third_party
DL      ?= $(TP)/dl-luxcdb
LA      := ../luxanti
LADEPS  := $(TP)/dl-luanti/deps
MUSL    ?= $(TP)/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
CROSS   := $(abspath $(MUSL))/bin/mipsel-linux-muslsf-
B       := build
MSYS    := $(B)/mips
HSYS    := $(B)/host
LASYS   := $(LA)/build/sysroot
QEMU    ?= qemu-mipsel
HOSTCC  ?= gcc

SRC     := luxcdb.c cdb_util.c cdb_net.c cdb_json.c cdb_api.c cdb_zip.c cdb_install.c cdb_world.c cdb_fix.c ltconf.c
HDR     := $(wildcard *.h) ../luxi18n.h config/lux_tls_user.h config/lux_crypto_user.h
# the build time: TLS waits for a clock at least this late (HTTP Date resync otherwise)
BUILD_TIME ?= $(shell date +%s)
ARCH    := -march=74kc -mtune=74kc -msoft-float -mno-mips16 -mno-dsp -mno-dspr2 -fno-pic -mno-shared
WARN    := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wshadow -Wformat=2 -Wno-format-nonliteral
DEFS    := '-DMBEDTLS_USER_CONFIG_FILE="lux_tls_user.h"' \
	   '-DTF_PSA_CRYPTO_USER_CONFIG_FILE="lux_crypto_user.h"' -DLUXCDB_BUILD_TIME=$(BUILD_TIME)
MLIBS   := $(MSYS)/lib/libcurl.a $(MSYS)/lib/libmbedtls.a $(MSYS)/lib/libmbedx509.a $(MSYS)/lib/libtfpsacrypto.a \
	   $(LASYS)/lib/libpng.a $(LASYS)/lib/libz.a -lpthread
HLIBS   := $(HSYS)/lib/libcurl.a $(HSYS)/lib/libmbedtls.a $(HSYS)/lib/libmbedx509.a $(HSYS)/lib/libtfpsacrypto.a \
	   $(HSYS)/lib/libpng.a $(HSYS)/lib/libz.a -lpthread -lm

all: luxcdb

deps: $(MSYS)/.built $(HSYS)/.built

$(DL)/.fetched: deps.sh deps.sha256
	./deps.sh fetch $(DL)
	touch $@

$(LASYS)/lib/libpng.a:
	$(MAKE) -C $(LA) deps

$(MSYS)/.built: $(DL)/.fetched deps.sh config/lux_tls_user.h config/lux_crypto_user.h $(LASYS)/lib/libpng.a
	./deps.sh build mips $(DL) $(MSYS) $(CROSS) $(LASYS)
	touch $@

$(HSYS)/.built: $(DL)/.fetched deps.sh config/lux_tls_user.h config/lux_crypto_user.h
	./deps.sh build host $(DL) $(HSYS) $(LADEPS)
	touch $@

luxcdb: $(B)/luxcdb.unstripped
	$(CROSS)strip -o $@ $<
	@ls -l $@

$(B)/luxcdb.unstripped: $(SRC) $(HDR) $(MSYS)/.built
	$(CROSS)gcc $(ARCH) -O2 -ffunction-sections -fdata-sections $(WARN) $(DEFS) -I$(MSYS)/include -I$(LASYS)/include \
		-static -no-pie -Wl,--gc-sections -o $@ $(SRC) $(MLIBS)

# x86: the same code with the test hooks (LUXCDB_BASE/CDN/CAFILE, LUXCDB_CRASH_AT, ...)
luxcdb-host: $(SRC) $(HDR) $(HSYS)/.built
	$(HOSTCC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) $(DEFS) -DLUXCDB_TEST \
		-I$(HSYS)/include -o $@ $(SRC) $(HLIBS)

# the MIPS binary with the test hooks and heap accounting (LUXCDB_HEAPSTAT=1), for check-mips
HEAPWRAP := -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
$(B)/luxcdb-test-mips: $(SRC) $(HDR) $(MSYS)/.built test/heapstat.c
	$(CROSS)gcc $(ARCH) -O2 $(WARN) $(DEFS) -DLUXCDB_TEST -I$(MSYS)/include -I$(LASYS)/include \
		-static -no-pie $(HEAPWRAP) -o $@ $(SRC) test/heapstat.c $(MLIBS)

# the texts luxcdb writes for LuxMenu in every language (lang/<code>.lang, luxi18n.h): check them, and
# install them as DESTDIR/usr/share/luxmips/lang/luxcdb/<code>.lang (the rootfs/dist step must do this)
lang-check:
	python3 ../../tools/luxi18n.py check lang
install-lang: lang-check
	mkdir -p $(DESTDIR)/usr/share/luxmips/lang/luxcdb
	install -m 644 lang/*.lang $(DESTDIR)/usr/share/luxmips/lang/luxcdb/

# scripted keys for device tests (a temporary uinput remote or pad): test/uikeys.c
uikeys: test/uikeys.c
	$(CROSS)gcc $(ARCH) -O2 $(WARN) -static -no-pie -s -o $(B)/uikeys $<

# unit tests (C): JSON, settings files, zip names, markdown, folder names, PNG reduction
UNIT_SRC := test/unit.c cdb_util.c cdb_json.c ltconf.c cdb_zip.c cdb_fix.c cdb_world.c cdb_api.c cdb_net.c cdb_install.c
$(B)/unit-host: $(UNIT_SRC) $(HDR) $(HSYS)/.built
	@mkdir -p $(B)
	$(HOSTCC) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) $(DEFS) -DLUXCDB_TEST -I. \
		-I$(HSYS)/include -o $@ $(UNIT_SRC) $(HLIBS)
$(B)/unit-mips: $(UNIT_SRC) $(HDR) $(MSYS)/.built
	@mkdir -p $(B)
	$(CROSS)gcc $(ARCH) -O2 $(WARN) $(DEFS) -DLUXCDB_TEST -I. -I$(MSYS)/include -I$(LASYS)/include \
		-static -no-pie -o $@ $(UNIT_SRC) $(MLIBS)

# temporary trees of the tests
TEST_TMP ?= $(abspath $(ROOT)/scratchpad/luxcdb-test)
TEST_ENV := LUXCDB_TEST_TMP=$(TEST_TMP)

check: luxcdb-host $(B)/unit-host
	@mkdir -p $(TEST_TMP)
	ASAN_OPTIONS=detect_leaks=1 $(B)/unit-host
	$(TEST_ENV) python3 -I test/run_tests.py --bin $(abspath luxcdb-host) --unit $(abspath $(B)/unit-host)

check-mips: $(B)/luxcdb-test-mips $(B)/unit-mips
	@mkdir -p $(TEST_TMP)
	$(QEMU) -cpu 24KEc $(B)/unit-mips
	$(TEST_ENV) python3 -I test/run_tests.py --bin $(abspath $(B)/luxcdb-test-mips) --unit $(abspath $(B)/unit-mips) \
		--runner "$(QEMU) -cpu 24KEc" --quick

FUZZ_TIME ?= 600
FUZZ_SRC := cdb_util.c cdb_json.c ltconf.c cdb_zip.c cdb_fix.c
fuzz: $(HSYS)/.built
	@mkdir -p $(B)/fuzz
	python3 -I test/mkseeds.py $(B)/fuzz/seeds
	for t in json zip conf png; do \
		clang -O1 -g -fsanitize=fuzzer,address,undefined $(DEFS) -DLUXCDB_TEST -DFUZZ_$$t -I. -I$(HSYS)/include \
			-o $(B)/fuzz/$$t test/fuzz.c $(FUZZ_SRC) $(HSYS)/lib/libpng.a $(HSYS)/lib/libz.a -lm || exit 1; \
		mkdir -p $(B)/fuzz/corpus-$$t; \
		$(B)/fuzz/$$t -max_total_time=$(FUZZ_TIME) -rss_limit_mb=1024 $(B)/fuzz/corpus-$$t $(B)/fuzz/seeds/$$t || exit 1; \
	done

FPU_RE := \b(lwc1|swc1|ldc1|sdc1|lwxc1|swxc1|ldxc1|sdxc1|mtc1|mfc1|mthc1|mfhc1|ctc1|cfc1|bc1[ft]l?|(add|sub|mul|div|abs|neg|mov|sqrt|recip|rsqrt|madd|msub|nmadd|nmsub|c\.[a-z]+|cvt\.[a-z]+|trunc\.[a-z]+|round\.[a-z]+|ceil\.[a-z]+|floor\.[a-z]+|mov[fnzt])\.(s|d|ps))\b
check-softfloat: luxcdb
	@$(CROSS)readelf -A luxcdb | grep -E 'FP ABI'
	@if $(CROSS)readelf -l luxcdb | grep -qE 'INTERP|DYNAMIC'; then echo "NOT static"; exit 1; \
	 else echo "static: no PT_INTERP, no PT_DYNAMIC"; fi
	@n=$$($(CROSS)objdump -d --no-show-raw-insn $(B)/luxcdb.unstripped | grep -cE '$(FPU_RE)'); \
	 echo "FPU instructions in luxcdb: $$n"; test $$n -eq 0

licence-check: luxcdb
	@! $(CROSS)nm $(B)/luxcdb.unstripped | grep -E ' (Hacl_|OPENSSL_|SSL_CTX_new|EVP_)' || { echo "licence-check: forbidden symbols"; exit 1; }
	@echo "licence-check: no Everest (Hacl_*) and no OpenSSL symbols in luxcdb"
	@$(MAKE) -s spdx-check

spdx-check:
	@files=$$(git ls-files --others --cached --exclude-standard -- . ../luxanti/luxanti-run 2>/dev/null); \
	 [ -n "$$files" ] || files=$$(find . ../luxanti/luxanti-run -path ./build -prune -o -type f -print); \
	 files=$$(printf '%s\n' $$files | grep -E '\.(c|h|py|sh|lua)$$|Makefile$$|deps\.sh$$|luxanti-run$$'); \
	 [ -n "$$files" ] || { echo "licence-check: no sources found"; exit 1; }; \
	 missing=$$(grep -L 'SPDX-License-Identifier' $$files < /dev/null); \
	 if [ -n "$$missing" ]; then echo "licence-check: no SPDX header: $$missing"; exit 1; fi; \
	 echo "licence-check: SPDX headers present ($$(printf '%s\n' $$files | wc -l) files)"

catalog: census/census-2026-11-23.json catalog/overrides.tsv catalog/mkcatalog.py
	python3 -I catalog/mkcatalog.py census/census-2026-11-23.json catalog/overrides.tsv catalog/catalog.tsv

catalog-check:
	python3 -I catalog/mkcatalog.py --check catalog/catalog.tsv

clean:
	rm -rf $(B)/luxcdb.unstripped $(B)/luxcdb-test-mips $(B)/unit-host $(B)/unit-mips $(B)/fuzz luxcdb luxcdb-host

.PHONY: all deps check check-mips fuzz check-softfloat licence-check spdx-check catalog catalog-check clean uikeys
