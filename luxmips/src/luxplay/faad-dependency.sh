# SPDX-License-Identifier: GPL-2.0-only
# Shared by both player builds. The caller sets faad (source cache), out and tc.
faad_ref=673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92
faad_archive=${FAAD_ARCHIVE:-"$faad/build-fixed/libfaad_fixed.a"}
faad_source="$faad/faad2"
if [ -n "${FAAD_SOURCE_ARCHIVE:-}" ]; then
    echo "26c1ef392a24daad88ae2b04abee305d41467acd5a5ca56254963a934243ef3d  $FAAD_SOURCE_ARCHIVE" | sha256sum -c -
    faad_source="$out/faad-source"
    mkdir -p "$faad_source"
    tar xzf "$FAAD_SOURCE_ARCHIVE" --strip-components=1 -C "$faad_source"
elif [ ! -d "$faad/faad2" ]; then
    mkdir -p "$faad"
    git clone --depth 1 --branch 2.11.2 https://github.com/knik0/faad2.git "$faad/faad2"
fi
if [ -z "${FAAD_SOURCE_ARCHIVE:-}" ] && [ "$(git -C "$faad_source" rev-parse HEAD)" != "$faad_ref" ]; then
    echo "expected FAAD2 2.11.2 commit $faad_ref" >&2
    exit 1
fi
if [ -n "${FAAD_ARCHIVE:-}" ] && [ ! -f "$faad_archive" ]; then
    echo "missing FAAD_ARCHIVE: $faad_archive" >&2
    exit 1
fi
if [ ! -f "$faad_archive" ]; then
    cmake -S "$faad_source" -B "$out/faad" -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER="${tc}gcc" \
        -DCMAKE_C_FLAGS=-march=74kc -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF
    cmake --build "$out/faad" --target faad_fixed --parallel "${JOBS:-4}"
    faad_archive="$out/faad/libfaad_fixed.a"
fi
