# Pico → CC2531 flasher (không cần CC Debugger)

Dùng **Raspberry Pi Pico (RP2040)** làm CC Debugger bằng cách bit-bang 3 dây
DD/DC/RESET qua USB CDC. Giao thức lõi lấy từ `n3rd4n1/ccdbg` (MIT), đóng gói
thành sketch Arduino + script host `cc_flash.py`.

Dùng để nạp firmware tự build `app-128k-assoc/build/firmware.hex` vào CC2531 —
đây là đường nạp **duy nhất** trong lab (không có CC Debugger thật, không IAR).

```
PC ──USB──► Pico (firmware PICO_CCDBG) ──3 dây DD/DC/RESET──► CC2531
             hiện /dev/ttyACM0                              (cắm USB riêng để lấy nguồn)
```

---

## 1. Nạp firmware cho Pico

```bash
cd pico-flasher
./build.sh                      # arduino-cli compile --fqbn rp2040:rp2040:rpipico sketch
```

`build.sh` copy UF2 ra **`sketch/build/sketch_pico.uf2`** (FQBN
`rp2040:rp2040:rpipico` — bản `generic` có boot2 không chạy trên board này).

Cách nạp: **giữ nút BOOTSEL → cắm USB → Pico hiện như ổ `PICO`** → copy file
`.uf2` vào → rút ra cắm lại bình thường. Pico sẽ hiện `/dev/ttyACM*` và trả lời
`P` bằng `PONG PICO_CCDBG 1`.

Trong lab, Pico thường là **`/dev/ttyACM0`** (CC2531 chiếm các số sau).

---

## 2. Nối dây — chỉ 4 dây

| CC2531 debug header (2×5) | Pico (theo `sketch/sketch.ino`) | Physical pin Pico |
|---|---|---|
| pin **1** GND | GND | pin 3/8/13/18/23/28/33/38 |
| pin **3** DC | **GP11** (`#define PIN_DC 11`) | **pin 15** |
| pin **4** DD | **GP12** (`#define PIN_DD 12`) | **pin 16** |
| pin **7** RESET | **GP10** (`#define PIN_RESET 10`) | **pin 14** |

> ⚠️ **Con số trong `#define` là số GPIO, không phải nhãn in trên board.** Bản
> README cũ ghi GP3/GP4/GP2 (sai) — làm theo bảng đó thì Pico điều khiển nhầm
> chân, và `I` chỉ trả `ERR identify` trong khi dây vẫn "thông mạch" nếu bạn đo
> từ Pico tới board. Nếu nghi ngờ, kiểm tra bằng lệnh `G` (xem §3.1): Pico sẽ
> kéo DC và đọc lại DD trên đúng các chân nó đang dùng.

### Đánh số header 2×5 — chiều nhìn

Nhìn **từ trên xuống**, cắm **USB quay xuống dưới** (về phía bạn), antenna ở trên.
Header nằm cạnh board; cột trái là chân lẻ, cột phải là chân chẵn, đánh số từ
**đầu xa USB (gần antenna) về đầu gần USB**:

```
   ĐẦU XA USB (gần antenna)
   ┌────┬────┐
 1 │GND │VCC │ 2   ← pin 2 = target voltage sense, không cần nối
 3 │DC  │DD  │ 4
 5 │CS  │SCLK│ 6
 7 │RST │MOSI│ 8
 9 │3V3 │MISO│ 10
   └────┴────┘
   ĐẦU GẦN USB
```

Nguồn: `pico_cc_flasher/pictures/stick_pinout.png` (docs Zigbee2MQTT) và
`jmichault/flash_cc2531` — cả hai đều cho pin 1 = GND, 3 = DC, 4 = DD, 7 = RST.

**Không nối VCC.** Cứ để CC2531 cắm vào USB PC lấy nguồn; Pico chỉ điều khiển
3 chân + GND chung. Tránh cấp nguồn hai chiều.

Nếu board không in số: đo thông mạch giữa chân header và **vỏ kim loại cổng
USB** → chân thông là GND = pin 1; chân có ~3.3 V là pin 2/9.

Nếu `info` báo lỗi: **đổi chân 3 ↔ 4 (DC ↔ DD)** rồi thử lại. Không nguy hiểm
vì chỉ là 3.3 V và tín hiệu logic.

---

## 3. Giao thức `PICO_CCDBG` (mỗi lệnh 1 dòng, kết thúc `\n`)

### 3.1 Lệnh luôn dùng được

| Lệnh | Trả lời | Ý nghĩa |
|---|---|---|
| `P` | `PONG PICO_CCDBG 1` | kiểm tra Pico sống |
| `I` | `ID B5 REV 24 FLASH_KB 128 IEEE <hex> LOCKED 0` | đọc ID chip qua debug interface |
| `G` | `PINS DD(dc0)=… DD(dc1)=… DD(rst1)=… DD(rst0)=…` | **chẩn đoán dây**: mức DD khi kéo DC/RESET. DD thả nổi (không nối) đọc 1 mãi; chip đang chạy sẽ kéo DD |

### 3.2 Lệnh cần `I` trước

| Lệnh | Trả lời | Ý nghĩa |
|---|---|---|
| `E` | `OK` | xoá toàn bộ flash |
| `S` | `OK` | **resume** — thả RESET, chip chạy firmware trong flash |
| `H` | `OK` | halt core **không** reset (đọc được thanh ghi RF đang sống) |
| `C` | `CONFIG …` | đọc debug config (bit 2 = `DMA_PAUSED`) |
| `D` | `OK` | **xoá bit `DMA_PAUSED`** trong debug config để AES/DMA chạy được khi chip đang bị debug — *không phải* lệnh halt |
| `W <addr> <len> <hex>` | `OK` | ghi `len` byte vào flash tại `addr` (≤ 2048) |
| `V <addr> <len> <hex>` | `OK` | như `W` (dùng khi muốn ghi có kiểm tra) |
| `R <addr> <len>` | `OK <hex>` | đọc lại flash (dùng để verify) |
| `X <addr>` | `MEM <addr> <val>` | đọc XDATA bằng `MOVX` — **trên CC2531 này luôn trả 0**, không dùng để debug RAM |
| `Y <addr> <hex>` | `OK` | ghi XDATA |
| `Z <KB>` | `OK` | ép dung lượng flash (32…256 KB) để thử chip 128 KB hay 256 KB |

`I` là lệnh bắt buộc sau mỗi lần Pico reset: mọi lệnh khác trả
`ERR not identified; send I first`.

## 4. `cc_flash.py` — cách hoạt động

```bash
python3 cc_flash.py --port /dev/ttyACM0 info                 # chỉ đọc ID
python3 cc_flash.py --port /dev/ttyACM0 erase                # xoá flash
python3 cc_flash.py --port /dev/ttyACM0 flash  <file.hex>    # erase + ghi + verify + resume
python3 cc_flash.py --port /dev/ttyACM0 verify <file.hex>    # chỉ đọc lại so sánh
python3 cc_flash.py --port /dev/ttyACM0 resume               # gửi S (thả chip)
python3 cc_flash.py --port /dev/ttyACM0 ping
```

Các bước của `flash`:

1. Gửi `P` (tối đa 5 lần) → nếu không có `PONG` thì thoát.
2. `I` → đọc ID/IEEE; nếu không phải `ID ...` thì báo lỗi dây nối.
3. Parse Intel HEX → gộp thành **chunk ≤ 2048 byte**, chỉ gộp khi các đoạn **liên
   tiếp trong cùng bank 0x800** (flash CC2531 xoá/ghi theo trang 2 KB).
4. `E` (xoá cả chip) + nghỉ 8 s.
5. `W addr len hex` cho từng chunk (mỗi dòng hex ~4 KB text).
6. `R addr len` cho từng chunk, so **từng byte**; sai thì `verify that bai tai doan N`.
7. `S` → chip chạy firmware mới.

Với ảnh phát hành hiện tại (`app-128k-assoc/build/firmware.hex`, 92 404 B):

```
Hex: 18 đoạn, 33 588 bytes   →   0x0000 … 0xE0A4, bank 0 và 1
ID  B5 REV 24 FLASH_KB 128 IEEE 63BDF009004B1200 LOCKED 0
VERIFY OK
XONG. CC2531 da chay firmware moi.
```

Thời gian thực tế: ~40–60 s cho cả erase + ghi + verify.

---

## 5. Hai chip trong lab

| | CC2531 #1 | CC2531 #3 |
|---|---|---|
| IEEE (từ `I`) | `C681EB0F004B1200` | `63BDF009004B1200` |
| Sau khi nạp, USB | `1209:cc31`, serial `00124B000FEB81C6` | `1209:cc31`, serial `00124B0009F0BD63` |
| by-id | `usb-opencode_TI_CC2531_Zigbee_1209_00124B000FEB81C6-if00` | `usb-opencode_TI_CC2531_Zigbee_1209_00124B0009F0BD63-if00` |
| Firmware | `app-128k-assoc/build/firmware.hex` (verify OK) | y hệt (verify OK) |

Chip **#2** (nạp firmware không thoát được) chưa xử lý — xem `../../PLAN.md`.

---

## 6. Lỗi thường gặp

| Hiện tượng | Nguyên nhân / xử lý |
|---|---|
| `Khong thay Pico` | sai port — tìm cổng của `2e8a:000a` (`ls /dev/serial/by-id/`), thường `/dev/ttyACM0` |
| `ERR identify` | DD/DC không thông hoặc **đảo nhau**; kiểm tra GND chung; thử đổi chân 3 ↔ 4 |
| `ERR not identified; send I first` | Pico vừa reset/board mới cấp nguồn → gửi `I` trước |
| `Khong doc duoc chip` | dây lỏng, hoặc CC2531 không có nguồn (cắm USB cho nó) |
| `LOCKED 1` | chip bị debug-lock; phải erase bằng luồng TI/CC Debugger thật |
| `verify that bai tai doan N` | nguồn CC2531 không ổn định, dây dài, hoặc flash hỏng sector → nạp lại |
| Chip **không hiện** `/dev/ttyACM*` sau khi nạp | firmware mới lỗi, hoặc chip đang bị halt (gửi `S`), hoặc USB pull-up/PLL không chạy |
| `ERR identify` nhưng `G` cho thấy DD bị kéo | dây đúng, chip đang chạy firmware chiếm chân debug → gửi `D` (clear `DMA_PAUSED`) rồi `I` lại |
| `report()` trả `TX 01xx` sau khi chỉ chạy `verify` | chip halt → gửi `S`/reset (xem §7) |

---

## 7. Bẫy đã gặp trên phần cứng thật (05/12/2026)

* **`verify` để chip ở trạng thái halt.** `flash` kết thúc bằng `S` nên chip chạy
  lại ngay; `verify` thì không. Nếu chỉ `verify` rồi test, firmware vẫn đúng
  nhưng `report()` trả lỗi CCM (`TX 01xx`) và không frame nào lên coordinator.
  Gửi `S` (hoặc reset) trước khi test.
* **`ERR identify` = chỉ thông GND + RESET, không thông DD/DC.** Bằng chứng:
  gửi `D` thì chip **mất khỏi** `/dev/ttyACM*` (RESET hoạt động), nhưng `I`
  không đọc được ID. Kiểm tra DD = P2_1 (chân 3), DC = P2_2 (chân 4).
* **Không đọc được RAM bằng `X`.** Trên CC2531 này `MOVX A,@DPTR` luôn trả 0 với
  mọi địa chỉ XDATA → mọi chẩn đoán phải đi qua telemetry USB (`TELEMETRY_LEVEL`),
  không qua debugger.
* **Nạp xong chip đổi VID/PID** sang `1209:cc31` với serial = IEEE, nên tên
  `/dev/serial/by-id` đổi từ `usb-1234_5678-if00` sang
  `usb-opencode_TI_CC2531_Zigbee_1209_<IEEE>-if00`. Đừng hard-code by-id trong
  script khi cắm nhiều chip.

---

## 8. Cấu trúc

```
pico-flasher/
├── build.sh              # compile (và tuỳ chọn nạp) sketch vào Pico
├── cc_flash.py           # host: parse Intel HEX, lệnh, verify
├── check-after-flash.sh  # kiểm tra nhanh sau khi nạp
├── sketch/
│   ├── sketch.ino        # firmware Pico: USB CDC ↔ lệnh CC debug
│   ├── ccdbg.c/.h        # lõi giao thức (MIT, nguyên bản)
│   └── ccdbg-device.h    # định nghĩa 3 chân RESET/DC/DD
└── ccdbg-ref/            # repo gốc để đối chiếu
```
