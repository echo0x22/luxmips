#!/bin/sh
# Build LuxLink: the debug APK (signed with the local debug key) and the release APK, signed only
# when a keystore is given. No key is kept in the repository.
#
#   ./build-release.sh OUTDIR                       debug + unsigned release
#   LUXLINK_KEYSTORE=ks.p12 LUXLINK_KEY_ALIAS=luxlink LUXLINK_KS_PASS_FILE=pass.txt ./build-release.sh OUTDIR
#
# Needs JDK 17 or 21 (AGP does not run on newer ones), the Android SDK (platform 37, build-tools 36 or newer)
# and Gradle 9.x (the wrapper, or the system gradle).
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
out=$(realpath -m "${1:?usage: $0 OUTDIR}")
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-21-openjdk}
sdk=${ANDROID_HOME:-$(sed -n 's/^sdk.dir=//p' "$here/local.properties" 2>/dev/null || true)}
sdk=${sdk:-/opt/android-sdk}
bt=$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)
cd "$here"
g=./gradlew; command -v gradle >/dev/null 2>&1 && [ -z "${USE_WRAPPER:-}" ] && g=gradle
$g --console=plain :proto:test :app:assembleDebug :app:assembleRelease
mkdir -p "$out"
ver=$(sed -n 's/.*versionName = "\(.*\)".*/\1/p' app/build.gradle.kts)
cp app/build/outputs/apk/debug/app-debug.apk "$out/luxlink-$ver-debug.apk"
rel=app/build/outputs/apk/release/app-release-unsigned.apk
if [ -n "${LUXLINK_KEYSTORE:-}" ]; then
	"$bt/zipalign" -f -p 4 "$rel" "$out/luxlink-$ver-aligned.apk"
	"$bt/apksigner" sign --ks "$LUXLINK_KEYSTORE" --ks-key-alias "${LUXLINK_KEY_ALIAS:?}" \
		--ks-pass "file:${LUXLINK_KS_PASS_FILE:?}" --out "$out/luxlink-$ver-release.apk" "$out/luxlink-$ver-aligned.apk"
	rm -f "$out/luxlink-$ver-aligned.apk"
	"$bt/apksigner" verify --print-certs "$out/luxlink-$ver-release.apk"
else
	"$bt/zipalign" -f -p 4 "$rel" "$out/luxlink-$ver-release-unsigned.apk"
	echo "release APK left unsigned (set LUXLINK_KEYSTORE to sign)"
fi
"$bt/apksigner" verify "$out/luxlink-$ver-debug.apk"
(cd "$out" && sha256sum *.apk > SHA256SUMS && cat SHA256SUMS)
