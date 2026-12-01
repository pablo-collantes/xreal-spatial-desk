#!/usr/bin/env python3
"""The XREAL Eye's tracking camera (grey, 512x378) over the glasses' network: the frames the glasses'
own 6DoF uses, for tracking on the host. Standard library only.

    tools/linux/eye_gray.py 5 --out /tmp/eye-gray     # 5 s of frames, kept as .pgm, plus frames.csv

The glasses don't give the host their 6DoF pose (no pose on 52998, on 52999 or in the Frames gRPC's
sensors, 2026-11-30); XREAL's SDK runs its 6DoF on the phone (libnr_plugin_6dof.so) from this camera
and the IMU. The camera is started over the control port and its frames come on TCP 52997:

    0x273F GrayscaleCameraCreate  (empty)          0x2745 GrayscaleCameraStart {1: data port}
    0x2746 GrayscaleCameraStop    (empty)          frames: 0x2748 SubmitFrame on 52997

(numbers from the 2.1.0 firmware's handler registrations; kevindurb/xreal-linux started it with
0x2745 on a 1S and got four frames). The stream belongs to the control connection that started it and
stops when its receiver goes ("CameraStreamAuth", "receiver gone" in the firmware), so this opens 52997
first, passes its own port as the data port and keeps the control connection open until it stops.

A frame is `27 48 | length u32 BE | header | 512x378 grey`, 193,862 bytes in all; the header's layout
is worked out in frames.csv (each u64 in it, so the timestamps show).
"""
import argparse
import os
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xreal  # noqa: E402

DATA_PORT = 52997
CREATE, START, STOP, FRAME = 0x273F, 0x2745, 0x2746, 0x2748
WIDTH, HEIGHT = 512, 378
EMPTY = b"\x1a\x00"


def request(c, command, body=EMPTY):
    reply = xreal.fields(c.transact(command, body))
    return reply.get(1, 0), reply


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("seconds", nargs="?", type=float, default=5)
    ap.add_argument("--out", default="/tmp/eye-gray")
    ap.add_argument("--keep", type=int, default=50, help="frames written as .pgm (all are timed)")
    ap.add_argument("--port", type=int, default=None, help="data port in Start; 0 = an empty Start (the firmware's legacy broadcast)")
    a = ap.parse_args(argv[1:])

    data = socket.create_connection((xreal.HOST, DATA_PORT), timeout=3)
    port = data.getsockname()[1]
    c = xreal.Control()
    os.makedirs(a.out, exist_ok=True)
    log = open(os.path.join(a.out, "frames.csv"), "w")
    count, started = 0, False
    try:
        status, reply = request(c, CREATE)
        print(f"create: status {status} {reply}")
        want = port if a.port is None else a.port
        body = b"\x08" + xreal.varint(want) if want else b""
        status, reply = request(c, START, b"\x1a" + bytes([len(body)]) + body)
        print(f"start (data port {want}): status {status} {reply}")
        started = True
        buf, t0, first, header_len = b"", time.monotonic(), None, None
        data.settimeout(1.0)
        while time.monotonic() - t0 < a.seconds:
            try:
                chunk = data.recv(1 << 20)
            except socket.timeout:
                print("no camera data for 1 s")
                continue
            if not chunk:
                print("the glasses closed the camera stream")
                break
            buf += chunk
            while len(buf) >= 6:
                magic, length = struct.unpack(">HI", buf[:6])
                if len(buf) < 6 + length:
                    break
                body, buf = buf[6:6 + length], buf[6 + length:]
                if magic != FRAME:
                    print(f"message 0x{magic:04x}, {length} bytes")
                    continue
                now = time.monotonic_ns()
                if first is None:
                    first = (time.monotonic() - t0) * 1000
                    header_len = length - WIDTH * HEIGHT
                    log.write("index,host_ns," + ",".join(f"h{o}" for o in range(0, header_len - 7, 8)) + "\n")
                header = body[:header_len]
                words = [struct.unpack_from("<Q", header, o)[0] for o in range(0, header_len - 7, 8)]
                log.write(f"{count},{now}," + ",".join(map(str, words)) + "\n")
                if count < a.keep:
                    with open(os.path.join(a.out, f"{count:05d}.pgm"), "wb") as f:
                        f.write(b"P5 %d %d 255\n" % (WIDTH, HEIGHT) + body[header_len:header_len + WIDTH * HEIGHT])
                    if count == 0:
                        with open(os.path.join(a.out, "header0.bin"), "wb") as f:
                            f.write(header)
                count += 1
        took = time.monotonic() - t0
        print(f"{count} frames in {took:.1f} s ({count / took:.1f} fps), first after "
              f"{'none' if first is None else f'{first:.0f} ms'}, header {header_len} bytes; in {a.out}")
    finally:
        log.close()
        if started:
            try:
                status, _ = request(c, STOP)
                print(f"stop: status {status}")
            except IOError as e:
                print(f"stop: {e}")
        c.close()
        data.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
