#!/bin/sh
# Linux SDK for UPnP Devices, trimmed to the renderer role.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
prefix=${1:?install prefix}
cross=${2:?cross compiler prefix}
src="$top/scratchpad/third_party/dl-luxdlna/pupnp"
revision=79ff958ed1012e60faba84981481f76cea43c7f2
if [ ! -d "$src/.git" ]; then
    mkdir -p "$(dirname "$src")"
    git clone --depth 1 --branch release-1.14.31 https://github.com/pupnp/pupnp.git "$src"
fi
test "$(git -C "$src" rev-parse HEAD)" = "$revision"
cmake -S "$src" -B "$prefix/obj" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel \
    -DCMAKE_C_COMPILER="${cross}gcc" -DCMAKE_CXX_COMPILER="${cross}g++" \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DUPNP_BUILD_SHARED=OFF -DUPNP_BUILD_STATIC=ON -DUPNP_BUILD_SAMPLES=OFF \
    -DUPNP_ENABLE_CLIENT_API=OFF -DUPNP_ENABLE_IPV6=OFF -DBUILD_TESTING=OFF
cmake --build "$prefix/obj" --parallel 2
cmake --install "$prefix/obj"
