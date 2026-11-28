#!/usr/bin/env python3
"""Pretends to be the Quest: connects to the host, acks frames and sends fake sensors.

Lets you test the host and dashboard without a headset:
    python3 tools/fake_client.py --seconds 10
"""
import argparse, json, socket, struct, time

MAGIC = 0x5651
HELLO, CONFIG, STATS, PING, PONG, KEYREQ, LOG = 1, 2, 3, 4, 5, 6, 7
VCODEC, VFRAME, ACK, SENSOR = 0x10, 0x11, 0x12, 0x20

def send(s, t, ch, payload=b""):
    s.sendall(struct.pack("<HBBI", MAGIC, t, ch, len(payload)) + payload)

def recv_exact(s, n):
    b = bytearray()
    while len(b) < n:
        chunk = s.recv(n - len(b))
        if not chunk: raise ConnectionError("closed")
        b += chunk
    return bytes(b)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=47800)
    ap.add_argument("--seconds", type=float, default=10)
    a = ap.parse_args()
    s = socket.create_connection(("127.0.0.1", a.port))
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    send(s, HELLO, 0, json.dumps({"proto": 1, "device": "FakeQuest", "maxDecoders": 4, "codecs": ["hevc"],
                                  "refreshHz": 90, "eyeTracking": False, "handTracking": False}).encode())
    frames, keys, codec, nbytes = {}, {}, {}, 0
    t0 = last = time.time()
    while time.time() - t0 < a.seconds:
        magic, t, ch, ln = struct.unpack("<HBBI", recv_exact(s, 8))
        assert magic == MAGIC, "bad magic"
        p = recv_exact(s, ln) if ln else b""
        nbytes += 8 + ln
        if t == CONFIG:
            print("CONFIG", json.loads(p)["displays"].__len__(), "displays")
        elif t == VCODEC:
            codec[ch] = codec.get(ch, 0) + 1
        elif t == VFRAME:
            cap, flags = struct.unpack("<QI", p[:12])
            frames[ch] = frames.get(ch, 0) + 1
            if flags & 1: keys[ch] = keys.get(ch, 0) + 1
            send(s, ACK, ch, struct.pack("<QI", cap, 3000))
        elif t == PING:
            send(s, PONG, ch, p)
        now = time.time()
        if now - last >= 1:
            last = now
            send(s, STATS, 0, json.dumps({"fps": 90, "displays": [{"id": c, "recvFps": 0} for c in frames], "batteryPct": 99}).encode())
            # one head pose sample: kind=1, n=7
            send(s, SENSOR, 0, struct.pack("<H", 1) + struct.pack("<HHQ7f", 1, 7, int(now * 1e9), 0, 1.6, 0, 0, 0, 0, 1))
    dt = time.time() - t0
    print(f"frames={frames} keyframes={keys} codecConfigs={codec} rx={nbytes*8/dt/1e6:.1f} Mbps")

if __name__ == "__main__":
    main()
