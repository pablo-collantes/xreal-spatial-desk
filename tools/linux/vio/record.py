#!/usr/bin/env python3
"""The XREAL Eye's colour video and the glasses' IMU, together, on the glasses' own clock: what
tools/linux/vio/xvio tracks the head in 6DoF from. Standard library only.

    tools/linux/vio/record.py 30 /tmp/vio/desk.xvio     # 30 s into a file, for xvio to replay
    tools/linux/vio/record.py 0 - | tools/linux/vio/build/xvio -   # live, until stopped
    tools/linux/vio/record.py 120 - --save /tmp/vio/live.xvio | ...  # live, and kept for a replay

The video is the 1280x720 HEVC stream on TCP 52995 (tools/linux/eye_rgb.py), the IMU the 1000 Hz
reports on TCP 52998 (xreal.py imu). Both carry the glasses' clock: a frame its capture time at +24
of its body, an IMU report its time at +8 (checked against each other 2026-11-30: frames reach the
host ~38 ms after capture, IMU reports ~1 ms).

The stream is b"XVIO1\\n", then records `kind u8 | time ns u64 LE | length u32 LE | payload`:
    1 IMU:   gyro x, y, z (rad/s), accel x, y, z (m/s^2), f32 LE, in the IMU's axes
    2 frame: width u32, height u32, frame counter u32, then the HEVC access unit (Annex B)
"""
import os
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import xreal  # noqa: E402

VIDEO_PORT = 52995
START, STOP, FRAME = 0x2781, 0x2782, 0x2785
HEVC_AT = 97
IMU_REPORT = 0x0B
MAGIC = b"XVIO1\n"
KIND_IMU, KIND_FRAME = 1, 2
NO_VIDEO_S = 4.0
START_WAIT_S = 10.0


class Writer:
    def __init__(self, out, copy=None):
        self.out, self.copy, self.lock, self.counts = out, copy, threading.Lock(), {KIND_IMU: 0, KIND_FRAME: 0}
        for f in (out, copy):
            if f:
                f.write(MAGIC)

    def put(self, kind, t, payload, flush=False):
        record = struct.pack("<BQI", kind, t, len(payload)) + payload
        with self.lock:
            if self.copy:
                self.copy.write(record)
            self.out.write(record)
            if flush:
                self.out.flush()
            self.counts[kind] += 1


def imu(w, stop, live):
    s = socket.create_connection((xreal.HOST, xreal.SENSOR_PORT), timeout=3)
    try:
        while not stop.is_set():
            magic, length = struct.unpack(">HI", xreal.recv_exact(s, 6))
            body = xreal.recv_exact(s, length)
            if magic not in xreal.SENSOR_MAGIC or length < 0x48 or struct.unpack_from("<I", body, 0x18)[0] != IMU_REPORT:
                continue
            # Each one flushed: xvio sends a pose per IMU report, and batches of 10 made them up to 10 ms late.
            w.put(KIND_IMU, struct.unpack_from("<Q", body, 0x08)[0], body[0x1C:0x34], flush=live)
    except (OSError, IOError) as e:
        if not stop.is_set():
            print(f"IMU stream: {e}", file=sys.stderr)
            stop.set()
    finally:
        s.close()


def main(argv):
    save = None
    if "--save" in argv:
        i = argv.index("--save")
        save, argv = argv[i + 1], argv[:i] + argv[i + 2:]
    if len(argv) < 3:
        print(__doc__.strip())
        return 2
    seconds, path = float(argv[1]), argv[2]
    live = path == "-"
    for p in (None if live else path, save):
        if p:
            os.makedirs(os.path.dirname(os.path.abspath(p)), exist_ok=True)
    out = sys.stdout.buffer if live else open(path, "wb")
    copy = open(save, "wb") if save else None
    w = Writer(out, copy)
    stop = threading.Event()

    video = socket.create_connection((xreal.HOST, VIDEO_PORT), timeout=3)
    c = xreal.Control()
    t = threading.Thread(target=imu, args=(w, stop, live), daemon=True)
    t.start()
    t0 = time.monotonic()
    try:
        try:
            # 3 s wasn't enough once, 1 s after xdesk switched the display to 120 Hz (2026-11-30).
            status = xreal.fields(c.transact(START, xreal.EMPTY_SET, wait=START_WAIT_S)).get(1, 0)
        except (OSError, IOError) as e:
            print(f"the glasses didn't answer the camera's Start in {START_WAIT_S:.0f} s ({e})", file=sys.stderr)
            return 1
        if status != 0:
            print(f"the glasses refused the camera (status {status}); is the XREAL Eye on?", file=sys.stderr)
            return 1
        answered = time.monotonic()
        print("recording" + (f" {seconds:.0f} s" if seconds else " until stopped") + "; waiting for video", file=sys.stderr)
        buf = b""
        video.settimeout(1.0)
        first = None
        while not stop.is_set() and (not seconds or time.monotonic() - t0 < seconds):
            try:
                chunk = video.recv(1 << 20)
            except socket.timeout:
                # The camera can take Start and send nothing (seen 2026-11-30 after a run was cut
                # short, until the glasses were re-plugged): say so rather than record IMU alone.
                if first is None and time.monotonic() - answered > NO_VIDEO_S:
                    print(f"no video {NO_VIDEO_S:.0f} s after Start: the camera is stuck; unplug the glasses and plug them back in",
                          file=sys.stderr)
                    return 1
                print("no video for 1 s", file=sys.stderr)
                continue
            if not chunk:
                print("the glasses closed the video stream", file=sys.stderr)
                break
            buf += chunk
            while len(buf) >= 6:
                magic, length = struct.unpack(">HI", buf[:6])
                if len(buf) < 6 + length:
                    break
                body, buf = buf[6:6 + length], buf[6 + length:]
                if magic != FRAME or length < HEVC_AT:
                    continue
                if first is None:
                    first = time.monotonic() - answered
                    print(f"video is flowing ({first * 1000:.0f} ms after Start)", file=sys.stderr)
                width, height = struct.unpack_from("<II", body, 12)
                captured = struct.unpack_from("<Q", body, 24)[0]
                counter = struct.unpack_from("<I", body, 44)[0]
                w.put(KIND_FRAME, captured, struct.pack("<III", width, height, counter) + body[HEVC_AT:], flush=live)
    except KeyboardInterrupt:
        pass
    except BrokenPipeError:
        pass  # xvio went
    finally:
        stop.set()
        try:
            # Even when Start had no reply: the camera may have started all the same.
            c.transact(STOP, xreal.EMPTY_SET)
        except (OSError, IOError) as e:
            print(f"stop: {e}", file=sys.stderr)
        c.close()
        video.close()
        t.join(timeout=2)
        took = time.monotonic() - t0
        print(f"{w.counts[KIND_FRAME]} frames ({w.counts[KIND_FRAME] / took:.1f}/s), {w.counts[KIND_IMU]} IMU "
              f"({w.counts[KIND_IMU] / took:.0f}/s) in {took:.1f} s" + ("" if live else f"; {path}"), file=sys.stderr)
        if not live:
            out.close()
        if copy:
            copy.close()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except BrokenPipeError:
        sys.exit(0)
