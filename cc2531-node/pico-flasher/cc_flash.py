#!/usr/bin/env python3
"""Nạp firmware .hex vào CC2531 bằng Pico chạy sketch PICO_CCDBG.

    ./cc_flash.py --port /dev/ttyACM1 info
    ./cc_flash.py --port /dev/ttyACM1 flash ../stack/build/lg_esl29_rev03/join/firmware.hex
"""
import argparse
import serial
import sys
import time

CHUNK = 2048


def parse_ihex(path):
    segments, upper = [], 0
    for line in open(path, encoding="ascii"):
        line = line.strip()
        if not line.startswith(":"):
            continue
        n = int(line[1:3], 16)
        addr = int(line[3:7], 16)
        typ = int(line[7:9], 16)
        data = bytes.fromhex(line[9:9 + 2 * n])
        if typ == 0:
            segments.append((upper | addr, data))
        elif typ == 4:
            upper = int.from_bytes(data, "big") << 16
        elif typ == 5:
            pass
        elif typ == 1:
            break
    segments.sort()
    chunks = []
    for addr, data in segments:
        if chunks and addr == chunks[-1][0] + len(chunks[-1][1]) \
                and len(chunks[-1][1]) + len(data) <= CHUNK \
                and addr // 0x800 == chunks[-1][0] // 0x800:
            chunks[-1][1].extend(data)
        else:
            chunks.append((addr, bytearray(data)))
    return chunks


class Link:
    def __init__(self, port, baud, verbose=False):
        self.s = serial.Serial(port, baud, timeout=3)
        self.verbose = verbose
        time.sleep(0.3)
        self.s.reset_input_buffer()

    def cmd(self, text):
        self.s.write((text + "\n").encode())
        line = self.s.readline().decode(errors="replace").strip()
        if self.verbose:
            print("   >", text[:70], "->", line[:90])
        return line

    def check(self, text, ok="OK"):
        r = self.cmd(text)
        if not r.startswith(ok):
            raise RuntimeError(f"loi: gui '{text[:50]}' nhan '{r}'")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", default="/dev/ttyACM1")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("-v", "--verbose", action="store_true")
    p.add_argument("action", choices=["ping", "info", "erase", "flash", "verify", "resume"])
    p.add_argument("hexfile", nargs="?")
    a = p.parse_args()

    if a.action in ("flash", "verify") and not a.hexfile:
        p.error("can hexfile cho action flash/verify")

    link = Link(a.port, a.baud, a.verbose)
    link.s.reset_input_buffer()
    for _ in range(5):
        if link.cmd("P").startswith("PONG"):
            break
    else:
        sys.exit("Khong thay Pico. Kiem tra --port va firmware PICO_CCDBG da nap chua.")

    info = link.cmd("I")
    print("CC2531:", info)
    if not info.startswith("ID "):
        sys.exit("Khong doc duoc chip. Kiem tra day GND/DC/DD/RESET (pin 1/3/4/7).")

    if a.action == "ping":
        return
    if a.action == "info":
        return
    if a.action == "resume":
        link.check("S")
        print("Da resume")
        return
    if a.action == "erase":
        link.check("E")
        print("Da xoa flash")
        return

    chunks = parse_ihex(a.hexfile)
    total = sum(len(d) for _, d in chunks)
    print(f"Hex: {len(chunks)} doan, {total} bytes")

    if a.action == "flash":
        print("Dang xoa chip...")
        link.check("E")
        time.sleep(8)
        for i, (addr, data) in enumerate(chunks):
            link.check(f"W {addr:08X} {len(data):X} {data.hex().upper()}")
            if (i + 1) % 20 == 0:
                print(f"  ghi {i+1}/{len(chunks)}")
        print("Da ghi xong.")

    if a.action in ("flash", "verify"):
        print("Dang doc lai de kiem tra...")
        for i, (addr, data) in enumerate(chunks):
            r = link.cmd(f"R {addr:08X} {len(data):X}")
            if not r.startswith("OK ") or bytes.fromhex(r[3:]) != bytes(data):
                raise RuntimeError(f"verify that bai tai doan {i} (0x{addr:X})")
        print("VERIFY OK")

    if a.action == "flash":
        link.check("S")
        print("XONG. CC2531 da chay firmware moi.")


if __name__ == "__main__":
    main()
