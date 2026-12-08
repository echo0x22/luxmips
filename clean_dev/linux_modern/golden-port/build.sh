#!/usr/bin/env bash
set -euo pipefail
port_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mode=${1:-host}
case "$mode" in
  host) options=() ;;
  sanitize) options=(-DVF_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug) ;;
  mips)
    compiler=${CROSS_COMPILE:-"$port_dir/../toolchain-7x/bin/mipsel-linux-"}gcc
    options=(-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mips
      -DCMAKE_C_COMPILER="$compiler" -DVF_STATIC=ON
      '-DCMAKE_C_FLAGS=-EL -mabi=32 -mhard-float -march=mips32r2')
    ;;
  *) echo "Usage: $0 [host|sanitize|mips]" >&2; exit 2 ;;
esac
cmake -S "$port_dir" -B "$port_dir/build/$mode" -DCMAKE_BUILD_TYPE=Release "${options[@]}"
cmake --build "$port_dir/build/$mode" --parallel 2
if [[ "$mode" != mips ]]; then
  ctest --test-dir "$port_dir/build/$mode" --output-on-failure
  python3 "$port_dir/tests/test_app.py" "$port_dir/build/$mode/vf320-ui"
  python3 "$port_dir/tests/test_font.py" "$port_dir/build/$mode/test_font"
  python3 "$port_dir/tests/test_frame.py" "$port_dir/build/$mode/vf320-frame"
  python3 "$port_dir/tests/test_wpa.py" "$port_dir/build/$mode/vf320-net" "$port_dir/build/$mode/test_wpa_recovery"
else
  qemu-mipsel "$port_dir/build/mips/test_core"
  qemu-mipsel "$port_dir/build/mips/test_surface"
  qemu-mipsel "$port_dir/build/mips/test_network"
  qemu-mipsel "$port_dir/build/mips/test_capture"
  qemu-mipsel "$port_dir/build/mips/test_ir_timing"
  qemu-mipsel "$port_dir/build/mips/test_ddc"
  qemu-mipsel "$port_dir/build/mips/test_hdmi"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_capture"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_phy"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_measure"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_eq"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_calibrate"
  qemu-mipsel "$port_dir/build/mips/test_hdmi_avi"
  qemu-mipsel "$port_dir/build/mips/test_vin"
  qemu-mipsel "$port_dir/build/mips/test_vin_windows"
  qemu-mipsel "$port_dir/build/mips/test_video"
  qemu-mipsel "$port_dir/build/mips/test_tile"
  if rg -q '^VF_AUDIO_CLIENT:BOOL=ON$' "$port_dir/build/mips/CMakeCache.txt"; then
    qemu-mipsel "$port_dir/build/mips/test_hdmi_audio"
  fi
  python3 "$port_dir/tests/test_app.py" "$port_dir/build/mips/vf320-ui" --qemu "$(command -v qemu-mipsel)"
  python3 "$port_dir/tests/test_font.py" "$port_dir/build/mips/test_font" --qemu "$(command -v qemu-mipsel)"
  python3 "$port_dir/tests/test_frame.py" "$port_dir/build/mips/vf320-frame" --qemu "$(command -v qemu-mipsel)"
  python3 "$port_dir/tests/test_wpa.py" "$port_dir/build/mips/vf320-net" "$port_dir/build/mips/test_wpa_recovery" --qemu "$(command -v qemu-mipsel)"
fi
