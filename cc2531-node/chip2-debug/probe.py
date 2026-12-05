#!/usr/bin/env python3
"""Chẩn đoán chip CC2531 #2 (board TI 0451:16a8, IEEE 00124B001CD4F30A).

Chạy với firmware Pico cũ (pico-flasher) hay bản slowpico đều được: script tự
nhận ra lệnh nào firmware không hỗ trợ.

    python3 probe.py                       # P, PINS, G, I  (firmware hiện tại)
    python3 probe.py --label chip1         # lưu kết quả để so sánh A/B
    python3 probe.py --slow 10             # N 10 + RST rồi I  (cần slowpico)
    python3 probe.py --drive 0 0           # giữ RESET=0, DC=0 để đo bằng VOM
    python3 probe.py --drive 1 1           # giữ cả hai = 3.3 V

So sánh A/B là cách tách lỗi dây khỏi lỗi chip: cắm cùng dây, cùng Pico cho
chip #1 (đang chạy tốt) rồi cho chip #2, so output của hai lần.
"""
import argparse
import glob
import json
import os
import pathlib
import time

import serial

HERE = pathlib.Path(__file__).resolve().parent


def find_pico():
    """Cổng serial của Pico. Số ACM đổi mỗi lần chip CC2531 reset nên phải tìm."""
    for p in sorted(glob.glob("/dev/serial/by-id/usb-Raspberry_Pi_Pico*-if00")):
        return os.path.realpath(p)
    for p in sorted(glob.glob("/dev/ttyACM*")):
        return p
    return None


def talk(link, text, wait=0.7):
    link.reset_input_buffer()
    link.write((text + "\n").encode())
    time.sleep(wait)
    out = []
    while link.in_waiting:
        out.append(link.readline().decode(errors="replace").strip())
    return " | ".join(x for x in out if x)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=None,
                    help="mặc định: tự tìm Pico (2e8a:000a) trong /dev/serial/by-id")
    ap.add_argument("--label", help="tên file kết quả trong results/")
    ap.add_argument("--slow", type=int, metavar="US",
                    help="nửa xung debug clock (us) + vào debug mode bằng RST")
    ap.add_argument("--drive", nargs=2, type=int, metavar=("RST", "DC"),
                    help="giữ mức chân RESET/DC (0/1) để đo bằng đồng hồ")
    a = ap.parse_args()
    port = a.port or find_pico()
    if port is None:
        raise SystemExit("không thấy Pico trong /dev/serial/by-id — cắm lại Pico?")
    print("pico      : %s" % port)

    link = serial.Serial(port, 115200, timeout=2)
    time.sleep(0.3)
    link.reset_input_buffer()

    report = {}
    report["ping"] = talk(link, "P")
    report["pins"] = talk(link, "PINS")
    report["levels"] = talk(link, "G")

    if a.drive:
        report["drive"] = talk(link, "DRIVE %d %d" % (a.drive[0], a.drive[1]))
        report["sense"] = talk(link, "SENSE")
    else:
        if a.slow:
            report["delay"] = talk(link, "N %d" % a.slow)
            report["entry"] = talk(link, "RST", wait=1.0)
        report["identify"] = talk(link, "I")

    link.close()

    for k, v in report.items():
        print("%-9s: %s" % (k, v))

    if "ERR not identified" in report.get("pins", ""):
        print("\n(PINS/DRIVE/SENSE/N/RST chưa có trong firmware Pico đang chạy —"
              " cần nạp slowpico/build/slowpico.ino.uf2)")

    if a.label:
        (HERE / "results").mkdir(exist_ok=True)
        path = HERE / "results" / ("%s.json" % a.label)
        path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")
        print("\nlưu:", os.path.relpath(path, HERE))

    ok = "ID " in report.get("identify", "")
    print("\nkết luận:", "chip trả lời debug interface" if ok else "chip KHÔNG trả lời")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
