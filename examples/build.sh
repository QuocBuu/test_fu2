#!/usr/bin/env bash
# Build both images of every example, or only of the examples given:
#   ./build.sh            ./build.sh 01 05            ./build.sh clean
# Output: build/images/<example>_uart.bin  boot 100 (writes iFlash over UART), then 000
#         build/images/<example>_xip.bin   boot 111 (external QSPI NOR, offset 0)
# An example with a UART_ONLY file has no XIP image; the file says why.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
sdk="${NEON_MDF_PATH:-$HOME/Desktop/neon_mdf/neon-mdf}"
out="$here/build"
[[ -f "$sdk/cmake/toolchain/arm-none-eabi.cmake" ]] || { echo "SDK not found: $sdk (set NEON_MDF_PATH)"; exit 1; }
if [[ "${1:-}" == clean ]]; then rm -rf "$out"; exit 0; fi

examples=()
if (($# == 0)); then
  examples=("$here"/[0-9][0-9]_*/)
else
  for id in "$@"; do
    match=("$here/$id"*/)
    [[ -f "${match[0]}CMakeLists.txt" ]] || { echo "No example: $id"; exit 1; }
    examples+=("${match[@]}")
  done
fi

# Examples build in parallel; the two variants of one example share its sdkconfig, so they run in turn.
build_one() {
  local dir="$1" failed=0 name variant image profile suffix work log
  name="$(basename "$dir")"
  for variant in uart xip; do
    image="$out/images/${name}_$variant.bin"
    rm -f "$image"
    if [[ $variant == xip && -f "$dir/UART_ONLY" ]]; then
      printf '%-20s %-5s SKIP  %s\n' "$name" "$variant" "$(head -1 "$dir/UART_ONLY")"
      continue
    fi
    if [[ $variant == uart ]]; then profile=normal suffix=""; else profile=xip suffix=_xip; fi
    work="$out/$name/$variant"
    log="$work/build.log"
    mkdir -p "$work"
    if cmake -S "$dir" -B "$work" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
         -DCMAKE_TOOLCHAIN_FILE="$sdk/cmake/toolchain/arm-none-eabi.cmake" \
         -DNEON_MDF_PATH="$sdk" -DNEON_MDF_TARGET=GT32U2086 -DNEON_MDF_PROFILE=$profile >"$log" 2>&1 &&
       cmake --build "$work" >>"$log" 2>&1 &&
       python3 "$sdk/tools/gt32u2086_flash.py" --image "$work/${name}_image$suffix.bin" --check-only >>"$log" 2>&1; then
      cp "$work/${name}_image$suffix.bin" "$image"
      printf '%-20s %-5s OK    %6d bytes  %s warnings\n' "$name" "$variant" "$(stat -c %s "$image")" \
        "$(grep 'warning:' "$log" | grep -vc 'variable-size enums' || true)"
    else
      printf '%-20s %-5s FAIL  %s\n' "$name" "$variant" "$log"
      grep -m5 -E 'error|Error' "$log" | sed "s/^/$(printf '%-20s %-5s' "$name" "$variant") | /" || true
      failed=1
    fi
  done
  return $failed
}
export -f build_one
export here sdk out
mkdir -p "$out/images"
jobs=$(nproc)
((jobs <= 4)) || jobs=4
printf '%s\0' "${examples[@]}" | xargs -0 -n1 -P "$jobs" bash -c 'set -uo pipefail; build_one "$1"' _ | sort
