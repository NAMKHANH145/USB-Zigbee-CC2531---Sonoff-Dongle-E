#!/usr/bin/env bash
set -euo pipefail

docker rm -f zigbee2mqtt 2>/dev/null || true

# Mosquitto dùng chung cho cả 2 dongle, giữ chạy.
echo "Đã tắt zigbee2mqtt. Dữ liệu vẫn còn trong data-sonoff/ hoặc data-cc2531/."
echo "Tắt luôn broker: docker rm -f zigbee-mosquitto"
