#!/usr/bin/env python3
"""The XREAL Eye's colour camera on a 1S (firmware 2.1.0) over the glasses' network. Standard library only.

    tools/linux/eye_rgb.py 5 --out /tmp/eye-rgb          # 5 s at the default 1280x720, 30 fps
    tools/linux/eye_rgb.py 5 --mode 9                    # 2016x1512 at 60 fps (10: at 30; 12: 1600x1200 at 30)
    ffmpeg -i /tmp/eye-rgb/video.h265 -frames:v 1 /tmp/eye-rgb/first.jpg

On the 1S with 2.1.0 the camera's UVC enumerates but sends nothing; the colour video comes on TCP
52995 once the control port starts it (SyameimaruKoa/XREAL-1S_Eye-Capture-android, nikryden/
Screen-XREAL-1S PR #15; checked here 2026-11-30):

    0x277E RgbCameraCreate (empty)   0x2780 InitSetImageResolution {1: stream type}   0x2781 Start (empty)
    0x2782 Stop (empty)              frames: 0x2785 on 52995, `27 85 | length u32 BE | body`

The body has the width at +12 and the height at +16 (u32 LE) and the HEVC access unit (Annex B; VPS,
SPS and PPS before each key frame) from +97. An empty Start is the firmware's "legacy host
(broadcast)": the stream belongs to whoever starts it, so 52995 is opened first and the control
connection kept open until Stop. frames.csv keeps each frame's header as u64 words, for the clock.
"""
import argparse
import os
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xreal  # noqa: E402

VIDEO_PORT = 52995
CREATE, RESOLUTION, START, STOP, FRAME = 0x277E, 0x2780, 0x2781, 0x2782, 0x2785
HEVC_AT = 97
EMPTY = b"\x1a\x00"


def request(c, command, body=EMPTY):
    reply = xreal.fields(c.transact(command, body))
    return reply.get(1, 0), reply


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("seconds", nargs="?", type=float, default=5)
    ap.add_argument("--out", default="/tmp/eye-rgb")
    ap.add_argument("--mode", type=int, default=None, help="stream type for InitSetImageResolution (9, 10, 12)")
    a = ap.parse_args(argv[1:])

    video = socket.create_connection((xreal.HOST, VIDEO_PORT), timeout=3)
    c = xreal.Control()
    os.makedirs(a.out, exist_ok=True)
    out = open(os.path.join(a.out, "video.h265"), "wb")
    log = open(os.path.join(a.out, "frames.csv"), "w")
    log.write("index,host_ns,width,height,bytes," + ",".join(f"h{o}" for o in range(0, HEVC_AT - 7, 8)) + "\n")
    count, started, size = 0, False, None
    try:
        if a.mode is not None:
            print(f"create: status {request(c, CREATE)[0]}")
            body = b"\x08" + xreal.varint(a.mode)
            print(f"resolution {a.mode}: status {request(c, RESOLUTION, b'\\x1a' + bytes([len(body)]) + body)[0]}")
        status, reply = request(c, START)
        print(f"start: status {status} {reply}")
        started = True
        if status != 0:
            return 1
        buf, t0, first = b"", time.monotonic(), None
        video.settimeout(1.0)
        while time.monotonic() - t0 < a.seconds:
            try:
                chunk = video.recv(1 << 20)
            except socket.timeout:
                print("no video for 1 s")
                continue
            if not chunk:
                print("the glasses closed the video stream")
                break
            buf += chunk
            while len(buf) >= 6:
                magic, length = struct.unpack(">HI", buf[:6])
                if len(buf) < 6 + length:
                    break
                body, buf = buf[6:6 + length], buf[6 + length:]
                if magic != FRAME or length < HEVC_AT:
                    print(f"message 0x{magic:04x}, {length} bytes")
                    continue
                if first is None:
                    first = (time.monotonic() - t0) * 1000
                width, height = struct.unpack_from("<II", body, 12)
                size = (width, height)
                words = [struct.unpack_from("<Q", body, o)[0] for o in range(0, HEVC_AT - 7, 8)]
                log.write(f"{count},{time.monotonic_ns()},{width},{height},{length - HEVC_AT}," + ",".join(map(str, words)) + "\n")
                out.write(body[HEVC_AT:])
                count += 1
        took = time.monotonic() - t0
        print(f"{count} frames in {took:.1f} s ({count / took:.1f} fps), {size}, first after "
              f"{'none' if first is None else f'{first:.0f} ms'}; in {a.out}")
    finally:
        out.close()
        log.close()
        if started:
            try:
                print(f"stop: status {request(c, STOP)[0]}")
            except IOError as e:
                print(f"stop: {e}")
        c.close()
        video.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
