#!/usr/bin/env python3
"""Giữ mức chân RESET/DC theo một timeline để đo bằng đồng hồ vạn năng.

    python3 hold_levels.py --seconds 15        # 4 pha, mỗi pha 15 s
    python3 hold_levels.py --seconds 15 --log /tmp/hold.log &

Timeline (mỗi pha dài --seconds):

    1. RESET=1  DC=1     → chân DC (P2_2) phải ~3.3 V, RESET ~3.3 V
    2. RESET=1  DC=0     → chân DC phải ~0 V
    3. RESET=0  DC=0     → RESET ~0 V, chip bị giữ reset, USB của nó MẤT
    4. RESET=1  DC=1     → chip boot lại, USB hiện lại

Đo tại **chân IC** (CC2531: P2_2 / DC, P2_1 / DD, RESET_N), không phải ở pad
header, để biết dây có thật sự tới chân silicon hay chỉ tới pad.
"""
import argparse
import glob
import os
import time

import serial


def find_pico():
    m = sorted(glob.glob("/dev/serial/by-id/usb-Raspberry_Pi_Pico*-if00"))
    if m:
        return os.path.realpath(m[0])
    return sorted(glob.glob("/dev/ttyACM*"))[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=15, help="độ dài mỗi pha")
    ap.add_argument("--log", default="/tmp/hold_levels.log")
    a = ap.parse_args()

    link = serial.Serial(find_pico(), 115200, timeout=1)
    time.sleep(1.0)
    log = open(a.log, "w", buffering=1)

    phases = [
        (1, 1, "DC phải 3.3 V, RESET phải 3.3 V"),
        (1, 0, "DC phải 0 V"),
        (0, 0, "RESET phải 0 V — chip bị giữ reset, USB của nó mất"),
        (1, 1, "chip boot lại, USB hiện lại"),
    ]
    for n, (rst, dc, expect) in enumerate(phases, 1):
        link.write(("DRIVE %d %d\n" % (rst, dc)).encode())
        time.sleep(0.3)
        link.reset_input_buffer()
        for t in range(a.seconds):
            ok = b"0451:16a8" in os.popen("lsusb -d 0451:16a8").read().encode()
            line = ("pha %d/%d  t=%2ds  RESET=%d DC=%d  usb0451=%s  %s"
                    % (n, len(phases), t, rst, dc, "có" if ok else "KHÔNG", expect))
            print(line)
            log.write(line + "\n")
            time.sleep(1)
    link.close()
    log.close()


if __name__ == "__main__":
    main()
