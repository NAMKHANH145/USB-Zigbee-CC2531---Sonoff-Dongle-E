#!/usr/bin/env python3
"""Gui text tu PC vao CC2531 (UART 9600) va doc lai tu z2m/MQTT.

Dong goi: moi byte ASCII duoc CC2531 report trong temperature (cluster 0x0402)
voi raw = 0x2000 | byte. z2m chia 100 -> gia tri ~81.92..82.87 do C.

    ./uart_text.py --serial /dev/ttyUSB1 send "hello"
    ./uart_text.py rx
    ./uart_text.py --selftest
"""
import argparse
import sys
import time

BASE = 0x2000


def encode(b):
    return BASE | b


def decode(value):
    raw = int(round(float(value) * 100))
    if BASE <= raw <= BASE + 255:
        return chr(raw - BASE)
    return None


def mqtt_client(host, port, on_msg):
    try:
        import paho.mqtt.client as mqtt
    except ImportError:
        sys.exit("Thieu paho-mqtt: chay qua pc/run.sh hoac pip install paho-mqtt")
    try:
        c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    except AttributeError:
        c = mqtt.Client()
    c.on_message = on_msg
    c.connect(host, port, 30)
    c.subscribe("zigbee2mqtt/#", qos=0)
    c.loop_start()
    return c


def cmd_rx(a):
    box = {"buf": ""}

    def on_msg(_c, _u, m):
        if "/bridge/" in m.topic:
            return
        try:
            import json
            data = json.loads(m.payload)
        except Exception:
            return
        if "temperature" not in data:
            return
        ch = decode(data["temperature"])
        if ch:
            box["buf"] += ch
            print(ch, end="", flush=True)

    mqtt_client(a.host, a.port, on_msg)
    print("Dang nghe text tu Zigbee... Ctrl-C de dung")
    try:
        while True:
            time.sleep(0.5)
    except KeyboardInterrupt:
        pass


def cmd_send(a, text):
    import serial

    box = {"ch": None}

    def on_msg(_c, _u, m):
        if "/bridge/" in m.topic:
            return
        try:
            import json
            data = json.loads(m.payload)
        except Exception:
            return
        if "temperature" in data:
            ch = decode(data["temperature"])
            if ch:
                box["ch"] = ch

    c = mqtt_client(a.host, a.port, on_msg)
    s = serial.Serial(a.serial, 9600, timeout=1)
    time.sleep(0.3)

    for ch in text:
        want = ch
        box["ch"] = None
        s.write(want.encode())
        print(f"-> gui '{want}' (raw {encode(ord(want)):#x})", end=" ", flush=True)
        t0 = time.time()
        while time.time() - t0 < a.timeout:
            if box["ch"] == want:
                print("OK")
                break
            time.sleep(0.1)
        else:
            print("TIMEOUT ( van tiep tuc )")
        time.sleep(a.gap)

    s.close()
    c.loop_stop()
    c.disconnect()


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--serial", default="/dev/ttyUSB1", help="USB-TTL noi vao IO pin 8 (P1.4)")
    p.add_argument("--host", default="localhost")
    p.add_argument("--port", type=int, default=1883)
    p.add_argument("--timeout", type=int, default=20)
    p.add_argument("--gap", type=float, default=0.5)
    p.add_argument("--selftest", action="store_true")
    sub = p.add_subparsers(dest="cmd")
    s = sub.add_parser("send")
    s.add_argument("text")
    sub.add_parser("rx")
    a = p.parse_args()

    if a.selftest:
        for b in b"Hello 123":
            assert decode(encode(b) / 100.0) == chr(b)
        assert decode(25.0) is None
        print("selftest OK")
        return
    if a.cmd == "rx":
        cmd_rx(a)
    elif a.cmd == "send":
        cmd_send(a, a.text)
    else:
        p.error("can send|rx")


if __name__ == "__main__":
    main()
