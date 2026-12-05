# chip2-debug — con CC2531 thứ 2 không vào được debug mode

Thư mục này **chỉ chứa đồ nghề chẩn đoán**, không sửa gì trong
`pico-flasher/` hay `app-128k-assoc/` (2 con đang chạy tốt vẫn giữ nguyên
firmware và cách nạp cũ).

## 1. Hồ sơ con chip này

| | |
|---|---|
| Nhận dạng USB | `0451:16a8  Texas Instruments, Inc. CC2531 ZigBee` |
| Serial string | `0X00124B001CD4F30A` → IEEE `00:12:4b:00:1c:d4:f3:0a` |
| Firmware đang chạy | bản TI gốc (USB CDC/ZNP), vẫn enumerate, tự cấp nguồn từ USB |
| Node USB của nó khi cắm | `/dev/ttyACM1` (`/dev/serial/by-id/usb-Texas_Instruments_...`) |
| Nghi vấn | khác 2 con đang chạy được: có thể **256 KB flash** hoặc rev silicon khác → `probe.py`/`Z <KB>` sẽ xác định sau khi identify được |

## 2. Đã đo được gì (05/12/2026)

| Test | Cách đo | Kết quả | Ý nghĩa |
|---|---|---|---|
| **RESET có tới chip?** | gửi `I` ×10 (mỗi lần Pico kéo RESET), poll `lsusb -d 0451:16a8` mỗi 4 ms | USB **rớt rồi hiện lại** (2 lần chuyển trạng thái) | ✅ **RESET thông** — chip thật sự bị reset, boot lại firmware TI |
| **Vào được debug mode?** | gửi 1 `I`, theo dõi 3 s xem chip có nằm lại (halt) không | USB **hiện 97/102 mẫu** → chip boot lại firmware | ❌ **vào debug mode THẤT BẠI** (nếu vào được thì CPU halt, USB mất hẳn) |
| **DD có đáp lại?** | `G` (kéo DC/ RESET, đọc DD) | DD luôn `1` | ⚠️ chưa kết luận: DD thả nổi cũng đọc 1, mà chip có nối nhưng không đáp cũng đọc 1 |
| **IDENTIFY** | `I` | `ERR identify` | không có ID/REV/IEEE |

⇒ Vấn đề **không phải** ở dây RESET, mà ở **bước đưa chip vào debug mode**: hoặc DC
không tới chân chip, hoặc 2 xung DC quá nhanh so với silicon này (giả thuyết H1).

## 3. Chip #2 chạy firmware gì (đo qua USB, không cần VOM)

`results/chip2-usb-probe.json`

| Câu hỏi | Đo được | Kết luận |
|---|---|---|
| USB descriptor | device class `0x02 Communications`, iProduct **`TI CC2531 USB CDC`**, bcdDevice `0.09`, 2 interface: `0x02 CDC-ACM` (EP `0x82` interrupt) + `0x0A CDC Data` (EP `0x84` bulk IN / EP `0x04` bulk OUT) | firm­ware **TI USB CDC demo**, KHÔNG có interface vendor-specific |
| Có phải SmartRF Packet Sniffer? | sniffer dùng interface **class `0xFF`** + bulk, còn đây là CDC chuẩn | **không** → không dùng được với `whsniff`/Wireshark |
| Có phải ZNP (dùng được với z2m)? | `SYS_PING FE 00 21 01 20` và `SYS_VERSION` ở 115200 / 38400 / 57600 / 9600 (DTR+RTS bật) | **không phản hồi byte nào** → **không phải ZNP** |
| Có echo gì không? | gửi `A`, `hello`, `01..08`, `1234?Vv`, lắng nghe 2 s | **im lặng hoàn toàn** (firmware không xử lý dữ liệu tới) |
| Nạp qua USB (SBL) được không? | CC2531 **không có bootloader trong ROM**; SBL của TI chạy trên **UART0 (P0_2/P0_3)** và cần handshake `0xEF` | **không** — firmware CDC này không nối UART ra USB, nên đường USB **không** thay được CC-Debug |

⇒ Chip #2 hiện là một **cổng COM giả câm** (TI USB CDC demo). Nó không làm được
ZNP, không làm sniffer, không nạp được qua USB. Muốn dùng nó thì vẫn phải sửa
được đường debug (đo VOM tại chân IC như §6 T2, hoặc hàn dây trực tiếp lên
P2_1/P2_2/RESET_N của IC).

## 4. Triệu chứng gốc (baseline)

`results/chip2-baseline.json`, firmware Pico hiện tại (`pico-flasher`):

```
ping     : PONG PICO_CCDBG 1
levels   : PINS DD(dc0)=1 DD(dc1)=1 DD(rst1)=1 DD(rst0)=1     ← DD luôn 1
identify : ERR identify                                        ← không có ID/REV/IEEE
```

- Đồng hồ vạn năng: 4 dây GND/DC/DD/RESET **thông 100%** Pico ↔ board.
- `I` (bên trong kéo RESET) **không** làm `/dev/ttyACM1` biến mất → theo lý
  thuyết RESET phải làm chip khởi động lại và USB rớt ra vài chục ms.
- DD luôn 1 ⇒ hoặc DD không tới chân chip, hoặc chip không đáp lại (không vào
  debug mode).

⇒ Còn 2 khả năng, phải tách bằng đo: (a) dây/pad của **board này** không nối
đúng chân trong chip, (b) chip không chấp nhận tốc độ xung/thời điểm vào debug.

## 5. Bộ đồ nghề

| File | Việc |
|---|---|
| `probe.py` | hỏi Pico: `P`, `PINS`, `G`, `I`; tùy chọn `--slow US`, `--drive RST DC`; lưu `results/<label>.json` |
| `slowpico/` | bản firmware Pico **riêng** cho việc chẩn đoán, thêm lệnh `PINS`, `DRIVE`, `SENSE`, `N <us>`, `RST`; build bằng `./build.sh` → `slowpico/build/slowpico.ino.uf2` |

Lệnh mới của `slowpico` (không có trong bản đang chạy):

| Lệnh | Ý nghĩa |
|---|---|
| `PINS` | in chính xác GPIO firmware đang điều khiển (`RESET=GP10 DC=GP11 DD=GP12`) |
| `DRIVE <rst> <dc>` | **giữ** mức 2 chân ra (0/1) — để đo bằng VOM hoặc để kéo RESET lâu |
| `SENSE` | đọc mức hiện tại của DD/DC, không kéo chân nào |
| `N <us>` | nửa xung debug clock 1…50 µs |
| `RST` | vào debug mode thủ công: RESET=0 **15 ms**, 2 xung DC (nửa xung 10 µs) trong lúc RESET=0, thả RESET=1, chờ 2 ms |

## 6. Trình tự test (làm đúng thứ tự, mỗi bước ghi kết quả)

### T1 — A/B trên cùng dây, cùng Pico (không cần nạp lại Pico)
1. Cắm **chip #1** (con tốt) vào đúng bộ dây đó → `python3 probe.py --label chip1`
2. Cắm **chip #2** vào → `python3 probe.py --label chip2`
3. So 2 file trong `results/`.

- chip #1 ra `ID B5 REV … IEEE …` ⇒ Pico + dây + firmware OK ⇒ lỗi nằm ở chip #2.
- chip #1 cũng `ERR identify` ⇒ lỗi ở dây/Pico, không phải chip → dừng, sửa dây.

### T2 — kiểm tra lại RESET/DC bằng cách giữ mức (cần nạp `slowpico`)

Test nhanh ở trên đã chứng minh RESET thông; bước này kiểm tra **DC** và xác
nhận lại RESET bằng cách giữ mức thật lâu rồi đo bằng đồng hồ.
```bash
python3 probe.py --drive 0 0          # giữ RESET=0
lsusb | grep 0451                     # chip #2 phải BIẾN MẤT
python3 probe.py --drive 1 1          # thả RESET
sleep 2; lsusb | grep 0451            # phải hiện lại
```
- Không biến mất ⇒ **RESET không tới chân chip** (dù VOM thông: pad header không
  nối vào chân, hoặc nối qua trở/thứ khác). Đo trực tiếp tại chân RESET_N của chip.
- Biến mất/hiện lại ⇒ RESET OK, nghi vấn dồn vào DD/DC hoặc tốc độ.

### T3 — Giả thuyết timing (H1)
```bash
python3 probe.py --slow 10 --label chip2-slow10
python3 probe.py --slow 20 --label chip2-slow20
python3 probe.py --slow 5  --label chip2-slow5
```
Ra `ID …` ở một mức nào đó ⇒ chip rev cũ cần clock chậm, chốt mức đó và nạp
firmware luôn.

### T4 — Giả thuyết Debug Lock (H2)
Chỉ làm được **sau khi** T2/T3 cho identify. Khi đó:
```bash
python3 ../pico-flasher/cc_flash.py --port /dev/ttyACM0 info   # xem LOCKED 0/1
python3 ../pico-flasher/cc_flash.py --port /dev/ttyACM0 erase   # CHIP_ERASE gỡ lock
```
Lưu ý: lock bit trên CC2531 chỉ chặn **đọc nội dung flash**; `GET_CHIP_ID` vẫn
trả lời, nên "không phản hồi gì" **không** phải lock.

### T5 — Xác định loại chip (128 KB hay 256 KB)
Sau identify: `Z 256` + `I` lại. Nếu ID/flash size đổi so với `Z 128` thì đây là
bản 256 KB và phải dùng nhánh xử lý khác khi nạp firmware của ta.
