#!/bin/sh
# Build the standalone Android 13+ sender with the local Android SDK.
set -eu
umask 077
if [ "$#" != 1 ]; then echo "Usage: $0 output.apk" >&2; exit 2; fi
src=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
out=$(realpath -m "$1")
sdk=${ANDROID_HOME:?Set ANDROID_HOME to the Android SDK directory}
bt="$sdk/build-tools/${ANDROID_BUILD_TOOLS:-35.0.0}"
api="$sdk/platforms/${ANDROID_PLATFORM:-android-36}/android.jar"
keys=${XDG_DATA_HOME:-"$HOME/.local/share"}/luxmips/android
mkdir -p "$keys" "$(dirname "$out")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/classes" "$tmp/dex"
javac -J-Xmx512m -encoding UTF-8 --release 11 -cp "$api:$bt/core-lambda-stubs.jar" -d "$tmp/classes" "$src"/src/org/luxmips/cast/*.java
(cd "$tmp/classes" && jar cf "$tmp/classes.jar" .)
"$bt/d8" --min-api 33 --lib "$api" --output "$tmp/dex" "$tmp/classes.jar"
"$bt/aapt2" link -o "$tmp/res.apk" -I "$api" --manifest "$src/AndroidManifest.xml"
(cd "$tmp/dex" && zip -q -0 "$tmp/res.apk" classes.dex)
"$bt/zipalign" -f 4 "$tmp/res.apk" "$tmp/aligned.apk"
(
    flock 9
    if ! test -e "$keys/sender.p12"; then
        openssl rand -hex 24 > "$tmp/pass"
        keytool -genkeypair -keystore "$tmp/sender.p12" -storetype PKCS12 -alias luxcast \
            -keyalg RSA -keysize 3072 -validity 7300 -dname "CN=LuxMIPS Android sender" \
            -storepass:file "$tmp/pass" -keypass:file "$tmp/pass"
        install -m 600 "$tmp/pass" "$keys/sender.pass"
        install -m 600 "$tmp/sender.p12" "$keys/sender.p12"
    fi
    "$bt/apksigner" sign --ks "$keys/sender.p12" --ks-key-alias luxcast --ks-pass "file:$keys/sender.pass" \
         --out "$tmp/sender.apk" "$tmp/aligned.apk"
) 9>"$keys/sign.lock"
"$bt/apksigner" verify --print-certs "$tmp/sender.apk"
install -m 644 "$tmp/sender.apk" "$out"
