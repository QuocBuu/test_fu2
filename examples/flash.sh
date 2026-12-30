#!/usr/bin/env bash
# Program an example over UART0 (J4) and open the monitor:  ./flash.sh 01 [/dev/ttyUSB0]
# Set boot mode 100 first and press RESET (SW1) when the tool asks for it.
# This writes iFlash. The XIP image goes to the external NOR with a SPI programmer instead.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
sdk="${NEON_MDF_PATH:-$HOME/Desktop/neon_mdf/neon-mdf}"
[[ $# -ge 1 ]] || { sed -n '2,4p' "$0"; exit 1; }
image=("$here/build/images/$1"*_uart.bin)
[[ -f "${image[0]}" ]] || { echo "No image for $1: run ./build.sh $1"; exit 1; }
args=(--port "${2:-/dev/ttyUSB0}" --baud "${BAUD:-19200}" --image "${image[0]}")
if [[ "$(basename "${image[0]}")" == 14_* ]]; then # the SDK monitor cannot send keys
  python3 "$sdk/tools/gt32u2086_flash.py" "${args[@]}"
  exec python3 "$here/uart.py" "${2:-/dev/ttyUSB0}"
fi
exec python3 "$sdk/tools/gt32u2086_flash.py" "${args[@]}" --monitor --monitor-baud 19200
