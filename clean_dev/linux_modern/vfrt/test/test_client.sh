#!/bin/sh
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tc=${TC:-$src/../../toolchain-7x/bin/mipsel-linux-}
for test in client cube; do
    mkdir -p "$tmp/$test-host" "$tmp/$test-mips"
    gcc -O2 -pthread "$src/${test}_test.c" -o "$tmp/test"
    (cd "$tmp/$test-host" && "$tmp/test")
    "${tc}gcc" -O2 -pthread -static -s "$src/${test}_test.c" -o "$tmp/test-mips"
    (cd "$tmp/$test-mips" && qemu-mipsel-static -cpu 74Kf "$tmp/test-mips")
done
