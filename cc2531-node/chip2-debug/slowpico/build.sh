#!/bin/bash
# Build bản Pico "slow/chẩn đoán" cho chip #2. Không đụng tới pico-flasher/.
set -e
cd "$(dirname "$0")"
FQBN=rp2040:rp2040:rpipico
arduino-cli compile --fqbn "$FQBN" --output-dir build . "$@"
echo
echo "UF2: $(pwd)/build/slowpico.ino.uf2"
echo "Nạp tay: giữ BOOTSEL, cắm Pico, copy file trên vào ổ RPI-RP2."
