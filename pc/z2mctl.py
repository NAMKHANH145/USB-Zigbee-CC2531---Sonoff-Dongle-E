#!/usr/bin/env python3
"""z2mctl — PC gửi lệnh và nhận thông điệp Zigbee qua MQTT (Zigbee2MQTT).

    ./run.sh devices                        # thiết bị đã pair
    ./run.sh send <tên> '{"state":"ON"}'    # gửi lệnh xuống thiết bị
    ./run.sh state <tên>                    # đọc trạng thái hiện tại
    ./run.sh watch                          # in mọi message (Ctrl-C để dừng)
"""
import argparse
import json
import sys
import time

BASE = "zigbee2mqtt"


def topic_set(name):
    return f"{BASE}/{name}/set"


def topic_state(name):
    return f"{BASE}/{name}"


def connect(host, port):
    try:
        import paho.mqtt.client as mqtt
    except ImportError:
        sys.exit("Thiếu paho-mqtt — chạy qua ./run.sh để tự cài")

    try:
        c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    except AttributeError:  # paho-mqtt < 2
        c = mqtt.Client()
    c.connect(host, port, 30)
    c.loop_start()
    return c


def wait_message(c, topic, timeout=5.0):
    box = {}
    c.subscribe(topic, qos=0)
    c.on_message = lambda _c, _u, m: box.setdefault("m", m)
    t0 = time.time()
    while time.time() - t0 < timeout and "m" not in box:
        time.sleep(0.05)
    return box.get("m")


def cmd_devices(c):
    m = wait_message(c, f"{BASE}/bridge/devices", timeout=5)
    if not m:
        print("(không nhận được danh sách — z2m đã chạy chưa?)")
        return
    try:
        devices = json.loads(m.payload)
    except json.JSONDecodeError:
        print(m.payload.decode(errors="replace")[:500], "...(cắt bớt)")
        return
    print(f"{'tên':28s} {'ieee':20s} {'model':20s} type")
    for d in devices:
        if d.get("type") == "Coordinator" or not d.get("friendly_name"):
            continue
        print(f"{d.get('friendly_name',''):28s} {d.get('ieee_address',''):20s} "
              f"{(d.get('model_id') or ''):20s} {d.get('type','')}")


def cmd_send(c, name, payload):
    topic = topic_set(name)
    c.publish(topic, payload, qos=1).wait_for_publish()
    print(f"-> {topic}  {payload}")


def cmd_state(c, name):
    m = wait_message(c, topic_state(name), timeout=3)
    print(m.payload.decode(errors="replace") if m else "(chưa có dữ liệu)")


def cmd_watch(c):
    def show(_c, _u, m):
        if m.topic.startswith(f"{BASE}/bridge/"):
            return  # bo qua log/device list (rat lon)
        text = m.payload.decode(errors="replace")
        print(f"{m.topic}: {text}")
    c.on_message = show
    c.subscribe(f"{BASE}/#", qos=0)
    print("Đang nghe... Ctrl-C để dừng")
    try:
        while True:
            time.sleep(0.5)
    except KeyboardInterrupt:
        pass


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--host", default="localhost")
    p.add_argument("--port", type=int, default=1883)
    p.add_argument("--selftest", action="store_true")
    sub = p.add_subparsers(dest="cmd")

    sub.add_parser("devices")
    s = sub.add_parser("send")
    s.add_argument("name")
    s.add_argument("payload")
    st = sub.add_parser("state")
    st.add_argument("name")
    sub.add_parser("watch")

    args = p.parse_args()

    if args.selftest:
        assert topic_set("plug1") == "zigbee2mqtt/plug1/set"
        assert topic_state("plug1") == "zigbee2mqtt/plug1"
        assert json.loads('{"state":"ON"}')["state"] == "ON"
        print("selftest OK")
        return

    if not args.cmd:
        p.error("cần lệnh: devices | send | state | watch")

    c = connect(args.host, args.port)
    try:
        {"devices": lambda: cmd_devices(c),
         "send": lambda: cmd_send(c, args.name, args.payload),
         "state": lambda: cmd_state(c, args.name),
         "watch": lambda: cmd_watch(c)}[args.cmd]()
    finally:
        c.loop_stop()
        c.disconnect()


if __name__ == "__main__":
    main()
