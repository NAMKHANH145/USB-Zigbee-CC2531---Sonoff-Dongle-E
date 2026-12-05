# CC2531 node firmware — hướng dẫn đầy đủ

Firmware C tự build cho **TI CC2531 (128 KB)**: biến một CC2531 thành thiết bị
Zigbee cuối (sleepy end device) nói chuyện với coordinator EmberZNet (Sonoff
Dongle-E) và chuyển mỗi byte nhận qua USB CDC thành một ZCL Report.

```
PC ──USB CDC (/dev/ttyACM*)──► CC2531 ──Zigbee 3.0, PAN 0x1A63, ch11──►
Sonoff Dongle-E (EmberZNet 8.0.3) ──EZSP/USB──► zigbee2mqtt ──MQTT──► PC
```

**Trạng thái 05/12/2026:** chuỗi trên chạy thông trên **2 chip CC2531** trong lab,
ảnh phát hành `app-128k-assoc/build/firmware.hex` (92 404 B) đã `verify` OK trên
cả hai. Không dùng IAR, không cần Windows, không cần CC Debugger thật — chỉ cần
Raspberry Pi Pico làm mạch nạp.

---

## 1. Phần cứng và công cụ

| Thành phần | Vai trò | Nhận dạng |
|---|---|---|
| CC2531 #1 | node Zigbee | IEEE `00:12:4b:00:0f:eb:81:c6`, USB `1209:cc31`, serial `00124B000FEB81C6` |
| CC2531 #3 | node Zigbee | IEEE `00:12:4b:00:09:f0:bd:63`, USB `1209:cc31`, serial `00124B0009F0BD63` |
| Raspberry Pi Pico (RP2040) | mạch nạp CC Debugger bit-bang | `2e8a:000a`, trả lời `PONG PICO_CCDBG 1` |
| Sonoff Zigbee 3.0 Dongle Plus V2 (EFR32MG21) | coordinator | `10c4:ea60`, `/dev/ttyUSB0`, EmberZNet 8.0.3.0 build 581, EZSP 16 |

Công cụ trong repo:

```
app-128k-assoc/       firmware (C, LLVM cho MCS51)
pico-flasher/         sketch RP2040 + cc_flash.py (nạp/verify/erase qua /dev/ttyACM0)
llvm-toolchain/       clang cho MCS51 (prebuilt, ~335 MB)     ── không đưa lên git
llvm-src/             nguồn LLVM thu gọn bằng sparse-checkout  ── không đưa lên git
stack/                harness build (firmware.py, profile, tests) ── không đưa lên git
```

---

## 2. Bản đồ mã nguồn

| File | Nội dung |
|---|---|
| `src/main.c` | toàn bộ logic: boot, MAC association, keepalive poll, NWK security, report(), telemetry, (tuỳ chọn) trả lời ZDO |
| `src/usb_cdc.c` | driver USB CDC-ACM: descriptor, EP0 control, bulk OUT→RX buffer. **Đã ổn định, chỉ sửa descriptor khi cần** |
| `src/usb_tx.c` | kênh telemetry: bulk **IN** (EP2), in `TXF/FJ/AR/NS/...` ra `/dev/ttyACM*` |
| `src/stub.c` | ký hiệu rỗng để manifest build vừa (`zcl_sensor`) |
| `boards/cc2531_dongle.c` | mô tả board (clock, RF, LED) |
| `include/app_config.h`, `include/app_zcl.h` | hằng số cấu hình app / ZCL |

Biên dịch: `stack/tools/llvm/firmware.py` (Docker image `build-env:1`) — sinh
`firmware.elf`, `firmware.hex`, `receipt.json` và chạy **admission check**
(bank layout, stack demand ≤ 128 B, `AUDIT_OK`).

---

## 3. Kiến trúc hoạt động

### 3.1 Trình tự boot (`main()`)

1. **Clock**: `CLKCONCMD = 0x80` → chọn RC 32 kHz nội (module không có crystal
   32 kHz), giữ XOSC 32 MHz; chờ `CLKCONSTA` đổi. Không có bước này thì Sleep
   Timer đứng yên và mọi deadline radio hết hạn ngay (`RADIO_AUTOACK_TIME_ERROR`).
2. **Sequence number**: lấy mẫu `ST0/ST1/ST2` để `mac_seq`/`nwk_seq` khác nhau
   mỗi lần boot (parent loại frame trùng theo `(addr, seq)`).
3. **`nwk_counter = 0x0400`** — TC giữ counter cao nhất đã nhận cho mỗi IEEE.
4. **USB**: đọc IEEE từ info page → dựng **serial string descriptor** → `usb_cdc_init()`
   → chờ `SET_CONFIGURATION` (giới hạn ~60×25000 vòng poll, hết hạn vẫn boot tiếp
   nên board không cắm USB vẫn join được).
5. **Radio**: `mac_radio_init()` (channel 11, PAN 0x1A63, power F5, auto-ACK).
6. **Association** (tối đa 4 vòng, mỗi vòng quét nhiều biến thể frame):
   `probe_beacon()` → Association Request → chờ Association Response (auto-ACK
   phần cứng là bắt buộc, 864 µs) → nhận short address → `mac_radio_configure`.
7. **Poll** vài cửa sổ để nhận APS Transport Key (bỏ qua, vì đã có network key).
8. **Device Announce** (broadcast `0xFFFD`, capability `0x80` = sleepy).
9. **Request Key** (APS cmd `0x04`, keytype `0x04`) → poll → khi Transport Key
   tới thì gửi **Verify Key** (`0x07`) + **Confirm Key** (`0x08`).
10. **Vòng chính**: keepalive poll ~0.5 s + đọc byte từ USB → `report(byte)`.

### 3.2 Keepalive (vì sao cần)

Node khai báo `RxOnWhenIdle = 0`. Nếu không poll, parent **xoá child entry**
(EmberZNet: end-device timeout) và mọi report sau đó bị bỏ vì "unknown address"
— đúng hiện tượng từng gặp: radio `TX_DONE` nhưng coordinator không log gì.

`service_poll()` gửi **MAC Data Request** mỗi ~0.5 s; mỗi poll vừa giữ child vừa
kéo frame parent đang giữ hộ.

### 3.3 Đường phát dữ liệu

`report(byte)` dựng APS data frame + ZCL Report Attributes:

```
[APS] FC=0x00 | dstEP=1 | cluster=0x0402 | profile=0x0104 | srcEP=1 | apsCtr
[ZCL] 0x18 | tsn | 0x0A (Report Attributes) | attr 0x0000 | type 0x29 (int16) | value
value = 0x2000 | byte      ← đánh dấu để converter phía z2m nhận ra
```

rồi `send_secured()` bọc NWK security và gửi unicast tới coordinator.
Nếu MAC fail, vòng chính thử lại 2 lần nữa (trước đây mất byte vĩnh viễn).

---

## 4. Giao thức — các điểm đã kiểm chứng bằng số đo

### 4.1 MAC frame

| Trường | Giá trị | Ghi chú |
|---|---|---|
| FCF | `0x8861` unicast / `0x8841` broadcast | data, ACK request, **frame version 0** (version 1 từng bị lọc) |
| PAN | `0x1A63` | khớp `pan_id: 6755` của z2m |
| Địa chỉ | short/short, PAN compression | dst `0x0000` = coordinator |

### 4.2 NWK header + auxiliary security header

```
NWK: FC=0x0208 (data, proto 2, security) | dst | src | radius=1 | seq
AUX: secCtl=0x28 | frameCounter (LE) | ExtNonce = IEEE(8) | keySeq=0x00
MIC: 4 byte
```

**Điểm quyết định (đã từng làm mất toàn bộ report):** `a-data` của CCM* **không
phải** chỉ 8 byte NWK header, mà là

```
a-data = NWK header ‖ auxiliary security header
```

và **trong bản sao đó** (cũng như trong `nonce[12]`) Security Level phải là mức
thật **5 → `0x2D`**, trong khi byte trên sóng vẫn là `0x28`.

Bằng chứng: frame Link Status 45 B của chính Sonoff chỉ giải mã được với
`aad = 30 B` (NWK header 16 B vì có thêm 8 B source IEEE + aux 14 B đổi sang
`0x2D`) và `nonce` kết thúc bằng `0x2D`. Sau khi sửa, mọi frame của ta có MIC
đúng và z2m nhận ngay.

`nonce = ExtAddr(LE, 8) ‖ frameCounter(LE, 4) ‖ SecurityControl(1)` — counter
**LSB-first**; viết MSB-first làm MIC sai 100 %.

### 4.3 Telemetry (kênh USB IN)

Điều khiển bằng `TELEMETRY_LEVEL` trong `main.c`:

| Mức | Nội dung |
|---|---|
| `0` | im lặng |
| `1` (mặc định) | dòng vòng đời: `BOOT`, `AS`, `NS`, `CNT`, `ANN`, `REQKEY`, `VERIFY`, `CONFIRM`, `TX`, `ERR_NO_ASSOC` |
| `2` | thêm hex dump từng frame: `TXF` (frame phát đi), `FJ` (frame nhận), `AR` (frame trong cửa sổ association), `DG` (PHR/byte-count chẩn đoán), `RXO` (kết quả giải mã) |

Ý nghĩa các dòng hay dùng:

| Dòng | Nghĩa |
|---|---|
| `AS xxxx` | số attempt association của vòng vừa rồi |
| `NS <20 byte>` | `node_status[]`: `[13]` RX len, `[14]` short addr (2 B), `[17]` assoc status, `[0]` init, `[10]` CCM, `[12]` TX result |
| `TX 00xx` | gửi 1 byte: `00` = OK, `01` = lỗi CCM (thường do chip bị halt), `02` = MAC fail |
| `TXF <hex>` | frame đã seal — dùng để kiểm MIC độc lập bằng Python `AESCCM` |
| `FJ <hex>` | frame nhận được (đã lọc ACK) |

Kiểm MIC thủ công:

```python
from cryptography.hazmat.primitives.ciphers.aead import AESCCM
NWK = bytes.fromhex("01030507090b0d0f00020406080a0c0d")   # network key
h   = "<chuỗi hex sau TXF>"
b   = bytes.fromhex(h); nwk = b[9:]
aux = nwk[8:22]; ctr = int.from_bytes(aux[1:5], "little"); src = aux[5:13]
aad = nwk[0:8] + b"\x2d" + aux[1:14]
pt  = AESCCM(NWK, tag_length=4).decrypt(src + ctr.to_bytes(4, "little") + b"\x2d",
                                        nwk[22:-4], nwk[-4:], aad)
print(pt.hex())
```

### 4.4 Trao đổi khoá (Zigbee 3.0)

| Bước | Frame | Ghi chú |
|---|---|---|
| Node → TC | `APS Request Key` cmd `0x04`, keytype `0x04` | sau Device Announce |
| TC → node | `APS Transport Key` (~71 B, không giải mã được vì bọc TCLK) | chứng minh TC đã nhận node |
| Node → TC | `Verify Key` `0x07` + `Confirm Key` `0x08` | gửi **khi** Transport Key tới, không phải trước |

Nếu gửi Verify quá sớm, TC log
`ezspZigbeeKeyEstablishmentHandler: status=TC_REQUESTER_VERIFY_KEY_TIMEOUT`.

### 4.5 USB identity

| Trường | Giá trị | Lý do |
|---|---|---|
| VID:PID | `1209:CC31` | `0x1209` là VID mã nguồn mở của **pid.codes**; `CC31` = CC2531 |
| iManufacturer | `opencode` | |
| iProduct | `TI CC2531 Zigbee 1209` | giống nhau cho mọi board |
| iSerial | 16 hex từ IEEE | khác nhau → `/dev/serial/by-id` không trùng |
| bcdDevice | `0x0100` | hai byte này từng bị đặt lệch làm host đọc sai index |

---

## 5. Build

```bash
cd cc2531-node

# Ảnh phát hành (TELEMETRY_LEVEL 1)
docker run --rm -e PYTHONPATH=/pydeps \
  -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
  -v "$PWD":/work -v /tmp/pydeps:/pydeps -v "$HOME/miniconda3:$HOME/miniconda3" \
  -w /work/stack build-env:1 "$HOME/miniconda3/bin/python3" tools/llvm/firmware.py \
  --tools ../llvm-toolchain/bin --llvm-src ../llvm-src \
  --output /work/app-128k-assoc/build --board external --image join --variant app \
  --app ../app-128k-assoc
```

Yêu cầu: `pyelftools` trong `/tmp/pydeps`; `llvm-src` phải **đúng commit pinned**
(`stack/tools/llvm/toolchain.json`) và `git status` sạch — nếu không, `firmware.py`
từ chối build ("requires the exact clean pinned ... revision"). Bản dọn dẹp dùng
sparse-checkout chỉ giữ `llvm/lib/Target/MCS51`, `llvm/test/CodeGen/8051`,
`llvm/include`, `llvm/cmake` nên vẫn build **byte-identical**.

Ảnh muốn xem hex dump: sửa `#define TELEMETRY_LEVEL 1` → `2` rồi build lại.

---

## 6. Nạp chip

```bash
cd cc2531-node
python3 pico-flasher/cc_flash.py --port /dev/ttyACM0 info                # đọc ID/IEEE
python3 pico-flasher/cc_flash.py --port /dev/ttyACM0 flash  app-128k-assoc/build/firmware.hex
python3 pico-flasher/cc_flash.py --port /dev/ttyACM0 verify app-128k-assoc/build/firmware.hex
```

`flash` tự `erase` → ghi từng chunk 2 KB → đọc lại verify → `S` (resume).
`verify` **không** resume: chip ở trạng thái halt, phải gửi `S` hoặc reset trước
khi test (nếu không `report()` trả `TX 01xx`).

Chi tiết dây nối, giao thức và lỗi thường gặp: `pico-flasher/README.md`.

---

## 7. Chạy và kiểm chứng

```bash
cd ..                                     # thư mục dự án
./start.sh                                # z2m + mosquitto
docker exec zigbee-mosquitto mosquitto_pub -h localhost \
  -t zigbee2mqtt/bridge/request/permit_join -m '{"value":true,"time":254}'
# reset node (rút/cắm USB, hoặc Pico: I → D → S), chờ ~40 s

printf 'HELLO' > /dev/ttyACM1             # hoặc /dev/ttyACM2
docker logs --since 20s zigbee2mqtt 2>&1 | sed 's/\x1b\[[0-9;]*m//g' \
  | grep -E "Received Zigbee message|senderShortId"
```

Kỳ vọng: `Received Zigbee message from '0x00124b000feb81c6', type 'attributeReport',
cluster 'msTemperatureMeasurement'` (hoặc `ezspIncomingMessageHandler: type=UNICAST`
ở mức debug), `senderShortId` đúng node vừa gửi.

---

## 8. Xử lý sự cố

| Triệu chứng | Nguyên nhân | Cách kiểm tra / sửa |
|---|---|---|
| `TX 01xx` (lỗi CCM) | chip bị halt sau `verify`, hoặc AES engine chưa được khởi tạo lại | gửi `S`/reset; kiểm tra `DMA1CFG` chỉ được clear 1 lần lúc boot |
| `TX 02xx` (MAC fail) | kênh bận, vừa gửi broadcast xong | firmware đã thử lại 2 lần; chờ 0.6 s giữa các byte |
| `ERR_NO_ASSOC` | chưa association xong, `local_address` còn `0x1234` | xem `AS`/`NS`, chờ ~40 s sau reset |
| Radio `TX_DONE` nhưng z2m không thấy | (đã sửa) a-data thiếu aux header / counter MSB-first | kiểm MIC bằng script ở §4.3 |
| z2m log `Data is from unknown device` | z2m mất entry của thiết bị (hoặc chưa từng có) | `bridge/request/device/remove` + rejoin; hoặc nạp entry vào `database.db` |
| `/dev/serial/by-id` trùng tên | firmware cũ `1234:5678` | dùng bản mới (`1209:cc31` + serial = IEEE) |
| `ERR identify` từ Pico | chỉ thông GND+RESET, không thông DD/DC (hoặc đảo 2 dây) | xem `pico-flasher/README.md` §Lỗi |

---

## 9. Giới hạn đã biết / việc còn lại

Xem `../PLAN.md`. Tóm tắt:

1. **Verify/Confirm Key**: đã gửi đúng thời điểm trong code nhưng chưa quan sát
   được hiệu ứng (TC không gửi Transport Key mới trong các lần đo cuối).
2. **ZDO Interview**: code đầy đủ nhưng đang tắt (`ZDO_INTERVIEW 0`) vì giải mã
   trong cửa sổ poll làm hỏng AES cho lần mã hoá sau → z2m để thiết bị là `Unknown`.
   Hệ quả: chưa có MQTT `text` qua converter (cần `modelId`).
3. **`nwk_counter` không lưu flash** (rủi ro brick với API flash hiện tại); hiện
   chấp nhận được vì node luôn re-associate khi boot.
4. **Chip CC2531 #2** (nạp firmware không thoát được) chưa debug.

---

# Phần B — Nhật ký kỹ thuật (giữ nguyên lịch sử)

> Toàn bộ số đo, thí nghiệm và ngõ cụt từ lúc bắt đầu. Các tham chiếu tới
> `app-128k`, `app-128k-rx`, `app-coord`, `app-uart`, `app-zigbee-uart`,
> `build-*` chỉ còn giá trị lịch sử — những thư mục đó đã được xoá.

> Cập nhật lần cuối: 2026-12-03. Mọi số liệu dưới đây đo trên máy lab, không phải ước lượng.

---

## 1. Thiết bị đang dùng

| Thiết bị | Nhận dạng USB | Cổng | Ghi chú |
|---|---|---|---|
| Pico RP2040 (flasher) | `2e8a:000a` | `/dev/ttyACM*` | Trả lời `PONG PICO_CCDBG 1` |
| CC2531 #1 | không enum | — | **F128**, đang nối dây debug với Pico, flash trắng |
| CC2531 #2 | `0451:16a8` "TI CC2531 USB CDC" | `/dev/ttyACM*` | **F256**, chạy firmware CDC demo của TI, **không trả lời ZNP** |
| CC2531 #3 | `0451:16ae` "CC2531 USB Dongle" | không có tty | **TI USB bootloader**, chờ nạp, app trống |
| Sonoff Dongle-E | `10c4:ea60` CP210x | `/dev/ttyUSB*` | EZSP 13 / EmberZNet 7.4.4 |

Cổng thay đổi mỗi lần cắm lại. **Luôn xác định cổng Pico bằng `P`, đừng đoán theo số:**

```bash
python3 - <<'EOF'
import serial
for p in ("/dev/ttyACM0","/dev/ttyACM1"):
    try:
        s=serial.Serial(p,115200,timeout=2); s.write(b"P\n")
        print(p, s.read(64))
    except Exception as e: print(p, e)
EOF
```

---

## 2. Ba thông số quyết định chip có chạy được hay không

Đọc bằng lệnh `I` (và `X` để xem thanh ghi thô):

| Thanh ghi | Ý nghĩa | Giá trị hợp lệ |
|---|---|---|
| `0x624A` CHIPID | `0xA5` = CC2530, `0xB5` = CC2531 | firmware `fix1` nhận cả hai |
| `0x6276` CHIPINFO0 | nibble cao = dung lượng | `0x44` = 256 KB, `0x3C` = 128 KB |
| `0x6277` CHIPINFO1 | `& 7` = SRAM | `7` = 8 KB |

Firmware hiện tại **chỉ chạy trên chip 256 KB**. Chip 128 KB không đủ chỗ (xem mục 8).

Kiểm tra nhanh:

```
I        -> ID B5 REV 24 FLASH_KB 256 IEEE ... LOCKED 0
X 6276   -> MEM 6276 44
```

---

## 3. Flasher Pico

### 3.1 Nối dây (chỉ 4 dây, KHÔNG nối VCC)

| Header CC2531 (2×5) | Pico | Chân vật lý Pico |
|---|---|---|
| pin 1 GND | GND | 8 (hoặc 13/18) |
| pin 3 DC | **GP11** | 15 |
| pin 4 DD | **GP12** | 16 |
| pin 7 RESET | **GP10** | 14 |

Đây là bộ chân **sketch hiện tại** dùng (`sketch.ino`: `PIN_RESET 10`, `PIN_DC 11`, `PIN_DD 12`).
Bản README cũ ghi GP2/GP3/GP4 — đã lỗi thời, đừng dùng. Nếu `I` báo lỗi thì đảo DC ↔ DD (GP11 ↔ GP12).

CC2531 tự lấy nguồn từ USB, không nối VCC.

### 3.2 Nạp sketch vào Pico

```bash
cd pico-flasher
arduino-cli compile --fqbn rp2040:rp2040:rpipico sketch
arduino-cli upload  -p /dev/ttyACM1 --fqbn rp2040:rp2040:rpipico sketch
```

`arduino-cli upload` tự làm 1200 bps touch để vào BOOTSEL — **không cần giữ nút BOOTSEL**.
Cách thủ công: giữ BOOTSEL → cắm USB → copy `sketch/build/*.uf2` vào ổ `RPI-RP2`.

### 3.3 Giao thức serial (115200 8N1, mỗi lệnh 1 dòng)

| Lệnh | Việc |
|---|---|
| `P` | ping → `PONG PICO_CCDBG 1` |
| `I` | reset + identify → `ID <id> REV <rev> FLASH_KB <kb> IEEE <8B> LOCKED <0/1>` |
| `X <addr>` | đọc thanh ghi XDATA thô, vd `X 6276` |
| `Z <KB>` | **ép** dung lượng flash trong RAM (chỉ để thử nghiệm) |
| `E` | xoá toàn bộ flash |
| `W <addr> <len> <hex>` | ghi (tối đa 2048 B/lệnh) |
| `R <addr> <len>` | đọc (tối đa 2048 B/lệnh) |
| `S` | resume CPU |

`Z` đặt `writableFlashSize = KB*1024 - 16` và bỏ qua bước unlock page. Dùng để kiểm tra chip thật 128K hay 256K:

```
Z 100          -> FLASH_SET 256 KB, writable 0x3FFF0
W 1F000 10 ... -> OK            (bank 3, trong 128 KB)
W 20000 800 ...-> ERR write     (bank 4, ngoài 128 KB  → chip thật 128K)
```

---

## 4. Build firmware

Toolchain prebuilt cần **glibc 2.38**, máy host chỉ có 2.35 → **phải build trong Docker**.

### 4.1 Chuẩn bị (làm 1 lần)

```bash
# image có git + make
docker run --name builder ubuntu:24.04 sh -c \
  'apt-get update -qq && apt-get install -y -qq git make'
docker commit builder build-env:1 && docker rm builder

# pyelftools cho python của miniconda (mount vào container)
mkdir -p /tmp/pydeps
docker run --rm -v /tmp/pydeps:/pydeps -v /home/namkhanh/miniconda3:/home/namkhanh/miniconda3 \
  build-env:1 /home/namkhanh/miniconda3/bin/python3 -m pip install -q --target /pydeps pyelftools
```

### 4.2 Lệnh build

```bash
cd "USB Zigbee CC2531/cc2531-node"
docker run --rm -e PYTHONPATH=/pydeps \
  -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
  -v "$PWD":/work -v /tmp/pydeps:/pydeps \
  -v /home/namkhanh/miniconda3:/home/namkhanh/miniconda3 \
  -w /work/stack build-env:1 \
  /home/namkhanh/miniconda3/bin/python3 tools/llvm/firmware.py \
  --tools ../llvm-toolchain/bin --llvm-src ../llvm-src \
  --output /work/build-xxx --board external --image join --variant app \
  --app ../app-zigbee-uart
```

Kết quả: `build-xxx/<hash>/firmware.hex` + `receipt.json`, kết thúc bằng `AUDIT_OK` và `"status": "PASS"`.

`-e GIT_CONFIG_*` là bắt buộc: container chạy root nên git từ chối repo của user (dubious ownership).
`PYTHONPATH=/pydeps` là bắt buộc: `build.sh` cần `elftools`.

### 4.3 Artifact hiện có

| File | Nội dung | Kích thước | SHA256 (12 đầu) |
|---|---|---|---|
| `build-cdc-final/firmware_128k_nwksec.hex` | **128 KB, NWK security đúng (`0x0108`)** | 27 439 B | `3f5fb2f37ca0` |
| `build-cdc-final/firmware_128k_quiesce.hex` | bản cũ, NWK FC sai (`0x0208`) | 27 439 B | `612df4624bd3` |
| `build-cdc-final/firmware_cc2531_fix1.hex` | **bản dùng được**, nhận CHIPID `0xB5` | 181 835 B | `3366b2df77d5` |
| `build-cdc-final/firmware_p10.hex` | bản cũ, chỉ nhận `0xA5` | 181 895 B | `38735251c6e6` |
| `build-cdc-final/firmware_p06.hex` / `p07.hex` | như p10, đổi chân pull-up USB | 181 895 B | `303430c97a5b` / `c1488483921c` |
| `build-cdc-final/firmware_uart.hex` | bản UART (dự phòng) | 181 729 B | `3fdd2b1e8515` |

`fix1` khác `p10` ở 7 chỗ kiểm tra chip ID: `flash.c`, `flash_exec.c`, `mac_time.c`,
`radio_tx.c`, `radio_rx.c`, `radio_autoack.c`, `radio_noise.c` — nhận cả `0xA5` (CC2530) và `0xB5` (CC2531).

**Không dùng p10/p06/p07 trên CC2531**: chúng sẽ fault ngay trong driver radio.

### 4.4 Bản đồ bank (fix1)

| Bank | Dùng | Trống |
|---|---|---|
| 0 | 21 378 | 11 390 |
| 1 | 32 081 | 687 |
| 2 | 32 233 | 535 |
| 3 | 31 828 | 940 |
| 4 | 31 450 | 1 318 |
| 5 | 20 180 | 12 588 |
| 6 | 0 | 32 768 |
| 7 | 12 685 | 13 939 |

---

## 5. Nạp firmware vào CC2531

```bash
cd cc2531-node/pico-flasher
python3 cc_flash.py --port /dev/ttyACM1 info      # phải thấy FLASH_KB 256
python3 cc_flash.py --port /dev/ttyACM1 flash ../build-cdc-final/firmware_cc2531_fix1.hex
```

`cc_flash.py` tự: ping → identify → erase (8 s) → 92 lệnh `W` 2048 B → verify từng đoạn → resume.

Sau khi nạp, **rút dongle khỏi USB rồi cắm lại**, kiểm tra:

```bash
lsusb | grep 1234:5678          # VID/PID của firmware CDC
ls /dev/serial/by-id/           # cổng mới
```

Không enum → thử `firmware_p06` rồi `firmware_p07` (khác chân pull-up USB: P1.0 / P0.6 / P0.7).

### Xoá trắng một chip bất kỳ

Nối 4 dây vào chip đó rồi:

```bash
python3 cc_flash.py --port <pico> erase
```

Hoặc gửi `E` trực tiếp. Xoá xong chip sẽ **không enum** cho tới khi nạp lại firmware.

---

## 6. Đường dữ liệu trong firmware

```
PC ghi text vào CDC bulk OUT (EP3)
  → usb_cdc.c ring đệm
  → zcl_uart.c: mỗi byte thành ZCL attribute 0x0402 (temperature) = 0x2000 | byte
  → Sonoff nhận report → z2m → MQTT
```

- VID/PID: `0x1234:0x5678`
- Manufacturer: `opencode`, Model: `CC2531_UART`
- Cluster 0x0402, giá trị thô `0x2000 + ASCII` → z2m hiển thị `~81.92 … 82.87 °C`
- Script PC: `pc/uart_text.py` (`send "hello"`, `rx`, `--selftest`)

**Chưa có external converter cho z2m.** z2m sẽ thấy thiết bị "unsupported" và không decode
cluster 0x0402 thành `temperature`. Cần thêm file converter khớp `manufacturerName: opencode`,
`modelID: CC2531_UART` trước khi test `uart_text.py rx`.

---

## 7. Zigbee2MQTT

| Thành phần | Giá trị |
|---|---|
| Broker | `zigbee-mosquitto`, `172.18.0.2:1883`, mở `localhost:1883` |
| z2m | `koenkk/zigbee2mqtt:latest` (2.14.3), UI `http://localhost:8080` |
| Data dir | `../data-sonoff/` |
| Coordinator | `0x901f09fffe66d1b3`, EmberZNet 7.4.4, EZSP 13 |
| Kênh / PAN | 11 / `0x1A62`, ext PAN `dddddddddddddddd` |
| Network key | xem `../data-sonoff/coordinator_backup.json` |
| `permit_join` | `true` |

```bash
cd "USB Zigbee CC2531"
./start.sh            # Sonoff (mặc định)
./start.sh cc2531     # CC2531 — LƯU Ý: script đang trỏ /dev/ttyACM0, phải sửa thành by-id thật
./stop.sh
```

`./start.sh cc2531` hiện **chưa dùng được**: nó hard-code `/dev/ttyACM0` (thường là Pico) và
`configuration-cc2531.yaml` còn `version: 4` trong khi z2m 2.14.3 cần `version: 5`.

z2m mất kết nối khi dongle đổi cổng (`ttyUSB0 → ttyUSB1`) là bình thường — chạy lại `./start.sh`.

---

## 8. Bản 128 KB — khảo sát và kế hoạch

### 8.1 Vì sao không vừa

Bản `fix1` dùng 181 835 B trên 8 bank. Chip 128 KB chỉ có bank 0–3 = 131 056 B (trừ 16 B lock bits).
Cần bỏ **50 839 B**. Bank 1–3 đã kín (535–940 B trống) nên không nhồi được, phải cắt code.

### 8.2 Danh sách cắt (số đo từ map file)

| Bỏ / thay | Module (byte) |
|---|---|
| BDB join | `bdb_join.o` 15 578 + `bdb_join_init.o` 1 776 |
| Orchestrator demo | `join_smoke.o` 8 003 |
| Join cổ điển | `mac_join.o` 8 547 + `mac_association.o` 2 525 |
| Quét kênh + chọn parent | `mac_scan.o` 6 508 + `nwk_candidates.o` 2 473 + `nwk_parent.o` 1 202 |
| ZDO | `zdo_runtime.o` 7 414 + `zdo_srv.o` 2 186 + `zdo_node.o` 1 431 |
| App cảm biến đầy đủ | `zcl_sensor.o` 9 722 → app tối giản ~2 000 |
| **Tổng** | **bỏ 67 365, thêm ~2 000 → còn ~116 400 B** |

Kết luận: **về dung lượng là làm được**, dư ~14 KB.

### 8.3 Chặn kỹ thuật thật sự

`stack/include/security_keys.h` ghi rõ: *"No key-export … or NV bypass API"* — stack **cố tình
không cho nạp network key trực tiếp**. Firmware "mạng cố định" (không join) cần một trong hai:

- **A.** thêm `security_keys_install_network_key()` (~50 dòng) — nhanh, phá tính "no bypass";
- **B.** giả lập frame NWK-Key Transport của coordinator, đẩy vào `security_keys_receive`
  (TC key `ZigBeeAlliance09` đã là mặc định) — sạch nhưng dễ sai crypto.

### 8.4 Rủi ro chưa kiểm chứng

Coordinator EmberZNet có chấp nhận frame từ thiết bị **chưa từng associate** hay không.
Nếu bị drop thì phải quay lại làm join tối giản (đắt hơn nhiều). Chỉ biết sau khi nạp thử.

---

## 9. Đọc node_status đúng cách (quan trọng)

Hai lỗi công cụ đã làm mất rất nhiều thời gian; đừng lặp lại:

### 9.1 `I` reset chip — mọi lần đọc phải `I` trước

`ccdbg_identifyChip()` gọi `ccdbg_reset()` (ccdbg.c:231). Nghĩa là mỗi lệnh `I` vừa
reset vừa halt CPU. Đọc `X` khi chip **đang chạy** trả toàn `0x00` — không phải vì
firmware chết, mà vì debug interface không đọc được XDATA của core đang chạy.

Quy trình đúng để lấy một snapshot:

```
I            # reset + halt
D            # clear debug DMA_PAUSE (xem 9.2)
S            # resume
<chờ 2-3 s>  # main() chạy tới chỗ cần đo
I            # reset + halt lại, rồi đọc
X AE5 ...    # 20 byte node_status
```

Đọc ngay sau `S` mà không `I` lại → toàn 0. Đây chính là "hiện tượng không ổn định"
ghi trong handoff cũ.

### 9.2 `DMA_PAUSE` phải clear, nếu không AES treo

`aes.h` yêu cầu: *"Before ANY DMA register access, independently establish clear
debug DMA_PAUSE or no debug session."* Debug config bit 2 = `DMA_PAUSED`.

Đường **flash** có clear (`ccdbg.c:552-557`, đọc `26` → ghi `22`). Đường `I`/`S`
thì **không**, nên chip chạy dưới debugger với DMA bị pause → AES engine không bao
giờ báo hoàn thành.

Triệu chứng: `aes_fault = 9` (`AES_POLL_LIMIT`), `aes_used = 0`, `ccm = 5`
(`CCM_STAR_AES`). **Không phải** `AES_PENDING` như handoff cũ ghi.

Sketch đã thêm 2 lệnh:

| Lệnh | Việc |
|---|---|
| `C` | đọc debug config → `CONFIG 26` (bit 2 set) / `CONFIG 22` (đã clear) |
| `D` | clear `DMA_PAUSED` → `OK` |

### 9.3 Lỗi trong frame: NWK frame control

`main.c` từng ghi `0x0208` với comment "security enabled". Sai: bit 8 mới là
security, bit 9 là source route. `0x0208` = source route bật, security **tắt**,
trong khi frame lại có aux header CCM* → coordinator đọc aux như payload thường
và vứt frame. Đã sửa thành `0x0108`.

---

## 10. Lỗi thường gặp

| Hiện tượng | Nguyên nhân / xử lý |
|---|---|
| `Khong thay Pico` | sai cổng — thử `P` trên từng `/dev/ttyACM*` |
| `I` → `ERR identify` | sai dây DC/DD (đảo pin 3↔4), thiếu GND, hoặc chip bị lock |
| `W` → `ERR hex` | firmware Pico cũ (buffer 256 B). Nạp lại sketch mới (buf 2048) |
| `W` → `ERR write` | vượt `writableFlashSize` — chip 128 KB hoặc chưa `E` |
| Nạp xong không enum | sai chân pull-up USB → thử p06 / p07 |
| z2m `Adapter disconnected` | dongle đổi cổng, chạy lại `./start.sh` |
| z2m thấy thiết bị "unsupported" | thiếu external converter (mục 6) |

---

## 11. Kết quả điều tra 2026-12-03 (đọc trước khi làm tiếp)

### 11.1 Pre-install vào DB z2m: đã thử, không cứu được

z2m 2.x **không dùng `devices.yaml`** — file đó bị bỏ qua im lặng. DB thật là
`data-sonoff/database.db`, định dạng **ndjson** (mỗi dòng một JSON object).
Record đã thêm (backup ở `database.db.bak`):

```json
{"id":2,"type":"EndDevice","ieeeAddr":"0x00124b000feb81c6","nwkAddr":4660,
 "modelId":"CC2531_UART","interviewCompleted":true,"interviewState":"SUCCESSFUL", ...}
```

Sau khi thêm, z2m thấy device (`bridge/devices` liệt kê nó). Nhưng trigger frame:
**0 dòng log** về `0x1234`/`0x00124b`, 119 dòng toàn health/bridge. Xác nhận:
DB z2m chỉ là metadata, không tạo child entry trong EmberZNet.

### 11.2 Phát hiện lớn: node KHÔNG NGHE được gì

Đây là điều handoff cũ chưa biết. Test bằng app `app-128k-rx` (probe riêng):

- Node nghe 30 giây trên PAN 0x1A62 / kênh 11, trong khi coordinator phát
  broadcast định kỳ (source route discovery).
- Kết quả: **0 frame**. `mac_radio_receive` trả `MAC_RADIO_EMPTY` (3) mọi lần.

Nhưng RF front-end **sống**, đọc lúc halt-không-reset (`H`):

| Thanh ghi | Giá trị | Ý nghĩa |
|---|---|---|
| `0x618C` FREQCTRL | `0x00` | 2.405 GHz = kênh 11 ✓ |
| `0x6172/73` PAN node | `62 1A` | 0x1A62 ✓ |
| `0x6174/75` short node | `34 12` | 0x1234 ✓ |
| `0x6198` RSSI | `0xE1` | có năng lượng RF thật |
| `0x6199` RSSISTAT | `1` | RSSI hợp lệ |
| `0x61A7` RXFIFOCNT | 0→1→2 dao động | có byte vào FIFO |
| `0x6195` FSMSTAT1 | `0x00` | **RX_ACTIVE = 0** |
| `0x61A3` RXFIRST | `0x44` | pointer lạ (68 trong FIFO 128 B) |

Kết luận: cấu hình PAN/kênh/short **đúng**, có sóng, FIFO có byte — nhưng
`receive()` coi mọi thứ là runt và discard. Nghi `RXFIRST`/FIFO pointer không
nhất quán, hoặc frame bị filter loại trước khi thành head hợp lệ.

**Đừng làm join trước khi sửa được cái này.** Join cần nhận Association Response;
RX hỏng thì join chắc chắn thất bại, và ta sẽ lại đi sai hướng.

### 11.3 Hai lỗi công cụ mới đã sửa

- **Stack overflow**: `radio_autoack_frame_t` (~130 B) khai báo local trong `main()`
  làm tràn stack 8 KB → chip reset im lặng, XDATA toàn 0. Phải để **static XDATA**.
- **`receive()` trả EMPTY ngay** khi FIFO rỗng, nên vòng lặp 400 lần chỉ là vài
  mili-giây. Muốn nghe thật phải chèn delay giữa các lần gọi.

### 11.4 Lệnh mới trên Pico

| Lệnh | Việc |
|---|---|
| `H` | halt **không reset** — để đọc thanh ghi RF đang sống |
| `C` | đọc debug config (`CONFIG 26` = DMA_PAUSED set) |
| `D` | clear `DMA_PAUSED` |

---

## 12. Việc tiếp theo (đã thay bởi mục 13 — giữ lại để đối chiếu)

1. Sửa RX trước tiên. Mục 11.2 mô tả triệu chứng cũ; nguyên nhân đã được khoanh
   ở mục 13.2 (Sleep Timer không chạy), không phải `RXFIRST`/frame filter.
2. Khi RX thông: chạy lại probe, phải thấy broadcast của coordinator.
3. Nạp firmware vào CC2531 #2 (F256), rồi test cả 3 node.

---

## 13. Bàn giao + kế hoạch chi tiết cho agent tiếp theo (2026-12-03)

### 13.1 Bối cảnh — đọc kỹ trước khi sửa gì

**Luồng dữ liệu cần đạt (không đổi):** PC gõ text → USB CDC (EP3 bulk OUT) trên
CC2531 → đóng gói ZCL Report Attributes cluster `0x0402` → Zigbee → Sonoff
Dongle-E (coordinator duy nhất) → Zigbee2MQTT → MQTT. Association/clock/join
chỉ là hạ tầng để frame đi được, không làm thay đổi chiều của luồng text.

**Thiết bị:** 2×CC2531 F128 + 1×F256. Con F128 đang nối Pico có IEEE
`c681eb0f004b1200` (z2m: `0x00124b000feb81c6`), short `0x1234`, đang nạp
`build-cdc-final/firmware_128k_rxfix.hex`. Sonoff là coordinator: PAN `0x1A62`,
kênh 11, extended PAN `dddddddddddddddd`, network key
`01030507090b0d0f00020406080a0c0d`, short `0x0000`.

**Thư mục còn lại sau dọn rác** (~418 MB đã xoá): `stack/` (source thật, 10 file
đang sửa chưa commit), `app-128k/` (HEAD `4c4bafe`), `app-128k-rx/` (HEAD
`b4f164e`), `llvm-src/` + `llvm-toolchain/` (không tái tạo nhanh),
`pico-flasher/`, `build-cdc-final/`, `app-uart/` + `app-zigbee-uart/` (bản
tham chiếu). Các dir build cũ và rxfix đã bị xoá — **đừng tìm artifact ở đó**.

### 13.2 Bốn lỗi đã xác định (đo trên chip), và chỗ kẹt hiện tại

| Bug | Trạng thái | Bằng chứng |
|---|---|---|
| Sleep Timer chết: `ST0/ST1/ST2` (`0x95/96/97`) = 0 tuyệt đối; `CLKCONCMD = 0x00` (32 MHz XOSC + 32 kHz **crystal**, module không có thạch anh 32 kHz) | **ĐÃ SỬA** | Sau khi ghi `CLKCONCMD = 0x80` (OSC32K = RC nội bộ) và poll `CLKCONSTA == 0x80`: `clock_dbg[0]=0x80`, `[1]=0x80`, ST0/1/2 tăng đều ~32.7 kHz (`0x048181 → 0x068513 → 0x0B3339`). `guard=0`. |
| Handoff cũ nói `setting_address()` phải dùng base `0x6174` | **SAI — đã revert về `0x616A`** | SWRU191F Table 23-1: EXT_ADDR `0x616A–0x6171`, PAN_ID `0x6172–0x6173`, SHORT_ADDR `0x6174–0x6175`, còn `0x6176–0x617F` là temporary storage do **RF core tự ghi**. Bản "fix" ghi IEEE vào SHORT_ADDR và temp → `radio_autoack observe()` báo `STATE_CHANGED` (11) với `guard=5 index=10`, `0x617E` bị core ghi thành `0x06` → RX chết. Với base `0x616A` RX chạy: `rx_cnt=255`, frame 98 B, RSSI `0xDD`, CRC `0x88`. |
| App cũ dựng NWK FCF `0x0108` (bit 9 = multicast thay vì security) | **ĐÃ SỬA → `0x0208`** | `stack/include/nwk_frame.h`: `NWK_FLAG_SECURITY 0x0200`, `NWK_FLAG_MULTICAST 0x0100`. Với `0x0108` coordinator đọc auxiliary header như payload thường. |
| `nwk_counter` bắt đầu từ 0 | **ĐÃ SỬA** (tăng trước khi dựng frame) | Frame counter 0 là giá trị "chưa khởi tạo"; coordinator áp replay protection coi là cũ. |

### 13.3 Quy trình đọc trạng thái (bắt buộc)

```
P                 # tìm đúng cổng Pico: phải trả PONG PICO_CCDBG 1
I                 # reset + halt
D                 # clear debug DMA_PAUSE (không có → AES treo, aes_fault=9)
S                 # resume
<chờ 2-3 s>
I                 # reset + halt LẠI rồi mới đọc
X <addr> ...      # 20 byte node_status; địa chỉ lấy từ map file của build mới nhất
```

Đọc `X` lúc chip đang chạy → toàn `0x00` (lỗi công cụ, không phải firmware chết).
Lệnh `H` = halt **không reset** — dùng để đọc thanh ghi RF/clock đang sống.
`C` đọc debug config (`26` = DMA_PAUSED set, `22` = đã clear), `D` clear.

### 13.4 Các bước làm tiếp

**Bước 0 — Commit trước đã (mất fix là mất công).**
`stack/` có 10 file modified: `aes.c`, `ccm_star.c`, `flash.c`, `flash_exec.c`,
`mac_time.c`, `radio_autoack.c`, `radio_noise.c`, `radio_rx.c`, `radio_tx.c`,
`timebase.c`. Commit hết trước khi build/sửa tiếp.

**Bước 1 — Sửa clock cho Sleep Timer (chặn cứng duy nhất của RX).**
Trong `app-128k-rx/src/main.c`, ngay sau `CC2530_EXTERNAL_STARTUP()` (dòng ~211):
viết `MMIO_WRITE(SOC_CLKCONCMD, 0x80u)` (bit 7 `OSC32K=1` → dùng RC 32 kHz nội
bộ; giữ `OSC=0` = 32 MHz XOSC, TICKSPD/CLKSPD = 0), rồi poll `SOC_CLKCONSTA`
đến khi `== 0x80u` với vòng có giới hạn. Sau đó mới `mac_radio_init()` — lời gọi
`clock_select_init(XOSC32, ...)` bên trong sẽ thấy CMD/STA ổn định và trả OK mà
không ghi lại. `radio_autoack observe()` mask `clock & 0x47` nên bit 7 không bị
loại. Nếu RC 32 kHz vẫn không đếm, phương án dự phòng là đổi
`timebase_read_awake_ticks24()` sang Timer1/MAC Timer 2 theo
`stack/docs/MAC_TIME.md` (tốn code hơn, làm sau).

Build (Docker, lệnh đã dùng ở mục 4.2; thay `--app`/`--output`):

```bash
cd "USB Zigbee CC2531/cc2531-node"
docker run --rm -e PYTHONPATH=/pydeps \
  -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
  -v "$PWD":/work -v /tmp/pydeps:/pydeps \
  -v /home/namkhanh/miniconda3:/home/namkhanh/miniconda3 \
  -w /work/stack build-env:1 \
  /home/namkhanh/miniconda3/bin/python3 tools/llvm/firmware.py \
  --tools ../llvm-toolchain/bin --llvm-src ../llvm-src \
  --output /work/build-rxfix2 --board external --image join --variant app \
  --app ../app-128k-rx
```

Chép `build-rxfix2/<hash>/firmware.hex` → `build-cdc-final/firmware_128k_rxfix2.hex`,
ghi hash vào README. Nạp bằng `/home/namkhanh/miniconda3/bin/python3
pico-flasher/cc_flash.py --port <pico> flash ../build-cdc-final/firmware_128k_rxfix2.hex`.

**Bước 2 — Xác nhận RX thật trước khi làm tiếp.**
Dùng `H` rồi đọc `X 95`, `X 96`, `X 97` hai lần cách nhau ~1 s: giá trị phải **đổi**
(Sleep Timer đang chạy). `X C6` (CLKCONCMD) và `X 9E` (CLKCONSTA) phải `80`.
Chạy lại probe `RX_PROBE=1`: `node_status[13]` (rx_cnt) phải `> 0` và thấy header
broadcast của coordinator. Nếu vẫn 0, soát `0x61A3` RXFIRST, `0x61A7` RXFIFOCNT,
`0x6195` FSMSTAT1 — **dừng ở đây, không sang join**.

### 13.5 Kết quả đo được (B0–B3, 2026-12-03)

**B0** — commit `b67f0d5` (10 file `stack/`) + `1017101` (revert address base
về `0x616A`, thêm `radio_autoack_guard/_index/_value/_expect`).

**B1** — `app-128k-rx` có clock fix; build Docker `--output /work/build-rxfix2`
PASS; hex `build-cdc-final/firmware_128k_rxfix2.hex` nạp + verify OK.

**B2 — RX đã thông (bằng chứng trên chip):** `CLKCONCMD=0x80`,
`CLKCONSTA=0x80`, ST tăng ~32.7 kHz; probe `RX_PROBE=1` cho `rx_cnt=255`,
frame 45–98 B, RSSI `0xDD`, CRC `0x88`; `radio_autoack_guard=0`. Frame bắt
được là broadcast NWK bảo mật của coordinator: `41 88 be 62 1a ff ff 00 00
09 12 fc ff ...` → FCF `0x8841`, dst short `0xFFFF`, src `0x0000`, NWK FCF
`0x1209` (secured, dst `0xFFFC`).

**Crypto đã đúng:** đọc `frame` trong XDATA rồi tính lại CCM* bằng Python
(`cryptography` AESCCM) với key/nonce/AAD lấy từ chip → ciphertext
`191ca1e523a01eeb04455f713329647f`, MIC `b482c163` khớp 100%.

**B3 — `app-128k-assoc/` (commit `f921ad7`, build hex
`build-cdc-final/firmware_128k_assoc.hex`, sha256
`98e02dede9358a193954c17fd7fb97c78bf3c36af1f21102ce307bb731965774`)**: đã gửi
MAC Association Request (`23 C8 …`, 19 B) — `node_status[12] = 6` (`TX_DONE`),
nhưng **không nhận được Association Response** (`node_status[15] = 0xFF`) dù đã
bật `permit_join`; frame duy nhất nhận trong cửa sổ 10 s là broadcast NWK của
coordinator (`rx_dbg`). `mac_radio_configure()` sau đó trả về trạng thái sai
(`node_status[1] = 11 = MAC_RADIO_STATE`) nên Device Announce/report chưa gửi
được.

Trên chip hiện đang nạp `firmware_128k_assoc.hex` (map build
`2da16deff711cd282e13cef4`: `node_status` @ `0xB52`, `rx_dbg` @ `0xB82`,
`clock_dbg` @ `0xB3C`). `app-128k-rx` HEAD `aa7c109`, `app-128k-assoc` HEAD
`f921ad7`. z2m đã trả `log_level` về `info`.

### 13.6 Đo ACK thật — TX đã tới coordinator (2026-12-03, sau B3)

| Đo | Kết quả |
|---|---|
| Ghi `RFIRQF1 = 0x02` trước khi send | `mac_radio_send()` **fail 15** (`radio_result = 11` STATE_CHANGED) → bit1 không phải bit của app |
| Đọc `RFIRQF1` ngay sau send | `0x06` (bit1 set) |
| Kết luận về bit1 | **bit1 = TXDONE**, không phải TXACKDONE: `radio_autoack.c` dùng `flags1 & 2u` làm cờ "transmitted" (`attempt_output->transmitted`). Vì vậy `MAC_RADIO_TX_DONE` **không** chứng minh ACK. |
| Bắt ACK trong RX FIFO | **CÓ**: `rx_dbg = 02 00 00`, `node_status[13] = 3` — FCF `0x0002` (MAC ACK) + seq `0` khớp frame ta vừa gửi. Driver bỏ 2 byte FCS nên ACK dài **3** byte, không phải 5. |
| RX sau khi send | Phải stop rồi resume: sau send `status.phase = MAC_RADIO_RX` nên `mac_radio_resume()` trả `MAC_RADIO_STATE` (11). Chuỗi đúng: `radio_off()` (tới `STOPPED`) → `mac_radio_resume()`; đo được `step_dbg[1]=1`, `step_dbg[5]=0`, và sau đó nhận lại broadcast 45 B. |
| Chờ ACK đúng cách | `mac_radio_receive()` trả `EMPTY` trong ~µs khi FIFO rỗng, nên gọi 4 lần liền **không** thấy ACK. Phải poll theo deadline (~0.5 s, `ACK_WINDOW = 0x4000` tick). |
| Coordinator trả Association Response? | **KHÔNG** (`node_status[15] = 0xFF`) dù permit_join đang bật (z2m log `Zigbee: allowing new devices to join`, 06:44:39) và ACK đã về. |

**Kết luận cập nhật:** đường TX/RX **tốt và hai chiều** — coordinator nhận và ACK frame của ta.
Nút chặn còn lại nằm **trên MAC của coordinator**: nó ACK Association Request nhưng
không gửi Association Response (NWK/Trust Center từ chối hoặc bỏ qua). Vì vậy giả thuyết
"frame không lên sóng" trong 13.5 **sai** và phải bỏ.

**Hướng tiếp theo (đã làm/đã bác — xem 13.8):**
1. Thử biến thể `capability` (0x88/0x8C/0xC8) và source PAN (0xFFFF/0x1A62):
   coordinator ACK không đổi, **không** có response → không phải lỗi RF/tham số.
   (`FRMCTRL0`, `TXPOWER` không cần đụng: TX_DONE + ACK đã chứng minh.)
2. Xoá record `0x00124b000feb81c6` khỏi DB + `devices.yaml`: không thay đổi gì.
3. Không cần sniffer để biết "có frame nào tới": cửa sổ sau khi gửi chạy với
   `FRMFILT0 = 0x0C` (không lọc) và **không** bắt được MAC command nào.
   Sniffer (B4) chỉ còn để xác nhận bytes on-air.
4. Thứ tự payload ZDO Device Announce: code cũ **đã đúng** (short → IEEE →
   capability, R22 2.4.4.1.1) — nhận xét review là sai. Chỉ FCF broadcast
   `0x61` → `0x41` là lỗi thật và đã sửa.

> **Đã xóa (2026-12-03):** đoạn kết luận cũ "chưa chứng minh TX" ở đây bị các
> phép đo trong mục 13.6 bác bỏ. `MAC_RADIO_TX_DONE` vẫn chỉ là TXDONE, nhưng
> ACK thật đã bắt được trong RX FIFO (`02 00 00`) — xem bảng 13.6.

### 13.7 Kế hoạch cũ (Bước 3–5, giữ để đối chiếu)

**Bước 3 — Join tối giản trên 128 KB.** (đã làm, xem 13.5/13.6)
Khi RX thông, tạo `app-128k-assoc/` copy từ `app-128k-rx/` (giữ nguyên đường
CDC → ZCL report + crypto đã chạy). Thêm: Association Request
(`23 C8 <seq> 62 1A 00 00 FF FF <IEEE LSB-first> 01 88`) → chờ ACK đúng DSN →
nhận/parse Association Response → lấy short address được cấp → ghi vào config →
gửi ZDO Device Announce `0x0013` → mới bắt đầu ZCL report. Tham khảo
`stack/docs/ED_JOIN.md` và mục 8.3 cách A; **không kéo `mac_join` nguyên gói**
(vì nó cần `mac_adapter` ownership, xung đột với `mac_radio` đang dùng).
DB z2m đã pre-install record `0x00124b000feb81c6` nhưng **không cứu được gì**
(mục 11.1) — thành công phải thấy Device Announce trong log z2m.

**Bước 4 — Nạp cho 2 con F128.**
Chuyển 4 dây debug `GP10`=RESET, `GP11`=DC, `GP12`=DD, pin 1=GND (không nối VCC)
sang từng con; flash + `verify` firmware 128 cuối cùng; rút/cắm lại USB;
`lsusb | grep 1234:5678`. **Short address phải khác nhau giữa 3 node** — nếu dùng
đường fixed network thì sửa `LOCAL_ADDRESS` thành `0x1234/0x1235/0x1236`; nếu
dùng join thì lấy địa chỉ coordinator cấp.

**Bước 5 — Con F256 và test 3 node.**
Build lại `app-zigbee-uart` (`--app ../app-zigbee-uart`, artifact cũ
`firmware_cc2531_fix1.hex`, 181 835 B) sau khi stack đã commit — bản full BDB
join đã vá CHIPID `0xB5` ở 7 file, vừa 256 KB, khỏi hand-roll. Nạp cho con F256
(hiện là TI CDC demo `0451:16a8`). Bật z2m (`permit_join: true`, external
converter `cc2531_uart.js`), gõ text bằng `../pc/uart_text.py`, xác nhận cả 3
device hiện trong `bridge/devices` và 3 topic MQTT nhận đúng nội dung. Cập nhật
kết quả + hash artifact vào README.

### 13.8 B1–B3 đo lại (2026-12-03, tiếp nối 13.6)

**Năm lỗi/phát hiện, sửa theo thứ tự:**

1. **`permit_join` âm thầm thất bại.** z2m từ chối `time > 254`:
   `Cannot permit join for more than 254 seconds.` Hai lần đo trong 13.6 rơi
   đúng vào lúc cửa sổ **đóng** dù log trước đó có dòng `allowing new devices`.
   Luôn đọc `zigbee2mqtt/bridge/response/permit_join` và kiểm tra `status: ok`,
   dùng `time` ≤ 254.
2. **Đọc trạng thái phải dùng `H`, không dùng `I`.** `I` reset chip; startup
   memset BSS chạy trước khi halt kịp nên `node_status` đọc ra gần như toàn 0
   (quan sát: `00 … 06 …` rồi lệch lung tung). `H` = halt **không** reset, giữ
   nguyên RAM — đó là cách đọc đúng sau khi chip đã chạy.
3. **`mac_header_length()` sai 2 byte.** Khi PAN ID compression bật, destination
   PAN ID vẫn có mặt (802.15.4 7.2.1.5); hàm cũ bỏ nó nên con trỏ payload lệch
   +2 với mọi header nén. Nếu response có tới, parse cũng sẽ trượt. Đã sửa.
4. **Thứ tự ZDP Device_annce: KHÔNG sai.** Payload là short → IEEE → capability
   (R22 2.4.4.1.1), đúng như code cũ. Nhận xét review "phải IEEE trước short"
   là sai, không đổi code. Lỗi thật chỉ là FCF broadcast: `0x61` (có ACK request)
   → `0x41`.
5. **Cửa sổ nhận sau khi gửi không hề bị lọc.** Đo trực tiếp: trong pha sau
   `mac_radio_send`, `FRMFILT0 = 0x0C` (frame filter tắt), nên cửa sổ nghe toàn
   kênh. Ghi `FRMFILT0` bằng tay (0x11) để "ép promiscuous" làm driver báo
   `MAC_RADIO_DRIVER_ERROR` (15) ở thao tác kế tiếp — không được đụng thanh ghi
   này, và cũng không cần.

**Firmware đo:** `app-128k-assoc` thêm 8 attempt sweep (src PAN `0xFFFF`/`0x1A62`
× capability `0x88`/`0x8C`/`0xC8` × IEEE thật/IEEE giả), mỗi attempt cửa sổ 2 s
chạy không lọc, ghi 3 frame đầu + đếm; thêm beacon probe đọc bit association
permit. Artifact `build-cdc-final/firmware_128k_assoc_diag.hex`,
sha256 `99b656018040f2d5b6baf384e42e162a1719639d4862ead6a6ac7272a98f4459`.
Map build này: `node_status @ 0xB72` (28 B), `step_dbg @ 0xBAA` (8 B),
`assoc_log @ 0xBD2` (3×20 B), `assoc_len @ 0xC0E` (3 B), `assoc_cnt @ 0xC11` (8 B).
`assoc_cnt`: [0] frames, [1] MAC command, [2] ACK 3 B, [3] attempts,
[4] resume cuối, [5] bitmask attempt có ACK, [6] attempt có response.

**Số đo (mạng mới, cửa sổ join thật sự mở):**

| Phép đo | Kết quả |
| --- | --- |
| Beacon coordinator (`probe_beacon`) | `00 80 BD 62 1A 00 00 FF CF …` → superframe `0xCFFF`: PAN coordinator = 1, **association permit = 1** |
| `FRMFILT0` trong cửa sổ | `0x0C` → **không lọc**, nghe được mọi frame trên kênh |
| 8 lần gửi association request | `assoc_tx = 6` (`MAC_RADIO_TX_DONE`) cả 8 |
| ACK MAC | `ackmask = 0x8F` → 5/8 lần bắt được `02 00 <seq>` đúng DSN |
| Frame nhận trong 16 s cửa sổ | `frames = 7`, **`cmd = 0`** → không có một frame MAC command nào |
| Association Response | `winner = 0`, `assoc_st = 0xFF` |
| Log Ember cùng lúc | `ezspPermitJoining OK`, network opened, **không** `childJoinHandler`, **không** incoming message nào của ta |

**Đã loại trừ:** record z2m (xoá `0x00124b000feb81c6` khỏi `database.db` +
`devices.yaml`; backup `*.bak-before-remove`), trạng thái child table/TC của
coordinator (form **mạng mới**: ext PAN `0x8877665544332211`, vẫn PAN `6754`,
kênh 11, cùng network key → kết quả y hệt), capability, source PAN, và việc
coordinator "nhớ" IEEE này (attempt 7–8 gửi IEEE khác vẫn không có response).

**Kết luận:** request đúng chuẩn — byte-for-byte cùng dạng với capture thật
(`23 c8 <seq> 62 1a <dst> ff ff <IEEE> 01 8c`, FCF `0xc823`, src PAN `0xffff`).
Coordinator **ACK ở MAC nhưng NCP không phát Association Response**, và cũng
không đưa Device Announce/ZCL report của ta lên host. Không phải lỗi lọc, parse
hay trạng thái phía ta.

**Cấu hình z2m hiện tại:** `data-sonoff/configuration.yaml` ghi tường minh
`pan_id 0x1A62`, `ext_pan_id [0x11..0x88]`, `channel 11`, `network_key` (trùng
key trong firmware), `log_level: debug`; backup `configuration.yaml.bak-before-*`.

**Việc tiếp theo (theo thứ tự):**
1. Sniffer module thứ hai (B4) — xác nhận bytes thật trên sóng và xem coordinator
   có phát response nào không (cần đấu dây, người dùng hoãn).
2. Thử **NWK rejoin** thay MAC association (`SL_ZIGBEE_USE_NWK_REJOIN`): đường
   khác trong NCP, không phụ thuộc nhánh MAC association đang im lặng.
3. Nếu có một thiết bị Zigbee thương mại, thử join để biết coordinator còn nhận
   join được hay không — tách lỗi phía ta và phía coordinator.

### 13.9 Chẩn đoán phía Sonoff bằng host code (2026-12-03)

"Code Sonoff" có hai tầng: NCP firmware (EmberZNet 7.4.4 trên EFR32MG21, đóng,
chỉ build được bằng Silabs Simplicity Studio) và **host** (z2m / zigbee-herdsman,
sửa được). Đã làm tầng host: `../pc/ezsp_probe.py` và `../pc/ezsp_coord.py` nói
chuyện trực tiếp với NCP qua EZSP/ASH bằng `bellows` (venv `/tmp/ezspvenv`).

`ezsp_coord.py` tự **form mạng** đúng tham số của ta (PAN `0x1A62`, kênh 11,
ext PAN `11 22 … 88`, cùng network key), bật permit joining, rồi in **mọi**
callback NCP gửi lên và dump child table sau khi node thử join.

| Phép đo | Kết quả |
| --- | --- |
| Form mạng | `formed: 0x1a62 ch=11 extPan=88:77:66:55:44:33:22:11` |
| Permit joining | `NETWORK_OPENED`, `permitJoining` OK |
| Node CC2531 thử 8 lần | 6/8 có MAC ACK (`ackmask = 0xEE`) |
| Callback join từ NCP | **không có** — chỉ `stackStatusHandler` (`NETWORK_UP`, `NETWORK_OPENED`) |
| Child table sau đó | mọi slot `NOT_JOINED`, không child nào được thêm |

Cùng lúc, probe thô cho thấy NCP báo `NOT_JOINED`/`panId 0` khi **không** có host
nào giữ mạng — network state của NCP không tự sống lại sau khi z2m dừng, nên mọi
phép thử phải form mạng lại trước.

**Đã loại trừ thêm:** trùng số sequence giữa các lần boot (firmware từng reset
`mac_seq` về 1..8 mỗi boot; nay seed từ sleep timer — commit `ece5fad`). Vẫn
không có response/callback ⇒ **không phải** duplicate rejection.

**Kết luận:** với permit joining đã mở, mạng đúng tham số, và host hoàn toàn dưới
quyền kiểm soát, NCP vẫn **không đưa association request lên tầng NWK** (không có
`trustCenterJoinHandler`, không child). Lỗi nằm trong NCP, không phải z2m.

**Việc tiếp theo, theo mức can thiệp tăng dần:**
1. Sniffer (module CC2531 thứ hai) — so bytes on-air với capture tham chiếu.
2. Một thiết bị Zigbee thương mại thử join coordinator này (tách lỗi ta/NCP).
3. **Nạp lại NCP firmware** cho Sonoff bằng image EmberZNet khác (ví dụ từ
   `darkxst/silabs-firmware-builder`, dùng `universal-silabs-flasher`). Đây là
   mức "sửa Sonoff" thật sự và có rủi ro brick — phải xác nhận board
   (`Sonoff Dongle-E`, EFR32MG21) và có phương án khôi phục trước khi làm.

### 13.10 Xem xét lại toàn bộ: thước đo sai và beacon nói "join đóng" (2026-12-03)

**Lỗi của chính mình trước tiên.** Mọi con số đọc bằng `X <addr>` trong mục 13.8
đều dùng địa chỉ của bản build `c2171d8`. Bản `ece5fad` và bản sweep thêm code nên
symbol xê dịch (`node_status` 0xB72 → 0xB74 → 0xB7C); đọc địa chỉ cũ vẫn trả về
byte hợp lệ nhưng vô nghĩa. Vì vậy các kết luận dạng "8 attempt / ackmask / cmd=0"
trong 13.8 **phải coi là chưa xác nhận**.

Đã sửa bằng `../pc/chip_read.py`: nó lấy địa chỉ từ ELF hiện tại (`llvm-nm` trong
container) rồi mới đọc, nên không thể lặp lại lỗi này.

**Đo lại trên module thứ hai** (IEEE `00:12:4B:00:09:F0:BD:63`, F128, nạp cùng
firmware): `frames=14, mac_cmd=0, ack3=6, attempts=8, ackmask=0xAF,
assoc_st=0xFF`, `RFIRQF1=0x06` (TXDONE|TXACKDONE). Giống hệt module đầu ⇒ **không
phải lỗi danh tính/IEEE của một module cụ thể**.

**Beacon của coordinator, đọc bằng địa chỉ đúng:**

| Trạng thái permit | Superframe | Association Permit (bit 15) |
| --- | --- | --- |
| z2m `permit_join time=120` → `status: ok` | `0x4FFF` | **0** |
| z2m `permit_join time=0` | `0x4FFF` | **0** |
| host tự form mạng, `NETWORK_OPENED` | `0x4FFF` | **0** |

Byte capacity trong beacon là `0x84` = end-device capacity **TRUE**, device depth 0,
router capacity TRUE (layout bit: 7 = end device, 6-3 = depth, 2 = router, theo
`scapy.layers.zigbee.ZigBeeBeacon`), nên **không** phải coordinator hết chỗ.

Nghĩa là: EZSP trả `NETWORK_OPENED` (permit joining được nhận) nhưng bit permit
**trên không** không hề đổi. Với mạng không beacon (BO=SO=15) thì bit này vẫn phải
phản ánh `macAssociationPermit`, nên đây là bằng chứng định lượng đầu tiên rằng
**MAC của NCP không thực sự mở join**, khớp với việc ACK association request
(phần cứng) mà không bao giờ trả Association Response.

**Sweep mới (chưa dùng được).** `assoc_plan[]` trong `main.c` thay bảng cũ bằng 8
biến thể tường minh: capability `0x84/0x88/0x8C/0xC8`, source PAN `0xFFFF`,
frame version 1, đích là IEEE của coordinator, và **poll bằng MAC Data Request**
(bước chuỗi join mà firmware cũ chưa từng làm). Bản này **treo ở attempt 3**:
`clock_dbg` đứng yên, `attempts=3`, `assoc_cnt[4]=0`, `assoc_st=0x00` — tức kẹt
bên trong `mac_radio_receive()` sau khi nhận một frame 46 byte. Đã nạp lại
`firmware_128k_assoc_seq.hex` để board không ở trạng thái treo. Cần sửa driver
(vòng chờ có trần theo thời gian, không chỉ theo FIFO) trước khi đọc kết quả sweep.

**Việc tiếp theo:** (1) sửa chỗ treo của driver RX rồi chạy lại sweep; (2) kiểm tra
vì sao `ezspPermitJoining` không đổi bit permit trên không (thử `permitJoining(0xFF)`
không giới hạn thời gian, và `setPolicy`); (3) nếu vẫn vậy, thay NCP firmware.

### 13.11 Sweep đo lại: request không phải nguyên nhân, và permit có lúc THẬT SỰ mở

Module trên Pico trước khi nạp là **firmware TI** (`0451:16ae "CC2531 Dongle"`,
descriptor của firmware sniffer/dongle TI), không phải firmware custom — firmware
của ta dùng `1234:5678` (`usb_cdc.c`: `VID 0x1234 / PID 0x5678`). Sau khi nạp, nó
không còn là thiết bị `0451:16ae` nữa.

Đo lại toàn bộ sweep bằng `pc/chip_read.py` (địa chỉ lấy từ ELF hiện tại):

| Biến thể | MAC ACK | MAC command từ coordinator | Association Response |
| --- | --- | --- | --- |
| cap `0x84` (giá trị của thiết bị thật) | có | 0 | không |
| cap `0x88` | có | 0 | không |
| cap `0x8c` (FFD) | có* | 0 | không |
| source PAN `0xFFFF` | có | 0 | không |
| frame version 1 (2006) | có | 0 | không |
| đích = IEEE của coordinator | có | 0 | không |

`*` = có lần đo bị dừng sớm (xem dưới). Không biến thể nào nhận được **một** MAC
command frame nào, tức coordinator chưa từng trả lời ở tầng MAC.

**Beacon:** cùng firmware, cùng lệnh `permit_join`, có lần trả `0x4FFF`
(permit = 0) và có lần trả `0xCFFF` (permit = **1**, đo được 2 lần liên tiếp cuối).
Vậy kết luận "permit luôn 0" ở 13.10 là **sai** — permit mở được, nhưng chỉ đôi khi,
và kể cả khi mở (0xCFFF) coordinator vẫn ACK mà không trả lời.

**Lỗi cần sửa:** image sweep tự dừng sau 1–4 attempt (không phải 8): `attempts`
đứng im, `clock_dbg` không cập nhật, `assoc_cnt[4]=0`; mọi lần dừng đều ngay sau
khi cửa sổ nghe nhận frame broadcast dài 46–49 byte của chính coordinator. Đã hạ
`LISTEN_TIMEOUT` xuống 2000 tick (60 ms) và ghi `node_status[18]/[19]` (kết quả
receive cuối + số lần receive không trả frame/rỗng) nhưng nguyên nhân gốc chưa tìm
ra. Biến thể **poll (Data Request) làm image dừng ngay attempt đầu**, nên số liệu
cho biến thể đó chưa có.

**Việc tiếp theo (đã có quyền sửa firmware cả hai phía):** thay NCP firmware cho
Sonoff bằng image EmberZNet khác — đây là phép thử duy nhất còn lại giải thích
được "ACK mà không trả lời" khi permit đã mở.

### 13.12 Đã thay NCP firmware cho Sonoff (2026-12-03)

Dùng `universal-silabs-flasher` (venv `/tmp/ezspvenv`) + image
`zbdonglee_zigbee_ncp_8.0.3.0_sw_flow_115200.gbl` từ `darkxst/silabs-firmware-builder`
release `20250627` (sha256 `b9a630cd6fd1a423f1d7176a4bcdc563b8daf732fba0aa1e159be95260872b17`,
metadata: `zigbee_ncp`, EZSP `8.0.3.0`, SDK `2024.6.3`, 115200).

| | trước | sau |
| --- | --- | --- |
| EZSP | `7.4.4.0 build 0` | `8.0.3.0 build 581` (`8.0.3 [GA]`) |
| z2m | — | `Adapter EZSP protocol version (16)`, `Network up`, `matches config` |

Lệnh dùng lại:

```
docker stop zigbee2mqtt
/tmp/ezspvenv/bin/universal-silabs-flasher --device /dev/ttyUSB0 probe
/tmp/ezspvenv/bin/universal-silabs-flasher --device /dev/ttyUSB0 flash --firmware /tmp/zbdonglee_8.0.3.0.gbl
docker start zigbee2mqtt
```

**Kết quả sau khi thay firmware:** `permit_join` ok, node gửi 3 association request
chuẩn, `RFIRQF1 = 0x06` (TXDONE|TXACKDONE), `mac_cmd = 0`, `assoc_st = 0xFF`,
z2m không log join. **Vẫn không join.**

**Bằng chứng mới (quan trọng):** cửa sổ nghe của module thứ hai bắt được chính các
frame do **con CC2531 gốc** (IEEE `C6 81 EB 0F 00 4B 12 00` = `00:12:4b:00:0f:eb:81:c6`,
vẫn còn chạy) phát lên:

```
23 C8 D2 62 1A 00 00 62 1A C6 81 EB 0F 00 4B 12 00 01 8C
23 C8 D3 62 1A 00 00 62 1A C6 81 EB 0F 00 4B 12 00 01 C8
23 C8 D4 62 1A 00 00 FF FF C6 81 EB 0F 00 4B 12 00 01 8C
```

FCF `0xC823`, dst PAN `0x1A62`, dst `0x0000`, src PAN, src IEEE, cmd `0x01`, cap
`0x8C/0xC8` — đúng chuẩn 802.15.4, và **hai** node khác nhau cùng phát đúng định
dạng này mà coordinator (cả 7.4.4 lẫn 8.0.3) vẫn không trả lời.

Ghi chú vận hành: sau khi nạp NCP, USB đánh số lại — Pico thành `/dev/ttyACM0`
(`chip_read.py` đã đổi mặc định), TI CDC thành `/dev/ttyACM1`, Sonoff vẫn
`/dev/ttyUSB0`. Nếu z2m báo `MQTT failed to connect` thì restart `zigbee-mosquitto`
trước rồi restart `zigbee2mqtt`.

### 13.13 Ai thật sự ACK, và permit mở cùng lúc (2026-12-03)

Nghi vấn "ACK có thể do module khác" đã bị loại bằng một thí nghiệm đối chứng:
cùng một boot, gửi request tới PAN thật rồi tới PAN `0x1A63` (không ai dùng).

| Attempt | PAN đích | ACK |
| --- | --- | --- |
| A | `0x1A62` (PAN thật) | **có** |
| B | `0x1A63` (không ai) | không |
| C | `0x1A62` | **có** |

`ackmask = 0x05`. Vậy nguồn ACK đúng là thiết bị ở PAN `0x1A62`, short `0x0000`, tức
coordinator. Loại luôn giả thuyết "module thứ ba ACK hộ": firmware của ta mặc định
`LOCAL_ADDRESS 0x1234`, không thể ACK frame gửi tới `0x0000`.

**Trong chính lần đo đó, beacon trả `FF CF` = `0xCFFF` ⇒ association permit = 1.**
Tức là đã có thời điểm: permit mở *và* coordinator ACK *và* vẫn không trả
Association Response, không `childJoinHandler`, không `trustCenterJoinHandler`.

Biến thể PAN ID compression (FCF `0xC863`, bỏ source PAN) thì coordinator **không
ACK** — nên phần cứng của nó còn lọc chặt hơn; chỉ request "đủ hai PAN" mới lọt.

**Kết luận cập nhật:** request đúng, ACK đúng nguồn, permit đã mở, NCP firmware
8.0.3, child table trống, key table đã xoá — coordinator vẫn im lặng. Mọi kiểm tra
phía node và phía host đã cạn; phần còn lại nằm trong MAC của NCP.

### 13.14 Thử trạng thái RX "đúng chuẩn" (có auto-ACK) — vẫn không (2026-12-03)

Giả thuyết cuối phía node: parent trả Association Response từ MAC rồi **chờ joiner ACK**;
cửa sổ promiscuous không ACK được nên response bị lặp vài lần rồi bỏ. Firmware
`firmware_128k_resumerx.hex` dừng radio sau khi gửi rồi `mac_radio_resume()` để nghe
bằng filter thật + auto-ACK, đúng trạng thái mà một join cần.

Kết quả: `step_dbg[3] = 0` (resume OK), `attempts=3`, `ackmask=0x03`, `mac_cmd=0`,
`assoc_st=0x00`, không callback, z2m không log. ⇒ Không phải chuyện thiếu ACK.

### 13.15 Trust center policy — đo được, sửa được, vẫn không join (2026-12-03)

Đây là giả thuyết duy nhất trong toàn bộ nhật ký mà chưa ai đo trực tiếp: **policy
của Trust Center trên NCP**. Nó giải thích đúng triệu chứng "ACK ở MAC nhưng không
cấp address", vì ACK là phần cứng tự trả còn cấp address là quyết định của TC.

**Công cụ mới:** `pc/tc_policy.py` (đọc policy), `pc/tc_policy_live.py` (đọc
policy trong trạng thái mạng đã form + permit mở), `pc/tc_policy_fix.py` (đặt
policy rồi nghe callback).

**Số đo — policy mặc định của NCP 8.0.3:**

| Policy id | Tên | Giá trị đo được |
| --- | --- | --- |
| 0 | `TRUST_CENTER_POLICY` | **`DISALLOW_ALL_JOINS_AND_REJOINS`** |
| 1 | `SECURITY_POLICY` | `DISALLOW_BINDING_MODIFICATION` |
| 2 | `APP_KEY_REQUEST_POLICY` | `HOST_WILL_NOT_SUPPLY_REPLY` |
| 3 | `TC_KEY_REQUEST_POLICY` | `POLL_HANDLER_IGNORE` |
| 4 | `TC_REJOIN_POLICY` | `MESSAGE_TAG_ONLY_IN_CALLBACK` |
| 5 | `APP_KEY_REQUEST` | `DENY_TC_KEY_REQUESTS` |

Policy 0 **không đổi** sau `form_network` + `permit_ncp(180)` — vẫn
`DISALLOW_ALL_JOINS_AND_REJOINS`. Đây là lý do định lượng cho việc coordinator
nhận permit mà không cấp address.

**Đã sửa và đo lại.** `setPolicy(0, ALLOW_PRECONFIGURED_KEY_JOINS)` (giá trị 1 —
đúng cho node đã có sẵn network key, không qua TC key exchange) trả `OK`, đọc lại
xác nhận `ALLOW_PRECONFIGURED_KEY_JOINS`. `setPolicy(3, ALLOW_TC_KEY_REQUESTS_AND_SEND_CURRENT_KEY)`
cũng `OK`.

**Kết quả sau khi policy đã đúng — đo trên chip, cùng một boot:**

| Phép đo | Giá trị |
| --- | --- |
| Beacon coordinator | `00 80 4E 62 1A 00 00 FF CF` → superframe `0xCFFF`, **permit = 1** |
| `TRUST_CENTER_POLICY` | `ALLOW_PRECONFIGURED_KEY_JOINS` |
| `TC_KEY_REQUEST_POLICY` | `ALLOW_TC_KEY_REQUESTS_AND_SEND_CURRENT_KEY` |
| Association request gửi | `attempts = 3`, `assoc_tx = 6` (`MAC_RADIO_TX_DONE`) |
| MAC ACK | `ackmask = 0x07` → **3/3** |
| MAC command từ coordinator | `mac_cmd = 0` |
| Association Response | `assoc_st = 0xFF`, `winner = 0` |
| Callback NCP | **không có** (`KHONG CO CALLBACK NAO`) |
| Child table | trống |

**Kết luận:** trust center policy là một phát hiện thật và đã sửa được, nhưng
**không phải nút thắt**. Với permit mở (`0xCFFF` đo được), policy cho join, node
gửi request đúng và được ACK 3/3, NCP vẫn không đưa request lên tầng NWK và không
cấp short address. Nút thắt nằm sâu hơn trong MAC/NWK của NCP, hoặc ở chính
Association Request mà ta gửi.

**Ghi chú vận hành:** policy đặt qua `setPolicy` chỉ sống trong phiên host đó.
z2m đặt lại policy của nó khi khởi động, nên muốn giữ phải đặt trong
`configuration.yaml` (`ezsp_policies`), không phải bằng script rời.

### 13.16 Tắt packet-validate library + policy đúng — vẫn không join (2026-12-03)

Thêm hai policy đã đặt và đo lại trong cùng một boot:

| Policy | Trước | Sau |
| --- | --- | --- |
| `[0] TRUST_CENTER_POLICY` | `DISALLOW_ALL_JOINS_AND_REJOINS` | `ALLOW_PRECONFIGURED_KEY_JOINS` |
| `[3] TC_KEY_REQUEST_POLICY` | `POLL_HANDLER_IGNORE` | `ALLOW_TC_KEY_REQUESTS_AND_SEND_CURRENT_KEY` |
| `[7]` packet validate | `PACKET_VALIDATE_LIBRARY_CHECKS_ENABLED` | `PACKET_VALIDATE_LIBRARY_CHECKS_DISABLED` |

**Số đo cùng boot (policy đã đúng hết):**

| Phép đo | Giá trị |
| --- | --- |
| Beacon | `00 80 4C 62 1A 00 00 FF CF` → superframe `0xCFFF`, **permit = 1** |
| `attempts` | 3 |
| `assoc_tx` | `6` (`MAC_RADIO_TX_DONE`) |
| `ackmask` | `0x03` → 2/3 ACK |
| `mac_cmd` | **0** |
| `assoc_st` | `0xFF` |
| Callback NCP | `KHONG CO CALLBACK NAO` |
| Child table | trống |

**Kết luận cuối cùng của mục 13.15–13.16:** ba policy đã được đặt đúng và xác
nhận bằng `getPolicy` đọc lại, permit đo được là mở (`0xCFFF`), node gửi request
đúng chuẩn và được ACK — NCP vẫn không trả Association Response và không cấp
address. **Trust center policy và packet validate library không phải nút thắt.**

Đã loại trừ bằng số đo, không phải suy đoán: policy TC (0), TC key (3), packet
validate (7), NCP firmware (7.4.4 → 8.0.3), z2m (host tự viết lại), key table,
child table, permit, capability, source PAN, frame version, PAN compression,
IEEE của node, thiếu ACK phía joiner, và lọc RX.

**Việc còn lại, theo thứ tự tỉ lệ đạt (giữ nguyên từ HANDOFF mục 7):**
1. Coordinator khác hẳn: nạp Z-Stack 3.0.2 cho một CC2531, z2m `adapter: zstack`.
   Đây là phép thử tách lỗi ta/NCP mà chưa làm.
2. Sniffer độc lập xác nhận byte on-air.
3. Tự viết coordinator (1–2 ngày công, RAM 8 KB là ràng buộc thật).

**Công cụ mới thêm trong `pc/`:** `tc_policy.py`, `tc_policy_live.py`,
`tc_policy_fix.py` — đọc/đặt policy và nghe callback. Dùng lại được cho lần sau.

### 13.17 Chuyển dây sang module F256 — dây chưa tiếp xúc (2026-12-03)

Mục tiêu: nạp Z-Stack 3.0.x coordinator (`CC2531ZNP-with-SBL.hex`, 239 KB binary)
cho module F256 để tách lỗi "node ta hay NCP Sonoff". Kết quả: **không nạp được
vì đường debug không thông.**

**Đo được (không phải suy đoán):**

| Phép đo | Kết quả |
| --- | --- |
| `P` trên Pico | `PONG PICO_CCDBG 1` — Pico sống |
| `I` × 15 lần | **0/15** đọc được ID hợp lệ |
| `I` (lần duy nhất có trả lời) | `ID FF REV FF FLASH_KB 0 IEEE (rỗng) LOCKED 1` |
| `G` (chân DD ở 4 trạng thái) | `DD(dc0)=1 DD(dc1)=1 DD(rst1)=1 DD(rst0)=1` |
| Module F256 trên USB | vẫn enumerate `0451:16a8`, ttyACM1 — **chip có nguồn** |

**Diễn giải:** `G` kéo RESET xuống LOW rồi đọc lại DD; một chip CC2530 thật phải
kéo DD và đổi mức. DD đứng nguyên ở `1` ở **cả bốn** trạng thái ⇒ chân DD của
Pico không được nối vào DD của chip (hoặc nối vào chân khác). `ID FF … LOCKED 1`
là giá trị đọc từ đường DD float, không phải chip bị lock.

**Đã loại trừ:** timing bit-bang (thử `delayMicroseconds(5)` — vẫn 0/15, đã trả
về 1 µs), firmware Pico (nạp lại nhiều lần, `P` luôn trả lời), nguồn chip (vẫn
enumerate USB), và lỗi sketch (thêm lệnh `G` đọc chân trực tiếp).

**Cần làm lại bằng tay:** đấu 4 dây theo bảng mục 3.1 — pin 1 GND, pin 3 DC →
GP11, pin 4 DD → GP12, pin 7 RESET → GP10 (KHÔNG nối VCC). Kiểm tra lại bằng
`G`: DD phải đổi mức khi RESET xuống LOW. Nếu vẫn `1` ở cả bốn trạng thái thì dây
DD hở.

**Lệnh `G` mới trong sketch** (đọc chân, không cần `I` trước): in
`PINS DD(dc0)=… DD(dc1)=… DD(rst1)=… DD(rst0)=…`.

### 13.18 Coordinator tự viết — build PASS, chặn ở phần cứng (2026-12-03)

**Giai đoạn 0 xong.** Dây debug thông: `I` trả `ID B5 REV 24 FLASH_KB 128 IEEE
63BDF009004B1200 LOCKED 0` **4/4 lần**. Chẩn đoán `G` ở mục 13.17 là **SAI**:
DD đứng ở `1` ở mọi trạng thái là bình thường (open-drain có pull-up), không
phải dây hở. Lỗi thật hôm đó là dây chưa tiếp xúc, giờ đã tiếp xúc.

**Lệch kế hoạch:** module trên dây debug là **F128** (`CHIPINFO0 = 0x3C`), không
phải F256 như kế hoạch ghi. Không chặn: coordinator phase 1 dùng 29 069 B code
trên 131 056 B khả dụng.

**Firmware coordinator mới: `app-coord/`**

| Thành phần | Trạng thái |
| --- | --- |
| Beacon (trả Beacon Request, superframe `0xCFFF`/`0x4FFF`) | viết xong |
| Association Request → cấp short 1–8 → Association Response | viết xong |
| APS Transport-Key (TC link key well-known, key id 1) | viết xong |
| Nhận frame NWK-secured, giải mã, in `RX <ieee> <hex>` ra USB CDC | viết xong |
| USB CDC bulk IN (EP2) để host đọc | viết xong |

Build: `AUDIT_OK`, `stack_demand 70/128`, code 29 069 B, bank 1–7 trống.
Artifact `build-cdc-final/firmware_128k_coord.hex`, sha256 `d28d1927549c0466`.

**Đo trên chip sau khi nạp:** `coord_status[0] = 0` (radio init OK),
`coord_status[16] = 0x2E` (46 byte đã gửi ra USB — dòng `COORD …` lúc boot).
Coordinator chạy, phát được ra USB.

**Host: `pc/coord_host.py`** — đọc USB CDC, parse `COORD`/`JOIN`/`RX`, giải mã
ZCL 0x0402, publish MQTT. Syntax OK, chạy được (`listening on …`).

**Chặn vật lý — cần người dùng:**

1. **Không còn module làm node.** Chỉ có 2 module CC2531: một trên Pico (giờ là
   coordinator), một trên USB (`0451:16a8`, F256) đang chạy firmware CDC demo
   của TI, không trả lời ZNP lẫn CDC.
2. **Coordinator không có cổng USB riêng.** Nó nằm trên dây debug của Pico, nên
   `pc/coord_host.py` không đọc được output của nó.

**Cần:** module CC2531 thứ ba (hoặc chuyển coordinator sang module có USB) để
(1) coordinator enumerate được và host đọc được, (2) module còn lại nạp firmware
node. Khi có, quy trình là: nạp `firmware_128k_coord.hex` cho coordinator, nạp
firmware node cho node, chạy `pc/coord_host.py --port <coordinator>`.

### 13.19 Coordinator phát beacon thật — đo được, chưa nghiệm thu được join (2026-12-03)

Thêm phát beacon định kỳ (`BEACON_PERIOD 200`) để có thể đo từ ngoài, thay vì chỉ
tin vào giá trị driver trả về.

**Số đo trên chip (build `firmware_128k_coord.hex`, sha `c6c46752f9a85729`):**

| Phép đo | Giá trị |
| --- | --- |
| `coord_status[0]` radio init | `0` (`MAC_RADIO_READY`) |
| `coord_status[1]` TX result | `6` (`MAC_RADIO_TX_DONE`) |
| `coord_status[2]` beacons sent | **33** trong 8 s, **24** trong 6 s |
| `coord_status[16]` USB bytes out | `46` (dòng `COORD …`) |
| `coord_status[3]` assoc requests | `0` |
| `coord_status[7]` last rx length | `0` |

⇒ Coordinator **thật sự phát lên sóng**: 33 frame, mỗi frame `MAC_RADIO_TX_DONE`.
Không phải "driver trả success mà không phát".

**Phép đo từ ngoài đã thử và KHÔNG kết luận được:**

| Cách | Kết quả | Vì sao không kết luận |
| --- | --- | --- |
| Sonoff bật promiscuous qua EZSP `setValue(0x31,1)` | `ValueError` | API không có trong bellows cho NCP này |
| Sonoff form mạng cùng PAN/kênh, nghe callback | `KHONG CO` | NCP không báo beacon của coordinator khác lên host — im lặng là kỳ vọng, không phải bằng chứng |

**Còn thiếu để nghiệm thu giai đoạn 1** (đúng như kế hoạch yêu cầu, không nới):
`JOIN <ieee> <short>` trong log coordinator, và nhận được ZCL report. Cả hai cần
một node thật gửi Association Request — hiện không có module nào làm được việc đó.

**Chặn vật lý (không đổi từ 13.18):**
1. Chỉ có 2 module CC2531: một trên Pico (coordinator), một trên USB (`0451:16a8`)
   chạy firmware CDC demo của TI, không trả lời ZNP lẫn CDC.
2. Coordinator nằm trên dây debug Pico nên không có cổng USB riêng cho host.

**Cần:** thêm một module CC2531. Khi có: nạp `firmware_128k_coord.hex` cho
coordinator (đã sẵn), nạp firmware node cho module còn lại, chạy
`pc/coord_host.py --port <coordinator>`.
