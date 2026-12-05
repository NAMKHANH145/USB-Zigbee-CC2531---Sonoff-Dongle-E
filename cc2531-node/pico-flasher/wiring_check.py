#!/usr/bin/env python3
"""Kiểm tra dây nối Pico → CC2531 trước khi nạp.

    python3 wiring_check.py [--port /dev/ttyACM0]

Nó trả lời đúng một câu hỏi: 4 dây GND / DC / DD / RESET có thật sự tới chip không?

Cách đọc kết quả:

  G ... DD(dc0) DD(dc1) DD(rst1) DD(rst0)
      Cả 4 đều 1  → DD thả nổi: dây DD chưa tới chip (hoặc sai chân).
      Có mức 0/1 đổi theo DC → chip đang đáp lại, dây ổn.

  RESET: gửi I (Pico kéo RESET để vào debug). Nếu chip có nguồn USB, cổng
  /dev/ttyACM* của nó sẽ BIẾN MẤT rồi xuất hiện lại → dây RESET thông.
  Nếu cổng không đổi → dây RESET không tới chân 7, hoặc chip không có nguồn.
"""
import argparse
import glob
import time

import serial


def cmd(link, text, wait=0.6):
    link.write((text + "\n").encode())
    time.sleep(wait)
    out = []
    while link.in_waiting:
        out.append(link.readline().decode(errors="replace").strip())
    return " | ".join(x for x in out if x)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--slow", type=int, default=0, metavar="US",
                    help="thử chip rev cũ: đặt nửa xung debug clock = US microsecond "
                         "(1..50) và vào debug mode bằng RST (giữ RESET 15 ms + 2 xung DC 10 us)")
    a = ap.parse_args()

    link = serial.Serial(a.port, 115200, timeout=2)
    time.sleep(0.3)
    link.reset_input_buffer()
    print("Chân Pico mà sketch đang dùng: RESET=GP10 (pin 14), DC=GP11 (pin 15),")
    print("                               DD=GP12 (pin 16), GND = bất kỳ chân GND.")
    if a.slow:
        print("N %d   :" % a.slow, cmd(link, "N %d" % a.slow))
        print("RST   :", cmd(link, "RST", wait=1.0))
    print("P     :", cmd(link, "P"))
    print("G     :", cmd(link, "G"))
    print("I     :", cmd(link, "I"))

    before = sorted(glob.glob("/dev/ttyACM*"))
    print("\ncổng trước khi kéo RESET:", before)
    for i in range(3):
        r = cmd(link, "I", wait=1.0)
        now = sorted(glob.glob("/dev/ttyACM*"))
        if now != before:
            print(f"  lần {i + 1}: {r!r} → cổng đổi {now}  ⇒ DÂY RESET THÔNG")
            before = now
        else:
            print(f"  lần {i + 1}: {r!r} → cổng không đổi  ⇒ RESET không tác dụng")

    print("\nG     :", cmd(link, "G"))
    print("\nKết luận:")
    print("  - 'ID ...' ⇒ dây đủ, nạp được bằng cc_flash.py flash.")
    print("  - 'ERR identify' + DD luôn 1 ⇒ kiểm tra DD (chân 4 / P2_1) và DC (chân 3 / P2_2).")
    print("  - 'ERR identify' + cổng không đổi ⇒ kiểm tra RESET (chân 7) và GND (chân 1).")
    link.close()


if __name__ == "__main__":
    main()
