#!/usr/bin/env bash
# Build va nap sketch PICO_CCDBG vao Pico (RP2040).
set -euo pipefail
cd "$(dirname "$0")"

FQBN=rp2040:rp2040:rpipico
HEX=sketch/build/sketch_pico.uf2

echo ">>> Compile Pico flasher"
arduino-cli compile --fqbn "$FQBN" sketch

# arduino-cli de UF2 that trong cache, khong phai --build-path
CACHE_UF2="$(find "$HOME/.cache/arduino/sketches" -name 'sketch.ino.uf2' -size +10k -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2-)"
[ -n "$CACHE_UF2" ] || { echo "Khong tim thay UF2 trong cache" >&2; exit 1; }
mkdir -p sketch/build
cp "$CACHE_UF2" "$HEX"
ls -lh "$HEX"

if [ "${1:-}" = "--upload" ]; then
  PORT="${2:-/dev/ttyACM1}"
  echo ">>> Nap vao $PORT"
  arduino-cli upload -p "$PORT" --fqbn "$FQBN" sketch
else
  echo "Nap bang tay: giu BOOTSEL, cam Pico, copy $HEX vao o RPI-RP2, roi cam lai."
fi
