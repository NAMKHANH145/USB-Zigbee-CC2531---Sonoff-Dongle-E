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
| `cc2531-node/chip2-debug/` | **đồ nghề chẩn đoán con chip #2** (`probe.py`, `hold_levels.py`, `slowpico/`, `results/`) |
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
| Chip #2 (`0451:16a8`) nạp được firmware của ta | ✘ **xem §6** (đường debug CC `DC`/`DD` chưa tới chân IC) |

Chi tiết từng bước, số đo, các ngõ cụt: **`HANDOFF.md`**.

## 5. Ghi chú vận hành

* `usb-1234_5678` (VID cũ) không còn dùng; mọi thứ giờ là `1209:cc31`.
* Sau `cc_flash.py verify`, chip bị **halt**: gửi `S` (resume) hoặc reset lại,
  nếu không `report()` trả lỗi CCM (`TX 01xx`).
* Đừng dùng tên by-id cố định trong script nếu cắm nhiều chip — mỗi con một
  serial, hoặc dùng thẳng `/dev/ttyACM*`.
* Firmware giữ nguyên `usb_cdc.c` gốc (chỉ đổi VID/PID + thêm string descriptor).

## 6. Con chip #2 (dongle cũ) — đang bị chặn ở đường debug

Con thứ 3 trong lab **không nạp được** vì CC-Debug không vào được; mọi thứ khác
của nó vẫn tốt. Hồ sơ: `cc2531-node/chip2-debug/README.md`, số đo:
`cc2531-node/chip2-debug/results/`.

| | |
|---|---|
| USB | `0451:16a8`, iProduct `TI CC2531 USB CDC`, bcdDevice `0.09` |
| IEEE / serial | `00:12:4b:00:1c:d4:f3:0a` / `__0X00124B001CD4F30A` |
| Firmware đang chạy | **TI USB CDC demo** (CDC-ACM, EP `0x82` int / `0x84` bulk in / `0x04` bulk out) |
| Triệu chứng | `I`/`RAWID`/`RAWSTAT` → *không một byte trả lời*; `identify` = `ERR identify` |

### 6.1 Đã loại trừ bằng số đo (đừng thử lại)

| Giả thuyết | Cách kiểm | Kết quả |
|---|---|---|
| Tốc độ xung DC quá nhanh (tụ/RC trên board) | `probe.py --slow 5/10/20`, `RST2` nửa xung **100 µs → 5 ms** | ✘ vẫn im lặng ⇒ **không phải timing** |
| RESET không tới chip | gửi `I`, poll `lsusb -d 0451:16a8` mỗi 4 ms | ✔ RESET **thông** (USB rớt rồi hiện lại) |
| Chip bị Debug Lock | đặc tả CC2531: lock chỉ chặn đọc flash, `GET_CHIP_ID` vẫn trả lời | ✘ không phải lock (không có byte nào) |
| Là ZNP (dùng được với z2m) | `SYS_PING`/`SYS_VERSION` @ 115200/38400/57600/9600 | ✘ không phản hồi |
| Là SmartRF Packet Sniffer | descriptor: CDC chuẩn, **không** có interface class `0xFF` | ✘ không dùng được với `whsniff` |
| Nạp qua USB (SBL) | CC2531 không có ROM bootloader; SBL chạy trên UART0, firmware này không bridge | ✘ |
| Dây đứt (theo VOM) | đo thông mạch Pico ↔ pad header | ✔ thông 100 % |

⇒ Còn lại **chỉ có thể** là: `DC` (`P2_2`) hoặc `DD` (`P2_1`) **không tới chân IC**
(pad header ↔ chân QFN có vấn đề), hoặc header hàn ngược chiều.

### 6.2 Năm phương án cứu (không hàn chân IC)

**Cách 1 — cấp nguồn ngoài, cách ly khối USB (ưu tiên số 1, không cần hàn)**
1. Rút cáp USB của CC2531 ra khỏi máy tính.
2. Nối `3V3(OUT)` (**pin 36**) của Pico → **pin 2 (VDD)** header 2×5 (ngay cạnh pin 1 GND). Giữ nguyên GND/DC/DD/RESET.
3. `cd cc2531-node/chip2-debug && python3 probe.py --slow 20`

*Đạt khi:* LED trên board sáng và `probe.py` trả `ID B5 REV … IEEE 00124B001CD4F30A`.

**Cách 2 — chấm dây vào lỗ test-pad mặt dưới (bỏ qua header bị oxy hoá)**
1. Lật mặt dưới board: hàng lỗ đồng tròn không nhựa là test-pad nối thẳng vào
   `RESET`, `DC` (P2_2), `DD` (P2_1), `VDD`, `GND` **trước khi** lên header.
2. Giữ GND + RESET trên header; rút 2 dây `DC` (GP11) và `DD` (GP12) khỏi Pico.
3. Tì đầu dây vào 2 lỗ tương ứng ở mặt dưới, chạy `probe.py --slow 20`; nếu không
   được thì **đổi chéo** 2 lỗ.

*Đạt khi:* ra `ID B5` ngay lúc đầu dây tì đúng cặp lỗ.

**Cách 3 — dùng chính Pico làm đầu dò số (thay VOM)**
1. `GP13` = `INPUT_PULLDOWN`, `GP11` (DC) nhấp nháy **1 Hz**.
2. Một dây từ `GP13` chạm lần lượt từng lỗ test-pad / từng chân header.
3. Xem terminal: cần thấy `PROBE_IN=1` **đồng bộ** với `DC_OUT=1`.

*Đạt khi:* tìm ra đúng lỗ của đường DC (rồi làm Cách 2 với lỗ đó).

**Cách 4 — đảo giắc 2×5 180° (lô dongle hàn ngược header)**
Rút giắc 2×5, xoay 180°, cắm lại — **tuyệt đối không nối 3V3** trong lúc thử
(tránh chạm ngược nguồn) — chạy lại `probe.py`.
*Đạt khi:* USB của chip tụt lúc Pico kéo RESET **và** đọc được `ID B5`.

**Cách 5 — chấm lại thiếc (để dành khi có mỏ hàn + VOM)**
Đo thông mạch header ↔ test-pad mặt dưới, đo áp theo timeline
`hold_levels.py` (pha 1: DC = 3.3 V; pha 2: DC = 0 V). Chân nào nứt thiếc ngầm
thì chấm lại, hoặc hàn dây dupont vào **lỗ test-pad to** ở mặt dưới.
*Đạt khi:* `cc_flash.py info` đọc đủ ID/REV/IEEE.

### 6.3 Cần ảnh chụp để chỉ đúng lỗ

Chụp cận cảnh **mặt dưới (khu vực lỗ debug)** và **quanh header 2×5** rồi đưa
vào phiên sau — nhìn đường mạch in là chỉ được chính xác lỗ nào `DC`, lỗ nào
`DD`, khỏi dò mò.

### 6.4 Nạp Pico không cần giữ nút BOOTSEL

```bash
cd cc2531-node/chip2-debug/slowpico && ./build.sh
arduino-cli upload -p "$(readlink -f /dev/serial/by-id/usb-Raspberry_Pi_Pico*-if00)" \
  --fqbn rp2040:rp2040:rpipico --input-dir build
```
Pico tự vào bootloader bằng 1200-bps touch rồi tự chạy lại (đã dùng thật).
Số `/dev/ttyACM*` **đổi mỗi lần chip CC2531 reset** → luôn tìm cổng bằng
`/dev/serial/by-id/usb-Raspberry_Pi_Pico*` (các script trong `chip2-debug/` tự tìm).
