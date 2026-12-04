#!/usr/bin/env bash
# Chạy Zigbee2MQTT + Mosquitto. Không cần Docker Compose.
#   ./start.sh            # dùng Sonoff Dongle-E (mặc định)
#   ./start.sh sonoff     # như trên
#   ./start.sh cc2531     # dùng CC2531 ZNP
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"

SONOFF_ID="usb-Itead_Sonoff_Zigbee_3.0_USB_Dongle_Plus_V2_6401d88e3bb5f011929922b29050ea0e-if00-port0"

case "${1:-sonoff}" in
  sonoff)
    DEV="/dev/serial/by-id/$SONOFF_ID"
    [ -e "$DEV" ] || DEV=/dev/ttyUSB0
    TPL="$DIR/configuration-sonoff.yaml"
    DATA="$DIR/data-sonoff"
    ;;
  cc2531)
    DEV=/dev/ttyACM0
    TPL="$DIR/configuration-cc2531.yaml"
    DATA="$DIR/data-cc2531"
    ;;
  *)
    echo "Dùng: $0 [sonoff|cc2531]"
    exit 1
    ;;
esac

[ -e "$DEV" ] || { echo "Không thấy $DEV — cắm dongle rồi thử lại."; exit 1; }

mkdir -p mosquitto-data "$DATA"

# Config riêng cho từng dongle, tạo 1 lần rồi giữ nguyên (chứa network key).
if [ ! -f "$DATA/configuration.yaml" ]; then
  cp "$TPL" "$DATA/configuration.yaml"
  sed -i "s|@PORT@|$DEV|" "$DATA/configuration.yaml"
fi

NET=zigbee
docker network inspect "$NET" >/dev/null 2>&1 || docker network create "$NET" >/dev/null

if docker container inspect zigbee-mosquitto >/dev/null 2>&1; then
  docker start zigbee-mosquitto >/dev/null
else
  docker run -d --name zigbee-mosquitto --restart unless-stopped \
    --network "$NET" -p 1883:1883 \
    -v "$DIR/mosquitto/mosquitto.conf:/mosquitto/config/mosquitto.conf:ro" \
    -v "$DIR/mosquitto-data:/mosquitto/data" \
    eclipse-mosquitto:2 >/dev/null
fi

docker rm -f zigbee2mqtt >/dev/null 2>&1 || true
docker run -d --name zigbee2mqtt --restart unless-stopped \
  --network "$NET" -p 8080:8080 \
  --device "$DEV" \
  -v "$DATA:/app/data" \
  -v /run/udev:/run/udev:ro \
  -e TZ=Asia/Ho_Chi_Minh \
  koenkk/zigbee2mqtt:latest >/dev/null

echo "Dongle : $DEV"
echo "Dữ liệu: $DATA"
echo "Giao diện: http://localhost:8080"
echo "Log: docker logs -f zigbee2mqtt"
