#!/usr/bin/env bash
# Kiểm tra nhanh CC2531 còn sống và trả lời lệnh ZNP hay không.
# Dùng: ./check-device.sh [/dev/ttyACM0]
set -euo pipefail

PORT="${1:-/dev/ttyACM0}"

if ! python3 -c 'import serial' 2>/dev/null; then
  echo "Thiếu pyserial. Cài: pip3 install pyserial" >&2
  exit 1
fi

python3 - "$PORT" <<'PY'
import sys, time, serial

port = sys.argv[1]
s = serial.Serial(port, 115200, timeout=1)

# Xung chân DTR/RTS để chip thoát trạng thái chờ và nhận lệnh.
s.dtr = False; s.rts = False; time.sleep(0.2)
s.dtr = False; s.rts = True;  time.sleep(0.2)
s.dtr = False; s.rts = False; time.sleep(0.5)

s.reset_input_buffer()

def probe(name, frame):
    s.write(bytes.fromhex(frame))
    time.sleep(1)
    data = s.read(128)
    print(f"{name:8s} -> {data.hex(' ') if data else 'KHONG PHAN HOI'}")

probe("PING",    "FE 00 21 01 20")
probe("VERSION", "FE 00 21 02 23")
s.close()
PY
