#!/usr/bin/env bash
# Kiem tra ket qua sau khi flash firmware CDC vao CC2531.
set -uo pipefail

echo "=== 1. USB enum (tim VID 1234:5678) ==="
lsusb | grep -i "1234:5678" || echo "(chua enum - co the do chan pull-up, thu ban p06/p07)"

echo "=== 2. Cong serial moi ==="
ls -l /dev/serial/by-id/ 2>/dev/null | grep -v -i -E "pico|sonoff|cp2102" || echo "(khong co cong moi)"

echo "=== 3. Kernel log CDC ==="
journalctl -k --no-pager -n 60 2>/dev/null | grep -i -E "cdc_acm|1234|new USB device" | tail -12 || true

echo "=== 4. z2m dang chay? ==="
docker ps --format '{{.Names}} {{.Status}}' | grep -E "zigbee2mqtt|mosquitto" || echo "(z2m chua chay)"
