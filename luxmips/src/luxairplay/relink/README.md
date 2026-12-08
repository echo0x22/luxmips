# Offline relinking of the static AirPlay programs

A clean AirPlay build can produce one self-contained set of link inputs per native executable. Each directory contains the application objects, full static archives, startup objects, ordered linker arguments, SHA-256 checksums and a Python 3 replay script. Six programs use the Bootlin glibc toolchain. The mirror renderer uses the musl soft-float toolchain. The eighth program, `luxairvideo`, is built with `CGO_ENABLED=0` and uses the Go build recipe.

## Capture a release build

Set an absolute output directory before the first build of the release. The seven final native link recipes invoke the capture wrapper. It runs the original GCC or G++ command, records GNU ld's actual inputs and tests a replay before publishing each directory. Shairport and the mirror receiver also reproduce the build's separate strip step. Captures use the compiler and linker versions used for that release. Start a new directory for a new release.

```sh
export LUX_RELINK_DIR="$PWD/relink-kit"
make -C luxmips/src/luxairplay install DESTDIR="$PWD/stage"
```

The capture wrapper's interface is `python3 relink/capture.py [--strip-after] NAME -- COMPILER ... -o OUTPUT`. With `LUX_RELINK_DIR` unset it executes the ordinary compiler command. Capturing an existing build requires rerunning each final link.

## Replay or replace a library

Use Linux, Python 3 and matching target GNU binutils. The linker and strip names and versions appear in each manifest. Python reads the inputs from the directory containing `replay.py`. The example assumes the appropriate target tools are on `PATH`. Supply `--ld` and, for the two separately stripped binaries, `--strip` to use explicit tool paths.

```sh
python3 relink-kit/luxairannounce/replay.py --output ./luxairannounce
python3 relink-kit/luxairannounce/replay.py \
    --replace libavahi-core.a="$PWD/rebuilt/libavahi-core.a" --output ./luxairannounce-custom
python3 relink-kit/luxairmirror-render/replay.py \
    --replace libc.a="$PWD/rebuilt-musl/libc.a" --output ./luxairmirror-render-custom
```

An ordinary replay checks the captured inputs and requires the output SHA-256 to match the release. To substitute several ABI-compatible libraries or startup objects together, repeat `--replace`. Use a unique basename or the full manifest input key. Each replacement participates in the original link order and archive search groups. The replayer verifies every unchanged input and prints the new ELF checksum. An unsuccessful replay leaves the requested output untouched.

The manifest preserves every explicit library search directory, including empty ones. GNU MIPS ld can assign GOT entries differently if a named library search is collapsed to a direct path. Replay creates these directories temporarily using only the supplied archives. Running it needs the target binutils and their host runtime. All target libc, GCC runtime, third-party and startup link inputs come from the kit or the specified replacements.

## Check the installed binaries

From the release source root, compare every native replay with its actual staged executable. The optional replacement tests add a marker to one linked member each in glibc, musl and Avahi and read it back from the relinked ELF. They operate on temporary copies.

```sh
python3 luxmips/src/luxairplay/relink/verify.py relink-kit stage \
    --tc /opt/bootlin/bin/mipsel-linux- \
    --soft-tc /opt/soft/bin/mipsel-linux-muslsf- --test-replacements
```
