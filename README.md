# USB Zigbee CC2531 → Sonoff Dongle-E → zigbee2mqtt

Chuỗi chạy được, đã kiểm chứng trên phần cứng thật:

```
PC  ──USB CDC──►  CC2531 (firmware tự build)  ──Zigbee 3.0, PAN 0x1A63, ch11──►
Sonoff Dongle-E (EmberZNet 8.0.3)  ──EZSP/USB──►  zigbee2mqtt  ──MQTT──►  PC
```

Gõ một ký tự vào `/dev/ttyACM*` → CC2531 gửi một ZCL Report → coordinator nhận →
`zigbee2mqtt` log `Received Zigbee message from '<ieee>'`.

---

## 1. Hai firmware CC2531 trong lab (đều là bản phát hành cuối)

| | CC2531 #1 | CC2531 #3 |
|---|---|---|
| IEEE | `00:12:4b:00:0f:eb:81:c6` | `00:12:4b:00:09:f0:bd:63` |
| USB | `1209:cc31` | `1209:cc31` |
| Tên USB | `TI CC2531 Zigbee 1209` | `TI CC2531 Zigbee 1209` |
| Serial | `00124B000FEB81C6` | `00124B0009F0BD63` |
| by-id | `usb-opencode_TI_CC2531_Zigbee_1209_00124B000FEB81C6-if00` | `usb-opencode_TI_CC2531_Zigbee_1209_00124B0009F0BD63-if00` |
| Ảnh nạp | `cc2531-node/app-128k-assoc/build/firmware.hex` (VERIFY OK) | y hệt (VERIFY OK) |

Hai con chạy **cùng một ảnh**, khác nhau ở serial (lấy từ IEEE) nên
`/dev/serial/by-id` không còn trùng tên.

## 2. Thành phần

| Thư mục | Nội dung |
|---|---|
| `cc2531-node/app-128k-assoc/` | **firmware CC2531** (C, LLVM/SDCC, `src/main.c`, `src/usb_cdc.c`, `src/usb_tx.c`) |
| `cc2531-node/app-128k-assoc/build/firmware.hex` | ảnh phát hành (92 404 B, 128 KB flash, còn ~8 KB) |
| `cc2531-node/pico-flasher/cc_flash.py` | nạp chip qua Raspberry Pi Pico (`/dev/ttyACM0`) |
| `data-sonoff/` | dữ liệu zigbee2mqtt của coordinator Sonoff |
| `pc/` | `z2mctl.py` (MQTT), `uart_text.py` (gửi text), `chip_read.py` |
| `HANDOFF.md` | nhật ký kỹ thuật đầy đủ (§1–§15), gồm cả các ngõ cụt |
| `PLAN.md` | việc còn lại (mục 3 và 4) |

`cc2531-node/llvm-src`, `llvm-toolchain`, `stack` là bộ biên dịch — **không** đưa lên git.

## 3. Chạy

```bash
./start.sh                      # dựng zigbee2mqtt + mosquitto (Sonoff làm coordinator)
docker exec zigbee-mosquitto mosquitto_pub -h localhost   -t zigbee2mqtt/bridge/request/permit_join -m '{"value":true,"time":254}'
# reset CC2531 (rút/cắm lại USB hoặc qua Pico: I, D, S), chờ ~40 s

printf 'HELLO' > /dev/ttyACM1    # gửi text qua Zigbee
docker logs --since 20s zigbee2mqtt 2>&1 | sed 's/\x1b\[[0-9;]*m//g' \
  | grep -E "Received Zigbee message|senderShortId"
```

Nạp firmware:

```bash
cd cc2531-node
python3 pico-flasher/cc_flash.py --port /dev/ttyACM0 \      # Pico = /dev/ttyACM0
        flash app-128k-assoc/build/firmware.hex
```

Biên dịch lại (Docker, ~1 phút):

```bash
cd cc2531-node
docker run --rm -e PYTHONPATH=/pydeps \
  -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
  -v "$PWD":/work -v /tmp/pydeps:/pydeps -v "$HOME/miniconda3:$HOME/miniconda3" \
  -w /work/stack build-env:1 "$HOME/miniconda3/bin/python3" tools/llvm/firmware.py \
  --tools ../llvm-toolchain/bin --llvm-src ../llvm-src \
  --output /work/app-128k-assoc/build --board external --image join --variant app \
  --app ../app-128k-assoc
```

## 4. Trạng thái

| Hạng mục | Trạng thái |
|---|---|
| Join `PAN 0x1A63`, ch11, TC `USE_PRECONFIGURED_KEY` | ✔ |
| NWK security (AAD = NWK header ‖ Aux header, level `0x2D` trong nonce) | ✔ MIC pass 100 % |
| Gửi text PC → USB → Zigbee → z2m | ✔ cả 2 chip |
| USB identity `1209:cc31`, tên `TI CC2531 Zigbee 1209`, serial = IEEE | ✔ |
| z2m hiện model/tên (`CC2531_UART`) + MQTT `text` | ✘ **xem `PLAN.md` mục 3–4** |
| Sleepy poll keepalive, TX retry, key exchange đúng thứ tự | ✔ |

Chi tiết từng bước, số đo, các ngõ cụt: **`HANDOFF.md`**.

## 5. Ghi chú vận hành

* `usb-1234_5678` (VID cũ) không còn dùng; mọi thứ giờ là `1209:cc31`.
* Sau `cc_flash.py verify`, chip bị **halt**: gửi `S` (resume) hoặc reset lại,
  nếu không `report()` trả lỗi CCM (`TX 01xx`).
* Đừng dùng tên by-id cố định trong script nếu cắm nhiều chip — mỗi con một
  serial, hoặc dùng thẳng `/dev/ttyACM*`.
* Firmware giữ nguyên `usb_cdc.c` gốc (chỉ đổi VID/PID + thêm string descriptor).
