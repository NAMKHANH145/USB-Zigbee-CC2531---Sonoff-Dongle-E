# Pico → CC2531 flasher (không cần CC Debugger)

Dùng **Raspberry Pi Pico (RP2040)** làm CC Debugger bằng cách bit-bang 3 dây DD/DC/RESET.
Giao thức lấy từ `n3rd4n1/ccdbg` (MIT), đã đóng gói thành sketch Arduino + script Python.

## 1. Nạp firmware flasher vào Pico

```bash
cd pico-flasher
./build.sh
```

File UF2: `pico-flasher/sketch/build/sketch_pico.uf2` (build đã dùng FQBN `rp2040:rp2040:rpipico` — bản `generic` boot2 không ăn trên Pico này).

Cách nạp: **giữ nút BOOTSEL trên Pico → cắm USB → Pico hiện như ổ đĩa `PICO` → copy file `.uf2` vào đó** → rút ra cắm lại bình thường. Sau đó Pico hiện `/dev/ttyACM1` (CC2531 đang cắm nên chiếm `ttyACM0`).

## 2. Nối dây — CHỈ 4 dây

| CC2531 debug header (2×5) | Pico | Physical pin Pico |
|---|---|---|
| pin **1** GND | GND | pin 8 (hoặc 13/18) |
| pin **3** DC | **GP3** | pin 5 |
| pin **4** DD | **GP4** | pin 6 |
| pin **7** RESET | **GP2** | pin 4 |

### Đánh số header 2×5 — chiều nhìn

Nhìn **từ trên xuống**, cắm **USB quay xuống dưới** (về phía bạn), antenna ở trên. Header nằm cạnh board; cột trái là chân lẻ, cột phải là chân chẵn, đánh số từ **đầu xa USB (gần antenna) về đầu gần USB**:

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

Nguồn: sơ đồ chân `pico_cc_flasher/pictures/stick_pinout.png` trong docs Zigbee2MQTT và `jmichault/flash_cc2531` — cả hai đều cho pin 1=GND, 3=DC, 4=DD, 7=RST.

**Không nối VCC.** Cứ để CC2531 cắm vào USB PC lấy nguồn; Pico chỉ điều khiển 3 chân + GND chung. Tránh cấp nguồn hai chiều.

Tự kiểm tra chiều nếu board bạn khác variant: cắm CC2531 vào USB, đo thông mạch giữa các chân header và **vỏ kim loại USB** → chân thông là GND = pin 1; chân có ~3.3V là pin 2/9. Nếu lệnh `info` báo lỗi, đảo pin 3↔4.

Cách tìm pin 1 nếu PCB không in số: dùng đồng hồ đo thông mạch giữa chân header và **vỏ kim loại cổng USB** — chân nào thông là GND = pin 1.

Nếu lệnh `info` ở bước 3 báo lỗi: **đổi chân 3 ↔ 4 (DC ↔ DD)** rồi thử lại. Không có nguy cơ cháy vì chỉ 3.3V và tín hiệu logic.

## 3. Thử nhanh — đọc chip

```bash
python3 cc_flash.py --port /dev/ttyACM1 info
```

Kết quả tốt:

```
CC2531: ID B5 REV 00 FLASH_KB 256 IEEE 00124B001CD4F30A LOCKED 0
```

`ID B5` = đúng chip CC2531. `LOCKED 0` = debug interface mở. Nếu `LOCKED 1` thì chip bị khoá, phải ARM/erase theo đường khác.

## 4. Nạp firmware đã build

```bash
python3 cc_flash.py --port /dev/ttyACM1 flash \
  ../stack/build/lg_esl29_rev03/join/firmware.hex
```

Script sẽ: xoá chip → ghi 686 đoạn (175 KB) → đọc lại verify từng đoạn → resume. Mất khoảng 2–5 phút.

Chỉ verify không ghi:

```bash
python3 cc_flash.py --port /dev/ttyACM1 verify ../stack/build/lg_esl29_rev03/join/firmware.hex
```

## 5. Firmware này là cái gì (đọc kỹ trước khi nạp)

`firmware.hex` vừa build là **join demo** của stack open-source `faronov/cc2530-zigbee`:

- ✅ CC2531 join được mạng Zigbee (profile `lg_esl29_rev03`, đã có bằng chứng phần cứng join ZHA/zigpy)
- ✅ Có cảm biến nhiệt/độ ẩm **giả lập** để chứng minh gửi dữ liệu lên coordinator
- ❌ **CHƯA** có đường UART → ZCL: chưa đọc được byte bạn gõ từ PC để gửi thành payload
- ⚠️ Chưa chạy FULL qualification, board profile là board khác (có EPD/SHT3x) nên chân I/O có thể không khớp dongle của bạn

Nạp vào là CC2531 **không còn là ZNP coordinator nữa** — muốn quay lại thì flash lại firmware gốc (`coordinator/CC2531/...` trong Koenkk/Z-Stack-firmware) bằng chính bộ flasher này.

## Cấu trúc

```
pico-flasher/
├── build.sh          # compile + (tuỳ chọn) nạp sketch vào Pico
├── cc_flash.py       # host: parse Intel HEX, gửi lệnh, verify
├── sketch/
│   ├── sketch.ino    # firmware Pico: USB CDC -> lệnh CC debug
│   ├── ccdbg.c/.h    # lõi giao thức (MIT, nguyên bản)
│   └── ccdbg-device.h  # định nghĩa 3 chân RESET/DC/DD
└── ccdbg-ref/        # repo gốc để đối chiếu
```

## Lỗi thường gặp

| Hiện tượng | Xử lý |
|---|---|
| `Khong thay Pico` | sai port; `ls /dev/serial/by-id/` tìm cổng `2e8a:000a` |
| `Khong doc duoc chip` | nối nhầm pin; thử đổi DC↔DD; kiểm tra GND chung |
| `LOCKED 1` | chip bị debug-lock, cần erase bằng luồng TI |
| `ERR mismatch` khi verify | nguồn CC2531 không ổn định → cắm lại USB, giảm dây dài |
| Pico không hiện `/dev/ttyACM1` | chưa nạp UF2 hoặc cắm nhầm (phải cắm bình thường, không BOOTSEL) |

---

## Bẫy đã gặp trên phần cứng thật (05/12/2026)

* **`verify` để chip ở trạng thái halt.** `flash` kết thúc bằng `S` (resume) nên
  chip chạy lại ngay; `verify` thì không. Nếu chỉ chạy `verify` rồi test, firmware
  vẫn đúng nhưng `report()` trả lỗi CCM (`TX 01xx`) và không có frame nào lên
  coordinator. Gửi `S` (hoặc reset) trước khi test.
* **`ERR identify`** = chỉ thông GND + RESET mà không thông DD/DC: gửi `D` thì
  chip mất khỏi `/dev/ttyACM*` (chứng minh RESET hoạt động), nhưng `I` không đọc
  được ID. Kiểm tra lại DD = P2_1 (chân 3), DC = P2_2 (chân 4); đảo hai dây này
  là lỗi phổ biến nhất.
* **Nạp xong chip đổi VID/PID** sang `1209:cc31` với serial = IEEE, nên tên
  `/dev/serial/by-id` đổi từ `usb-1234_5678-if00` sang
  `usb-opencode_TI_CC2531_Zigbee_1209_<IEEE>-if00`.
