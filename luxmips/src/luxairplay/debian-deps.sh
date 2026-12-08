#!/bin/sh
# Hash-checked Debian mipsel static libraries for the publisher and audio engine.
set -eu
cd "$(dirname "$0")"
mkdir -p build/deb build/deps
cd build
deps=$PWD/deps
fetch() {
 url=$1
 file=deb/${url##*/}
 if ! test -f "$file"; then
   curl -fsSL --retry 2 "https://deb.debian.org/debian/$url" -o "$file.part" ||
     curl -fsSL --retry 2 "https://snapshot.debian.org/file/$3" -o "$file.part"
   mv "$file.part" "$file"
 fi
 echo "$2  $file" | sha256sum -c -
 member=$(ar t "$file" | awk '/^data.tar./ {print;exit}')
 ar p "$file" "$member" | bsdtar -xf - -C "$deps"
}
case "${1:-}" in
avahi)
    fetch pool/main/a/avahi/libavahi-common-dev_0.8-10+deb12u1_mipsel.deb 60ced6cfa27dea5b9c8c020c636429bc1929f0c457c4ed152a993551a0dd7aa7 327aa19169ac337b2dfe255fafade65a535eb38c
    fetch pool/main/a/avahi/libavahi-core-dev_0.8-10+deb12u1_mipsel.deb 38ae1bd4f1df148cd9a24195e0571840297c8d8f04ec37dfb31d56d13df833cf 23a30bbdef27f0752230254a00c5342930fcef94
    ;;
audio)
    fetch pool/main/libc/libconfig/libconfig-dev_1.5-0.4_mipsel.deb 8ee2c5a17c81aac9a53b3d98d356eacbabbc6695ac52cb982a5abeff3377112c 5cc0ea7b19d9ff7238c57a416ef88a17a23a0eb1
    fetch pool/main/p/popt/libpopt-dev_1.19+dfsg-1_mipsel.deb 059fcdecc1843a9652cc62fc3f3c2d40ead84ee0c46f80cb4dbb433adc11b80b d07069ee72d171d954e5a5c104a19a01e5333274
    fetch pool/main/o/openssl/libssl-dev_3.0.20-1~deb12u2_mipsel.deb 2815e3aca29fc6eede705fcfad2d173ade003c935813a93c591bd92b32209427 5a4f9729d74dafbe68bd6675ca44cf539e3d2af7
    ;;
*) echo "usage: $0 avahi|audio" >&2; exit 2 ;;
esac
