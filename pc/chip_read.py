#!/usr/bin/env python3
"""Read the diagnostics of the running CC2531 image through the Pico debugger.

The symbol addresses come from the build, and they move whenever the firmware
changes, so they are never hard-coded here: the addresses are pulled from the
ELF with llvm-nm inside the build container, then the arrays are read with the
Pico's `X <addr>` command.  Reading the old addresses of a new build silently
returns well-formed garbage, which already cost one wrong conclusion.

Usage:  python3 chip_read.py [--port /dev/ttyACM1] [--elf ../cc2531-node/build-assoc/firmware.elf]
                             [--halt] [--reset] [--wait SECONDS]
"""

import argparse
import os
import subprocess
import sys
import time

import serial

SYMBOLS = [
    "node_status",
    "assoc_cnt",
    "assoc_len",
    "assoc_log",
    "rx_dbg",
    "step_dbg",
    "clock_dbg",
    "mac_seq",
    "local_address",
    "usb_dbg",
]

NS = {
    0: "init", 1: "tx", 2: "sent", 3: "ccm", 8: "len", 9: "blocks", 10: "aes",
    11: "usb", 12: "assoc_tx", 13: "rx_len", 14: "short_hi", 15: "assoc_st",
    16: "ack_seen", 17: "rfirqf1",
}


def symbol_map(elf, container="build-env:1", workdir=None):
    """Ask llvm-nm for the addresses of the arrays this script reads."""
    workdir = os.path.abspath(workdir)
    inside = os.path.relpath(os.path.abspath(elf), workdir)
    cmd = [
        "docker", "run", "--rm", "-v", f"{workdir}:/work", "-w", "/work/stack",
        container, "sh", "-c",
        f"../llvm-toolchain/bin/llvm-nm -n /work/{inside}",
    ]
    out = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
    found = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] in SYMBOLS:
            found[parts[2]] = int(parts[0], 16)
    return found


class Pico:
    def __init__(self, port):
        self.ser = serial.Serial(port, 115200, timeout=5)
        time.sleep(0.3)
        self.ser.reset_input_buffer()

    def cmd(self, text):
        self.ser.write((text + "\n").encode())
        return self.ser.readline().decode(errors="replace").strip()

    def sync(self):
        for _ in range(5):
            if self.cmd("P").startswith("PONG"):
                return True
        return False

    def read(self, addr, count):
        values = []
        for offset in range(count):
            reply = self.cmd("X %X" % (addr + offset)).split()
            values.append(int(reply[2], 16) if len(reply) >= 3 else None)
        return values

    def close(self):
        self.ser.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--elf", default="../cc2531-node/build-assoc/firmware.elf")
    ap.add_argument("--cwd", default="../cc2531-node")
    ap.add_argument("--halt", action="store_true", help="HALT without reset")
    ap.add_argument("--reset", action="store_true", help="RESET and let it run")
    ap.add_argument("--wait", type=float, default=0.0)
    args = ap.parse_args()

    syms = symbol_map(args.elf, workdir=args.cwd)
    missing = [n for n in SYMBOLS if n not in syms]
    if missing:
        sys.exit("khong tim thay symbol: %s" % ", ".join(missing))
    print("map: " + "  ".join(f"{n}=0x{syms[n]:04X}" for n in SYMBOLS))

    pico = Pico(args.port)
    if not pico.sync():
        sys.exit("Pico khong tra loi PONG")
    if args.reset:
        # I = ccdbg_identifyChip() -> reset AND halt. D = clear the debug
        # DMA_PAUSE bit (AES hangs without it); S = resume the core. Reading
        # X while the core is halted after a fresh reset returns the previous
        # run's RAM, which has repeatedly been mistaken for live telemetry.
        print("reset:", pico.cmd("I"))
        time.sleep(1.0)
        print("dma:", pico.cmd("D"))
        print("resume:", pico.cmd("S"))
        if args.wait:
            time.sleep(args.wait)
    if args.halt:
        print("halt:", pico.cmd("H"))

    ns = pico.read(syms["node_status"], 28)
    print("node_status : " + " ".join("%02X" % v for v in ns))
    print("  " + "  ".join(f"{NS[i]}={ns[i]:02X}" for i in sorted(NS)))
    cnt = pico.read(syms["assoc_cnt"], 8)
    print("assoc_cnt   : frames=%d mac_cmd=%d ack3=%d attempts=%d resume=%d "
          "ackmask=%02X winner=%d" % tuple(cnt[:7]))
    ln = pico.read(syms["assoc_len"], 3)
    print("assoc_len   : " + " ".join(str(v) for v in ln))
    log = pico.read(syms["assoc_log"], 144)
    for slot in range(3):
        chunk = log[slot * 48:(slot + 1) * 48]
        print("assoc_log[%d]: " % slot + " ".join("%02X" % v for v in chunk))
    dbg = pico.read(syms["usb_dbg"], 12)
    print("usb_dbg     : " + " ".join("%02X" % v for v in dbg))
    print("  resets=%d setups=%d bmReq=%02X bReq=%02X wValue=%02X%02X "
          "stalls=%d init=%02X cnt0=%d" % (dbg[0], dbg[1], dbg[2], dbg[3],
                                           dbg[5], dbg[4], dbg[6], dbg[7],
                                           dbg[8]))
    for name, addr in (("USBADDR", 0x6200), ("USBPOW", 0x6201),
                       ("USBCIF", 0x6206), ("USBIIF", 0x6202),
                       ("USBOIF", 0x6204), ("USBCTRL", 0x620F),
                       ("USBMAXI", 0x6210), ("USBCS0", 0x6211)):
        print("  %-8s = %02X" % (name, pico.read(addr, 1)[0]))
    pico.close()


if __name__ == "__main__":
    main()
