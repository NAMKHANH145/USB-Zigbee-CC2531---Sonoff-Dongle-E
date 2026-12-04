# PLAN — việc còn lại

Trạng thái hiện tại (đã kiểm chứng, xem `README.md` và `HANDOFF.md §15`):
join + gửi text PC → USB → Zigbee → zigbee2mqtt chạy trên **cả 2 chip CC2531**.

Hai hạng mục dưới đây **không** ảnh hưởng đường truyền dữ liệu; chúng chỉ làm
thiết bị "đẹp" hơn trong zigbee2mqtt. Bản phát hành hiện tại **cố tình tắt**
phần này để không hồi quy.

---

## 3. Verify Key / Confirm Key đúng thời điểm với Trust Center

**Hiện trạng.** `aps_key_command()` đã gửi `Verify Key` (0x07, keytype 0x04) và
`Confirm Key` (0x08, keytype 0x01) **khi nhận được Transport Key** thay vì ngay
sau Device Announce. Đã build + nạp, nhưng chưa quan sát được hiệu ứng vì trong
các lần chạy đó Trust Center không gửi Transport Key mới.

**Vì sao quan trọng.** Nếu TC không nhận được Verify Key kịp, nó log
`ezspZigbeeKeyEstablishmentHandler: status=TC_REQUESTER_VERIFY_KEY_TIMEOUT` và
giữ thiết bị ở trạng thái provisional (có thể là lý do interview bị bỏ dở).

**Cách làm.**
1. Xoá child trong NCP (`bridge/request/device/remove` + `force`), rồi
   `permit_join: 254`.
2. Reset CC2531, bắt telemetry với `TELEMETRY_LEVEL 2` → phải thấy `FJ 47`
   (Transport Key 71 B) rồi ngay sau đó `VERIFY` + `CONFIRM`.
3. Kiểm tra log z2m **không còn** `TC_REQUESTER_VERIFY_KEY_TIMEOUT`.
4. Nếu vẫn timeout: kiểm tra lại `KeyType` (0x04 link key, 0x01 network key) và
   thứ tự gửi (Verify trước, Confirm sau).

---

## 4. ZDO Interview để z2m hiện đúng thiết bị + MQTT `text`

**Hiện trạng.** Toàn bộ code đã viết (`handle_incoming`, `nwk_open`,
`zdo_respond`, `zcl_respond` trong `src/main.c`) nhưng nằm sau
`#define ZDO_INTERVIEW 0` vì khi bật thì `report()` trả lỗi CCM (`TX 01xx`) —
giải mã trong cửa sổ poll làm hỏng trạng thái AES cho lần mã hoá kế tiếp.

Đã sửa 4 lỗi thật trong quá trình làm (ghi ở commit `06431e8`):
1. `handle_incoming()` chưa từng được gọi (chèn sai cửa sổ nhận).
2. Vị trí APS counter sai → coordinator đọc endpoint thành cluster.
3. Aux header nằm sau NWK header 8 B (APS data) hoặc 16 B (NWK command) — phải
   thử cả hai, kèm chiều dài frame có/không có FCS.
4. `ccm_star_crypt()` trả về độ dài plaintext, trừ MIC lần nữa → underflow 0xFE.

**Cách làm.**
1. Tách đường nhận: chỉ giải mã **sau khi** đã gửi xong frame (hoặc khởi tạo lại
   AES/DMA sau mỗi lần decrypt: `MMIO_WRITE(SOC_DMA1CFGL,0)`,
   `MMIO_WRITE(SOC_DMA1CFGH,0)` như lúc boot).
2. Bật `ZDO_INTERVIEW 1`, build, nạp, rồi:
   `bridge/request/device/interview {"id":"0x00124b000feb81c6"}`.
3. Phải thấy `Interview successful` + thiết bị hiện `CC2531_UART` với endpoint 1,
   cluster `0x0000` + `0x0402`, và converter
   `data-sonoff/external_converters/cc2531_uart.js` publish `text` lên MQTT.

**Phương án tạm không đụng firmware.** Nạp sẵn entry vào `data-sonoff/database.db`
(`modelId: "CC2531_UART"`, `interviewCompleted: true`, `epList: [1]`, cluster
`0x0000`+`0x0402`). Đã thử: MQTT publish được `{"last_byte":65,"text":"A"}`,
nhưng z2m interview lại mỗi khi node đổi short address.

---

## Việc nhỏ khác

* **`nwk_counter` không lưu flash.** API flash của stack chỉ cho phép trang 0/1
  (nằm trong vùng code) và tài liệu ghi rõ nếu `RAM_STOP` thì phải reset ngoài →
  rủi ro brick. Hiện node luôn re-associate khi boot nên TC tạo child mới, không
  bị replay. Chỉ cần xử lý nếu sau này bỏ re-associate khi boot.
* **Con CC2531 #2** (chip từng nạp firmware không thoát được) chưa xử lý — cần
  debug riêng: đọc ID/IEEE qua Pico, thử `erase` toàn bộ rồi nạp lại.
