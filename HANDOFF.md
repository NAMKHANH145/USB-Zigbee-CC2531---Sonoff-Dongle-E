# Bàn giao: nối node CC2531 vào z2m qua Sonoff Dongle-E

Tài liệu này để một agent khác tiếp quản mà không phải đoán lại. Mọi con số đều
từ phép đo trên chip/log; phần nào chỉ là giả thuyết đều nói rõ.

## 1. Đích

```
Node tự viết (CC2531, firmware của ta)
  → MAC association → Zigbee (PAN 0x1A62, kênh 11)
  → Sonoff Dongle-E (NCP EmberZNet 8.0.3) → z2m → MQTT
```

**Trạng thái: CHƯA ĐẠT.** Node gửi đúng Association Request, coordinator ACK nhưng
**không bao giờ** trả Association Response, không `childJoinHandler`, không
`trustCenterJoinHandler`, child table luôn trống.

## 2. Phần cứng và cổng (kiểm tra lại mỗi phiên — USB có thể đánh số lại)

| Thiết bị | Nhận dạng | Cổng |
| --- | --- | --- |
| Pico (nạp/đọc chip qua debug) | `2e8a:000a` | `/dev/ttyACM0` (từng là ACM1) |
| Module CC2531 trên Pico | IEEE `00:12:4B:00:09:F0:BD:63` | qua Pico |
| Sonoff Dongle-E | `Itead Sonoff Zigbee 3.0 USB Dongle Plus V2` | `/dev/ttyUSB0` |
| TI CC2531 "USB CDC" (không nói MT) | `0451:16a8`, serial `0X00124B001CD4F30A` | `/dev/ttyACM1` |
| Node gốc (vẫn chạy firmware cũ) | IEEE `00:12:4b:00:0f:eb:81:c6` | không enumerate |

`ls -l /dev/serial/by-id/` là nguồn sự thật về cổng; `chip_read.py` có `--port`.

## 3. Những gì ĐÃ chứng minh (kèm số đo)

1. **Node phát/nhận tốt.** Beacon request → coordinator trả beacon 26 byte
   (`00 80 … 62 1A 00 00 CFFF … 00 22 84 11 22 …`), decode: PAN `0x1A62`, src
   `0x0000`, superframe `0xCFFF` (permit = 1) hoặc `0x4FFF` (permit = 0), capacity
   `0x84` = end-device capacity TRUE / depth 0 / router TRUE.
2. **Association Request đúng chuẩn**, 19 byte, ví dụ đo được on-air:
   `23 C8 D2 62 1A 00 00 62 1A C6 81 EB 0F 00 4B 12 00 01 8C`
   (FCF `0xC823`, dst PAN `0x1A62`, dst `0x0000`, src PAN, src IEEE, cmd `0x01`, cap).
3. **ACK là của coordinator.** Cùng một boot: PAN `0x1A62` → ACK, PAN `0x1A63`
   (không ai) → không ACK, PAN `0x1A62` → ACK (`ackmask 0x05`). Firmware ta mặc
   định `LOCAL_ADDRESS 0x1234` nên không module nào khác ACK được frame gửi `0x0000`.
4. **Permit có lúc THẬT SỰ mở**: beacon `0xCFFF` đo được vài lần, kể cả *cùng lúc*
   với một lần join thất bại. Có lúc beacon trả `0x4FFF` dù z2m báo `status: ok`
   — nguyên nhân chưa rõ, nhưng không phải nút thắt.
5. **Không phải hết chỗ**: child table `0/32`.
6. **Không phải TC key cũ**: `clearKeyTable` + `clearTransientLinkKeys` +
   `form_network` mới + `permitJoining(180)` → vẫn NO JOIN, không callback.
7. **Không phải z2m**: host tự viết lại toàn bộ bằng bellows (`pc/ezsp_clean_join.py`)
   → cùng kết quả.
8. **Không phải firmware NCP cũ**: đã nâng 7.4.4.0 → **8.0.3.0 build 581**
   (`zbdonglee_zigbee_ncp_8.0.3.0_sw_flow_115200.gbl`) → vẫn vậy.
9. **Không phải biến thể request**: cap `0x84/0x88/0x8C/0xC8`, src PAN `0xFFFF`,
   frame version 1, đích = IEEE coordinator — tất cả đều ACK, không response.
   PAN ID compression (FCF `0xC863`) thì **không được ACK**.
10. **Không phải thiếu ACK của joiner**: `firmware_128k_resumerx.hex` nghe bằng
    filter thật + auto-ACK sau khi gửi (`step_dbg[3]=0`) → vẫn im lặng.
11. **Cửa sổ nghe thật sự promiscuous**: bắt được cả frame unicast `dst 0x0000`
    của module khác, nên nếu coordinator có trả lời thì đã thấy.

## 4. Công cụ trong `pc/` (dùng venv `pc/.ezspvenv`)

Tạo lại venv khi mất: `python3 -m venv pc/.ezspvenv && pc/.ezspvenv/bin/pip install bellows pyserial universal-silabs-flasher`

| File | Việc |
| --- | --- |
| `chip_read.py` | Đọc `node_status/assoc_cnt/assoc_log…` **với địa chỉ lấy từ ELF hiện tại** (`--halt`, `--reset --wait N`). Bắt buộc dùng file này, xem pitfall 1. |
| `ncp_children.py` | Dump 32 slot child table + network params qua EZSP (phải `docker stop zigbee2mqtt` trước). |
| `ezsp_coord.py` | Tự form mạng đúng tham số + permit + in mọi callback. |
| `ezsp_clean_join.py` | Xoá key table, form mạng mới, permit, reset node, in callback + child. |
| `mt_znp.py` | Thử bắt tay MT với dongle TI (hiện không trả lời ở mọi baud). |

## 5. Lệnh thường dùng

```bash
# build firmware (chạy trong project root cc2531-node)
docker run --rm -e PYTHONPATH=/pydeps -e GIT_CONFIG_COUNT=1 \
  -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
  -v "$PWD":/work -v /tmp/pydeps:/pydeps -v /home/namkhanh/miniconda3:/home/namkhanh/miniconda3 \
  -w /work/stack build-env:1 /home/namkhanh/miniconda3/bin/python3 \
  tools/llvm/firmware.py --tools ../llvm-toolchain/bin --llvm-src ../llvm-src \
  --output /work/build-assoc --board external --image join --variant app --app ../app-128k-assoc
# hex: build-assoc/firmware.hex

# nạp qua Pico
/home/namkhanh/miniconda3/bin/python3 pico-flasher/cc_flash.py --port /dev/ttyACM0 flash <hex>

# permit join (tối đa 254 s!)
docker exec zigbee-mosquitto mosquitto_pub -t zigbee2mqtt/bridge/request/permit_join -m '{"time":200}'

# đọc trạng thái chip (reset + chạy 20 s + halt)
pc/.ezspvenv/bin/python pc/chip_read.py --cwd cc2531-node --elf cc2531-node/build-assoc/firmware.elf --reset --wait 20 --halt
```

## 6. Bẫy đã gặp (đừng lặp lại)

1. **Địa chỉ symbol thay đổi mỗi build.** Đọc `X 0xB72` của build cũ trả về byte
   *hợp lệ nhưng vô nghĩa*. Luôn dùng `chip_read.py`.
2. `permit_join` > 254 s → z2m trả `status: error`, join KHÔNG mở.
3. `/tmp` có thể bị dọn giữa phiên: mất `/tmp/pydeps` (build lỗi `No module named
   elftools`) và `/tmp/ezspvenv`. Cài lại:
   `docker run --rm -v /tmp/pydeps:/pydeps build-env:1 chown -R 1000:1000 /pydeps` rồi
   `pip install --target /tmp/pydeps pyelftools`.
4. Cache build `build-assoc/<hash>` do root tạo; xoá bằng container:
   `docker run --rm -v "$PWD":/work build-env:1 rm -rf /work/build-assoc/<hash>`.
   Cache hỏng gây `FileNotFoundError: receipt.json`.
5. z2m có thể chết vì `MQTT failed to connect`; restart `zigbee-mosquitto` rồi `zigbee2mqtt`.
6. Sau khi nạp NCP Sonoff, USB đánh số lại (Pico sang `ttyACM0`).
7. Luôn kiểm tra exit code từng bước (`&&` sau pipeline `| tail` che lỗi — đã một lần
   nạp nhầm hex cũ).

## 7. Việc tiếp theo, xếp theo tỉ lệ đạt

1. **Coordinator khác hoàn toàn** (khuyến nghị số 1): nạp firmware **TI Z-Stack 3.0.2
   coordinator** cho một CC2531 rồi chạy z2m với `adapter: zstack`.
   - Image: `Koenkk/Z-Stack-firmware` → `coordinator/Z-Stack_3.0.x/CC2531_20201127.zip`
     (`CC2531ZNP-Prod.hex`), nạp bằng `pico-flasher/cc_flash.py` như hex của ta.
   - `configuration.yaml`: `serial: {adapter: zstack, port: /dev/ttyACM?}`.
   - Nếu node join được ⇒ lỗi ở NCP Sonoff; nếu vẫn không ⇒ lỗi ở firmware ta.
2. **Sniffer độc lập**: module CC2531 thứ ba, firmware nghe promiscuous in frame qua
   USB CDC, chạy song song để xác nhận byte on-air và thời điểm coordinator im lặng.
3. **Tự viết coordinator** (đường "custom" nếu không muốn firmware có sẵn). Stack đã
   có: `mac_radio` (TX/RX/ACK), `radio_autoack`, `aes`, `ccm_star`, `security_keys`,
   `nwk_frame`, `zdo_*`, `zcl_*`, `mac_association` (**chỉ phía joiner**),
   `nwk_beacon` (payload). Cần thêm:
   - `nwk_beacon`: trả beacon khi nhận beacon request (superframe `0xCFFF` khi permit).
   - `mac_coordinator`: nhận Association Request (`cmd 0x01`), cấp short address
     (bảng 1–8 child), gửi Association Response (`cmd 0x02`, dst = IEEE joiner,
     ACK request, short + status `0x00`).
   - Key transport: APS command `Transport-Key` (cmd `0x05`), NWK secured với
     **TC link key well-known** (`5a 69 67 42 65 65 41 6c 6c 69 61 6e 63 65 30 39`),
     key id 1; sau đó joiner coi như đã join và gửi Device_annce secured bằng NWK key.
   - Nhận frame secured bằng NWK key (`01 03 05 … 0d`), in ra USB CDC.
   - Ước lượng: 1–2 ngày công; RAM 8 KB là ràng buộc thật.
4. **Bỏ MAC association**: không khả thi — coordinator drop frame secured từ short
   address lạ (đã thử Device_annce, không có log bên z2m).

## 8. Trạng thái mã nguồn

- Repo `cc2531-node/app-128k-assoc`: HEAD `651d741`. `assoc_plan[]` trong `src/main.c`
  là bảng biến thể (cap, src PAN, version, dst ext, poll, dst PAN lạ, compression,
  resume_rx) — sửa bảng này là đổi thí nghiệm, không cần sửa logic.
- `README.md` (cùng thư mục này) mục 13.8–13.14 là nhật ký đo đầy đủ; 13.9–13.11
  ghi cả những kết luận SAI đã bị đính chính (địa chỉ symbol cũ, "permit luôn 0").
- Firmware đang nạp: `build-cdc-final/firmware_128k_resumerx.hex`.
- z2m: NCP 8.0.3, mạng PAN `0x1A62` kênh 11, ext PAN `11..88`, 0 device.

---

## 9. Tiến triển 03/12/2026 — coordinator tự viết (app-coord, commit cfa2e36)

Đã sửa 3 lỗi thật và chứng minh đủ 4 khâu của Giai đoạn 1 **bằng self-test trên chính chip**,
không cần module node thứ hai:

| Khâu | Bằng chứng đo được |
|---|---|
| 1.1 Beacon | khung 26 byte `00 80 … 62 1A 00 00 CFFF … 84 11..88 00 00 00 00` |
| 1.2 Association | `SELFTEST ASSOC` → `63 C8 01 62 1A C6 81 EB 0F 00 4B 12 00 00 00 02 01 00 00`; `child_count=1`, short `0x0001`, status `0` |
| 1.3 Transport-Key | `coord_status[5]=CCM_STAR_OK`; khung 62 byte, `61 88 02 62 1A 01 00 … 08 01 01 00 00 00 01 03 2D …` |
| 1.4 Secured RX | `coord_status[6]=1`, `sec_out = 02 04 AA 55` đúng plaintext đã tự đóng gói |

Lỗi đã sửa trong `app-coord/src/main.c`:

1. `handle_mac_command` đọc `cmd = body[7]` cố định → sai với Association Request (src IEEE 8 byte)
   nên cmd nằm ở offset 17. Đã thay bằng `mac_cmd_offset()` parse theo FCF.
2. `plain[16]` nhưng ghi `memcpy(&plain[20], child_ieee, 8)` → tràn 12 byte. Đã đổi `plain[28]`.
3. `mac_radio_stop()` gọi 1 lần không đưa radio về `STOPPED`, và `DMA1CFG=0x0008` do radio để lại
   → AES báo `CCM_STAR_AES / AES_UNSUPPORTED_STATE`. Đã thêm `radio_off()` lặp tới STOPPED và xoá
   DMA1CFG trước CCM (đúng cách node firmware đã làm).

Build: `build-coord18`, `AUDIT_OK`, `stack_demand` trong ngưỡng 128, code ~30,8 KB / XDATA ~3,8 KB
→ F128 vẫn dư nhiều, chưa cần bản 256 KB (Giai đoạn 3).

### Còn chặn (phần cứng, không phải code)

- Chỉ có 2 module CC2531: một đang làm coordinator trên dây debug Pico (`/dev/ttyACM0` là Pico),
  một là TI USB CDC `/dev/ttyACM1` đang chạy firmware demo CDC. **Không có module thứ ba làm node**,
  và coordinator không enumerate USB CDC ra host để host Python đọc.
- Muốn nghiệm thu trực tiếp (log `JOIN <ieee> <short>` + ZCL report trên không trung):
  1. dây debug đang cắm vào module coordinator → chuyển sang module USB `/dev/ttyACM1`,
     nạp firmware node `app-128k-assoc` (hoặc bản node cuối) vào đó;
  2. cắm dây debug lại vào module coordinator (Pico), nạp `build-coord18/firmware.hex`;
  3. để node boot, đọc log node qua `/dev/ttyACM1`, đọc `coord_status`/`captured` qua Pico `X`.
- `pc/coord_host.py` đã viết và syntax OK, nhưng chưa chạy end-to-end vì lý do trên.

Không có 3 bước trên thì chưa nói "node join được" — self-test chỉ chứng minh logic đúng byte,
chưa chứng minh trên không trung.

---

## 10. Sonoff làm sniffer — đã làm được, có bằng chứng trên không trung

Không cần module CC2531 thứ ba. Đã tìm và flash firmware sniffer cho chính **SONOFF Zigbee 3.0
USB Dongle Plus-E**:

- Nguồn: `ErkSponge/Sniffer_802.15.4_SONOFF_USB_Dongle_Plus_E`
  (file `Output/.../Sniffer_802.15.4_SONOFF_USB_Dongle_Plus_E.gbl`, 41.008 B,
  sha256 `d49699008cdc8ff4ef1d89040e88934d125443aae808e64d41fe0dcfd7da1fcc`).
- File tải về: `firmware/Sniffer_802.15.4_SONOFF_USB_Dongle_Plus_E.gbl`.
- Bản NCP để khôi phục đã tải trước: `firmware/zbdonglee_zigbee_ncp_8.0.3.0_sw_flow_115200.gbl`
  (từ `darkxst/silabs-firmware-builder` release `20250627`, 237 KB).

Lệnh flash (đúng hướng dẫn NabuCasa cho Dongle-E):

```bash
PY=".../pc/.ezspvenv/bin/python"
$PY -m universal_silabs_flasher --device /dev/ttyUSB0 --bootloader-reset rts_dtr \
    flash --firmware firmware/Sniffer_802.15.4_SONOFF_USB_Dongle_Plus_E.gbl
```

**Baud phải là 1000000** (không phải 115200). Firmware in mỗi frame 1 dòng JSON:
`{"L":27,"Q":...,"R":-80,"C":11,"S":"..."}`. Script đọc/lọc: `pc/sniffer_capture.py`.

Bằng chứng đo được (coordinator `build-coord18` chạy trên module Pico, Sonoff thu):

```text
{"L":27,"Q":255,"R":-80,"C":11,"S":"0080F0621A0000FFCF000022841122334455667788000000003B60"}
{"L":27,"Q":251,"R":-78,"C":11,"S":"0080F3621A0000FFCF0000228411223344556677880000000071F2"}
...
$ pc/.ezspvenv/bin/python pc/sniffer_capture.py --seconds 6 --pan 621A --superframe FFCF
total=18 matched=17
```

Decode: FCF `0080` = beacon, seq tăng dần, PAN `621A` = `0x1A62`, src `0000`,
superframe `FFCF` = `0xCFFF` (permit join mở), capability `84`, extended PAN `11..88`.
RSSI -77…-81 dBm trên kênh 11 → **beacon của firmware ta có mặt trên không trung và được một
thiết bị khác nhận được**, không phải chỉ TX_DONE trong driver.

Giới hạn vẫn giữ nguyên: sniffer chỉ **nhận**, không gửi Association Request. Phản diện
`JOIN <ieee> <short>` + ZCL report vẫn cần module node; self-test ở mục 9 đã chứng minh logic,
phần trên không trung của 2 khâu đó chưa có.

### Khôi phục NCP khi xong sniffer

```bash
$PY -m universal_silabs_flasher --device /dev/ttyUSB0 --bootloader-reset rts_dtr \
    flash --firmware firmware/zbdonglee_zigbee_ncp_8.0.3.0_sw_flow_115200.gbl
```

Hiện Sonoff đang giữ firmware sniffer (chưa khôi phục) để tiếp tục đo. z2m không chạy trong
lúc này.

---

## 11. Thử luồng PC → USB CDC → Zigbee → Sonoff → PC (chưa xong)

Đã chuẩn bị phía nhận: Sonoff khôi phục NCP 8.0.3, z2m chạy, converter `cc2531_uart.js` load,
`permit_join` đã mở (`status: ok`, network opened).

Phía gửi thử 2 cách, đều chưa có device join (`z2m: Currently 0 devices`):

1. Pico flash sketch `sketch-usbttl` (GP0/GP1 ↔ UART), CC2531 flash `firmware_p10.hex` → gõ
   `hello` qua `/dev/ttyACM0` → **không có byte nào từ CC2531 UART**. Đúng cái `README-CDC.md`
   đã ghi: "CHƯA có đường UART → ZCL" — dây UART P1.4/P1.5 không nối ra Pico.
2. Quay lại Pico CCDebug, thêm lệnh `Y <addr> <hex>` ghi XDATA, flash bank0 của
   `build-uart-elf/firmware.hex`, bơm trực tiếp `hello` vào `rx_buf=0x178D`, `rx_head=5`,
   `rx_tail=0` rồi `S` resume → vẫn không join.

Nguyên nhân xác định được: `firmware_p10.hex` / `build-uart-elf/firmware.hex` có **4 bank**
(extended address 0..3, tận cùng 0x3B18D ≈ 236 KB), trong khi module đang dùng là **F128**
(`FLASH_KB 128`). `cc_flash.py` ghi cả 4 bank nên lỗi `ERR write` ở 0x20000; khi chỉ ghi bank0
thì firmware không chạy đủ (không join). Muốn đi luồng này cần **build lại firmware text CDC
dạng 1 ảnh ≤128 KB** (tái dùng stack từ `app-128k-assoc`, chỉ thêm đọc CDC → ZCL report).

Trạng thái hiện tại: Pico = CCDebug (đã có lệnh `Y`); CC2531 = CDC bank0 (không dùng được);
Sonoff = NCP 8.0.3 + z2m; `permit_join` đang mở. Muốn quay lại bản coordinator:
`python3 cc2531-node/pico-flasher/cc_flash.py --port /dev/ttyACM0 flash cc2531-node/build-coord18/firmware.hex`.

---

## 12. Kết quả đo 03/12/2026 — sửa firmware node, vẫn CHƯA end-to-end

### 12.1 Phần cứng (đo lại, không suy)

```
Bus 003 Device 077: ID 2e8a:000a Raspberry Pi Pico        -> /dev/ttyACM0
Bus 003 Device 016: ID 10c4:ea60 CP210x (Sonoff Dongle-E)  -> /dev/ttyUSB0
```

`P` → `PONG PICO_CCDBG 1`; `I` → `ID B5 REV 24 FLASH_KB 128 IEEE C681EB0F004B1200 LOCKED 0`.
**Không có module CC2531 nào enumerate USB CDC** (`1234:5678` hoặc `0451:16a8` đều vắng mặt).
Vì vậy đường **PC → USB CDC của chính module** hiện không tồn tại; chỉ có dây debug Pico.
Mọi byte gõ từ PC trong lần này đều không đi vào chip — không được coi là luồng text.

### 12.2 Build — PASS / AUDIT_OK, một ảnh, vừa F128

App `app-128k-assoc`, commit `9f01caa`. Lệnh build theo mục 5, output `build-assoc-final`.

```
BUILD_OK, stack demand 71/128 PASS, AUDIT_OK
hex_sha256 888c9a3b00b7fd92f07f72c1b489bf3cc1689c632d7030eded0d2f52114db998
records 1930, banks [0], highest 0xda30, extent 0xda30 << 0x20000
```

Flash qua Pico: `VERIFY OK`, đúng IEEE `C681EB0F004B1200` trên chip.

### 12.3 Ba lỗi thật đã sửa (có bằng chứng đo)

1. **AES/DMA1CFG.** Ảnh cũ: `ccm=05` (`CCM_STAR_AES`), `aes=04`
   (`AES_UNSUPPORTED_STATE`), `NS_REPORT=01`, `sent=0` — không frame secure nào được gửi.
   `app-coord` đã xoá `DMA1CFG` trước CCM (commit `cfa2e36`), node thì chưa.
   Sửa lần đầu theo từng lần gửi → lần đầu OK, **lần hai lại hỏng**: `aes.c`
  expects DMA1CFG vẫn trỏ `aes_dma1` sau khi `aes_used=1`. Sửa đúng: xoá **một lần**
   trong `main()` sau `mac_radio_init()`. Kết quả: `ccm=00`, `aes=00`, `sent=02`.
2. **Độ dài payload ZCL.** Giải mã frame trên không trung thấy
   `... 18 01 0A 00 00 29 41 20 0F 00 4B 12`: `0x2041` = `0x2000|'A'` đúng,
   nhưng dư 4 byte rác từ Device Announce. `report()` truyền 20 thay vì 16.
   Sửa → `NS_LEN=0x14` (16 payload + 4 MIC), trước đó `0x18`.
   `pc/coord_host.py` cũng đổi ngưỡng `len(payload) >= 15` cho khớp.
3. **Độ dài payload ZDO.** Device Announce giải mã được 22 B với cluster `0x0013`
   lặp lại ở giữa payload. Sửa thành 20 B chuẩn: seq, short, IEEE(8), capability.
4. **Công cụ đo sai.** `I` = reset **và halt** (`ccdbg_identifyChip` → `ccdbg_reset`).
   `chip_read.py --reset --wait` trước đây không gửi `S`, nên đọc RAM cũ của lần chạy
   trước. Đã sửa thành `I → D → S → wait → H → X`. Mọi số liệu mục 12 dùng quy trình này.

### 12.4 Bằng chứng trên không trung (sniffer Sonoff, đã khôi phục NCP)

Stop z2m → flash `firmware/Sniffer_802.15.4_SONOFF_USB_Dongle_Plus_E.gbl` (1 Mbaud)
→ reset node 3 lần → `pc/sniffer_capture.py --seconds 45 --pan 621A`.

```
total=16 matched=11
23C8F6 621A0000 621A C681EB0F004B1200 01 88   ASSOC_REQ (cap 0x88)
23C8F7 621A0000 621A C681EB0F004B1200 01 84   ASSOC_REQ (cap 0x84)
4198E0 621AFFFF 3412 0802FDFF3412 01BE 25 ...  DEVICE_ANNOUNCE broadcast, NWK FCF 0x0208
6198F9 621A0000 3412 080200003412 01BE 25 ...  ZCL report unicast tới 0x0000
```

RSSI −64…−69 dBm, kênh 11. Giải CCM* bằng key backup, bỏ 2 byte FCS:
plaintext report `00 01 02 04 04 01 01 01 18 01 0A 00 00 29 41 20` → cluster `0x0402`,
attr `0x0000`, type int16, giá trị `0x2041` = `'A'`.
**Đây là bằng chứng frame thô do thiết bị thứ hai nhận được, không phải text đã tới z2m.**

### 12.5 Điểm chặn vẫn còn

- Node nhận MAC ACK (`assoc_cnt ack3=2`) nhưng **không có Association Response**:
  `assoc_st=FF`, `local_address` vẫn `0x1234`, sniffer **0 frame `63C8`** trong 45 s.
- z2m: `Network up`, `Network opened`, `permit_join status: ok`, beacon node nghe
  thấy `0xCFFF` (permit=1) — nhưng `database.db` vẫn **0 device records**,
  MQTT chỉ có `bridge/#`, không topic text.
- Thiết bị join không được chứng minh ⇒ **KHÔNG được claim luồng text chạy**.
- Thiếu phần cứng: chỉ 1 CC2531 trên dây debug + 1 Sonoff NCP. Muốn nghiệm thu
  `JOIN <ieee> <short>` + ZCL decode cần module CC2531 thứ hai cho `app-coord`
  (build-coord18, commit `cfa2e36`), hoặc cắm cáp USB module để có CDC thật.

### 12.6 Trạng thái khôi phục

Sonoff đã nạp lại `zbdonglee_zigbee_ncp_8.0.3.0_sw_flow_115200.gbl`,
z2m chạy lại bằng `./start.sh sonoff`. Pico vẫn là CCDebug; CC2531 đang giữ
`build-assoc-final/firmware.hex`. Không restore tag/backup nào khác.

---

## 11. 05/12/2026 — đo được frame, sửa MAC ACK, còn chặn ở Trust Center

**Công cụ mới (đã commit `92a71fe` trong `app-128k-assoc`):**

- `src/usb_tx.c` — nửa **bulk IN (EP2)** của CDC mà `usb_cdc.c` khai báo nhưng chưa
  làm. Lý do: Pico `X <addr>` chạy `MOVX A,@DPTR` và trả **0 cho mọi địa chỉ XDATA**
  trên CC2531 này (đã thử ghi/đọc lại), nên `chip_read.py` luôn đọc ra số 0.
  Giờ mọi frame nhận được in ra `/dev/ttyACM1`: `AR <len> <hex>`, `FJ <len> <hex>`,
  `DG <phr> <cnt> <bytes_read> <rssi> <corr>`, `NS`/`CNT` sau khi assoc.
- `DG` là bằng chứng frame **45 byte là thật**, không bị cắt: PHR = `0x2F` = 47 byte
  (45 + FCS 2). Bỏ hẳn giả thuyết truncation.
- Đã **xoá** `nwk_join()` (NWK command id `0xC8` không tồn tại) và `announce()` khỏi
  đường boot (`SKIP_UNSECURED_JOIN_FRAME 1`) — frame rác đó là nghi phạm số 1 khiến
  coordinator trả NWK Leave.

**Đã sửa và đo được:** ACK. Trước đây Association Response bị coordinator gửi **4 lần**
(không hề được ACK); ACK bằng phần mềm không kịp `macAckWaitDuration` = 864 µs. Nay các
cửa sổ nghe chạy trong state RX của driver (`FRMCTRL0 = 0x60` = AUTOACK|AUTOCRC), nên
AR **chỉ còn 1 lần** và mọi frame sau đó cũng chỉ 1 lần ⇒ phần cứng đã ACK đúng hạn.

**Còn chặn:** Sonoff (EmberZNet 8.0.3) vẫn **không** nhận thiết bị:
- MAC association thành công (AR status `0x00`, cấp short address, ví dụ `0x2135`);
- nhưng **không có** `trustCenterJoinHandler`, **không có** APS Transport Key trong 20 s;
- thay vào đó coordinator gửi 1 frame unicast 45 byte + 1 broadcast 45 byte, rồi im.

**Bước tiếp theo cụ thể**

1. `pc/ezsp_coord_key.py`: đã điền `preconfiguredTrustCenterEui64 = 00..00` nên
   `setInitialSecurityState(... TRUST_CENTER_GLOBAL_LINK_KEY)` nay trả **OK** (trước đó
   bị từ chối), và đã đặt thêm `TC_REJOINS_USING_WELL_KNOWN_KEY_POLICY = ALLOW_JOINS`.
   **Vẫn không join**: cùng một kết quả (AR 1 lần, 1 frame 45 byte unicast, không
   `trustCenterJoinHandler`, không Transport Key) với cả `ezsp_coord_key.py` lẫn z2m
   (z2m có `IMPORT_TRANSIENT_KEY` cho `FF..FF`). Vì z2m là TC chuẩn mà vẫn từ chối,
   lỗi nằm ở phía thiết bị (joiner), không phải policy của coordinator.
2. Nghi vấn còn lại ở phía joiner: TC chỉ gửi network key cho thiết bị mà nó coi là
   "đã xác thực"; thiết bị thật còn gửi chuỗi APS `Request Key`/`Verify Key` mà firmware
   hiện tại không có.
3. Nếu vẫn bị từ chối: đường chắc chắn nhất còn lại là **nạp Z-Stack ZNP coordinator cho
   CC2531 và cho z2m chạy `adapter: zstack`** (mục 7.1 ở trên) — đổi kiến trúc, Sonoff
   không còn là coordinator.


---

## 12. 05/12/2026 — join đã thông, nonce đã đúng; còn chặn ở phía NCP nhận

**Đã đạt:** với Capability `0x80` (Sleepy End Device) thay cho `0xC8`, z2m nhận thiết bị:

```
ezspTrustCenterJoinHandler: newNodeId=0x125E status=STANDARD_SECURITY_UNSECURED_JOIN
                            policyDecision=USE_PRECONFIGURED_KEY
bridge/event: device_joined 0x00124b000feb81c6
```

**Lỗi nonce đã sửa (commit sau `a030d4d`):** 4 byte Frame Counter trong CCM* nonce phải
**LSB-first**, y hệt thứ tự trong Auxiliary Security Header. Trước đó firmware ghi
MSB-first nên MIC sai 100%. Kiểm chứng trên host bằng `cryptography.AESCCM` với frame
thô in ra từ telemetry `TXF`:

- nonce = `ExtAddr(LE) || counter(LE) || 0x2D`, AAD = 8 byte NWK header ⇒ **MIC OK**;
- plaintext giải ra đúng `00 01 02 04 04 01 01 01 | 18 tsn 0A 0000 29 <value>`.

**Còn chặn:** frame đã đúng chuẩn nhưng NCP của Sonoff vẫn không đưa lên host
(không `incomingMessageHandler`, không log z2m nào), trong khi radio báo `TX_DONE`
cho mọi frame. Nghi vấn còn lại: child/replay bookkeeping phía Ember sau nhiều lần
reset (mỗi boot counter lại bắt đầu từ 0x400) — không thể sửa dứt điểm khi image
không lưu NV.

**Khuyến nghị:** chuyển sang Z-Stack ZNP 128 KB của TI (mục 7.1) — stack TI tự làm
toàn bộ Association/Transport Key/Device Announce, PC chỉ gửi `AF_DATA_REQUEST`.
Telemetry `TXF`/`TX`/`FJ` trong `usb_tx.c` giữ nguyên giá trị để debug tiếp.


---

## 13. 05/12/2026 — firmware đã đúng byte nhưng EmberZNet vẫn không nhận

**Đã làm trong phiên này (commit cuối trong `app-128k-assoc`):**

| Thay đổi | Vì sao |
|---|---|
| nonce counter **LSB-first** | MIC trước đó sai 100%; nay host `AESCCM` xác thực đúng |
| `service_poll()` poll keepalive ~0.5 s | thiết bị khai báo Sleepy mà không poll ⇒ parent xóa child entry |
| MAC FCF `0x8861` (frame version 0) | trước là version 1, khác mọi frame Ember phát |
| retry associate + `idle_poll(300ms)` | boot rơi vào burst broadcast ⇒ CCA_BUSY, node nói từ 0x1234 |
| chặn `report()` khi chưa assoc | in `ERR_NO_ASSOC`, không phát frame rác |
| `TXF` telemetry | in frame đã seal để kiểm chứng MIC bằng `cryptography.AESCCM` |
| PAN mới `0x1A63` + ext PAN `…99` | xóa sạch bảng NCP để loại trừ state cũ |

**Bằng chứng cuối:** node assoc OK (short `0xD79C`), gửi ZDO announce + report, radio
`TX_DONE` cho mọi frame, MIC hợp lệ theo AESCCM trên host, **nhưng** z2m không có
`incomingMessageHandler` nào từ node (chỉ có broadcast loopback của chính nó).

**Điều không đọc được:** `bellows` không expose `getKeyTableEntry`, còn `getChildData`
trả về dữ liệu mẫu (eui `00:00:00:34:…`) ⇒ không kiểm tra được child table qua EZSP.

**Khác biệt còn lại duy nhất:** EmberZNet gửi security-control `0x28` (level=0 theo
spec) trong khi firmware gửi `0x2D` (level=5). Nếu Ember hiểu key-id=1 là "có thêm
1 byte Key Sequence Number" thì aux header của ta bị lệch 1 byte và frame bị drop ngay
ở NWK — khớp với việc ta cũng không giải mã được frame của nó bằng mọi tổ hợp
nonce/AAD. Đây là thí nghiệm kế tiếp nên làm (gửi `0x28` + thêm byte key-seq 0x00).

**Fallback đã thống nhất:** Z-Stack ZNP 128 KB của TI.


---

## 14. ĐÃ THÔNG END-TO-END — nguyên nhân gốc và trạng thái bàn giao

**Nguyên nhân gốc (commit `72cb74a`):** a-data của lớp NWK security không phải
8 byte NWK header mà là **NWK header ‖ Auxiliary Security Header**, và bên trong
bản sao đó (cũng như trong nonce) Security Level phải là **mức thật 5 → `0x2D`**,
trong khi byte trên sóng vẫn là `0x28`.

Bằng chứng đo được: frame Link Status 45 B của chính Sonoff chỉ giải mã được với
`aad = 30 B` (NWK header 16 B vì có thêm 8 B source IEEE + aux 14 B đổi `0x28`→`0x2D`)
và `nonce sec = 0x2D`. Trước khi sửa, mọi frame của ta có MIC sai nên NCP drop im
lặng — không log, không counter, không `incomingMessageHandler`.

**Chuỗi hoạt động (đã kiểm chứng):**
```
/dev/ttyACM1  → usb_cdc.c  → report(): APS data + ZCL Report (cluster 0x0402,
attr 0x000A, value = 0x2000 | byte)  → NWK secured (AAD 22 B, nonce 0x2D, MIC 4 B)
→ Sonoff Dongle-E (PAN 0x1A63, ch11)  → EZSP INCOMING_MESSAGE_HANDLER (UNICAST)
→ zigbee2mqtt: "Received Zigbee message from '0x00124b000feb81c6'"
```

**Trạng thái giao:**
| Hạng mục | Đường dẫn |
|---|---|
| Firmware | `cc2531-node/app-128k-assoc/src/main.c` (commit `8a9a08f`) |
| Ảnh chính thức | `cc2531-node/app-128k-assoc/build/firmware.hex` (91 644 B, còn ~8 KB) |
| Nạp chip | `cc2531-node/pico-flasher/cc_flash.py --port /dev/ttyACM0 flash …` |
| Điều khiển z2m | `pc/z2mctl.py` |
| Gửi text | `pc/uart_text.py` hoặc `printf 'X' > /dev/ttyACM1` |
| Converter (tuỳ chọn) | `data-sonoff/external_converters/cc2531_uart.js` |

**Telemetry:** cờ `TELEMETRY_LEVEL` trong `main.c` — 1 = dòng vòng đời (mặc định),
2 = thêm hex dump từng frame khi cần debug MIC.

**Việc còn lại (không chặn đường truyền):** node chưa trả lời ZDO Interview
(`Node_Desc_req`, `Active_EP_req`, `Simple_Desc_req`, ZCL read của cluster 0x0000),
nên z2m để thiết bị ở dạng `Unknown`; muốn nó hiện là `CC2531_UART` với trường
`text` trên MQTT thì phải trả lời được các request đó (hoặc nạp sẵn entry vào
`data-sonoff/database.db`, cách đã thử và chạy được nhưng z2m sẽ interview lại
mỗi lần device đổi short address).


---

## 15. Trạng thái cuối (05/12/2026) — 2 chip đã đồng bộ

**Ảnh phát hành:** `cc2531-node/app-128k-assoc/build/firmware.hex`
(92 404 B, commit firmware `be008db`, `cc_flash.py verify` → VERIFY OK trên cả 2 chip).

| | CC2531 #1 | CC2531 #3 |
|---|---|---|
| IEEE | `00:12:4b:00:0f:eb:81:c6` | `00:12:4b:00:09:f0:bd:63` |
| USB | `1209:cc31 · TI CC2531 Zigbee 1209` | y hệt |
| Serial | `00124B000FEB81C6` | `00124B0009F0BD63` |
| Đo được | gửi `ONE` → z2m nhận (short 39823) | gửi `TWO` → z2m nhận (short 63647) |

**Những gì đã đúng (đo được, không phải suy đoán):**
1. Join `PAN 0x1A63`, channel 11, TC trả `USE_PRECONFIGURED_KEY`; node giữ child
   bằng MAC Data Request ~0.5 s.
2. NWK security: `a-data = NWK header ‖ auxiliary header` với level **0x2D**
   trong bản sao và trong nonce, byte trên sóng là `0x28`. Đây là bug gốc đã
   làm mất toàn bộ report suốt nhiều phiên — xem §13–§14.
3. Text PC → USB CDC → ZCL Report → coordinator → zigbee2mqtt: chạy trên cả 2 chip.
4. USB identity: VID `1209` (pid.codes, mã nguồn mở), PID `CC31`, product
   `TI CC2531 Zigbee 1209`, manufacturer `opencode`, serial = IEEE → by-id riêng.

**Cố tình chưa bật:** `ZDO_INTERVIEW` (0) — khi bật, giải mã trong cửa sổ poll
làm hỏng AES cho lần mã hoá sau, `report()` trả lỗi CCM. Chi tiết + cách sửa:
`PLAN.md` mục 3–4.

**Bẫy vận hành đã gặp:** sau `cc_flash.py verify`, chip bị halt (không nạp `S`),
`report()` trả `TX 01xx` (CCM) dù firmware đúng. Phải resume/reset lại.

**Dọn dẹp:** `cc2531-node` 3.3 G → 719 M (xoá 67 thư mục build, 5 app cũ; `llvm-src`
dùng sparse-checkout giữ đúng commit pinned nên build vẫn tái lập **byte-identical**).
