#!/usr/bin/env python3
"""The hand as a mouse, from the XREAL Eye on the glasses: FAH-S finds the hand in the Eye's colour video and a
virtual mouse (uinput) moves and clicks, so it works everywhere a mouse does, xdesk's arrange mode (Alt+Q: drag to
move a window in the room) included.

    LD_LIBRARY_PATH=/tmp/migraphx-pkg/root/opt/rocm/lib:/tmp/migraphx-pkg/root/opt/rocm/lib/migraphx/lib \\
      /tmp/ort-migraphx/bin/python tools/linux/hands/handmouse.py --ep migraphx --seconds 120
    ... --dry-run          # track and log only; the mouse is not touched
    ... --hand left        # follow the left hand (default right)
    ... --show-port 0      # don't draw the hand in the glasses

Gestures (one hand, raised in front of you; a hand lower than --min-pitch, on the keyboard, does nothing):
    move the hand            the cursor follows where the hand is seen from the eye (palm centre), in the room
    thumb + index pinch      left button: a quick pinch clicks, a held pinch drags
    thumb + middle pinch     right button
    index + middle together, ring and pinky curled   scroll: move the hand up and down
    drop the hand out of view and raise it again     lift the mouse (the cursor stays where it was)

What it sees is drawn in the glasses (xdesk, desk/handview.h): the hand's joints over the real hand, coloured by
the gesture (light blue pointing, green click or drag, orange right click, violet scroll, grey too low), a line
between the thumb and a fingertip that lights up as they near a pinch, and a line at the bottom left saying what
it thinks the hand is doing, even when the hand is below the glasses' picture.

How it points: a ray from the camera (next to the eyes) through the palm centre, turned into xdesk's world by the
head's orientation at the frame's capture time (xdesk sends it on UDP 47995, `--pose-out`), so turning the head
doesn't move the cursor: only the hand does. Without xdesk's poses the ray stays in the camera's frame, and turning
the head moves the cursor too (printed at start). The cursor moves by the ray's change in angle x --gain, at
--px-per-deg (xdesk's arrange cursor: ~44 px a degree on the 1S); the device is set to a flat acceleration profile
in Hyprland so a degree is always the same distance.

A click lands where the hand pointed before the pinch: the last --rewind-ms of motion is taken back at the press,
and nothing moves until the pinched hand has moved --drag-deg (so a click isn't a small drag).

Each frame goes to --log (CSV): times, the hand, the angles raw and filtered, the pinch ratios, what was sent.
`--analyse <log>` prints jitter (the filtered angle's spread while the hand is held still), rates and clicks.

The FAH weights are research / non-commercial only (docs/research/notes-hand-tracking-fah.md).
"""
import argparse
import collections
import csv
import fcntl
import math
import os
import signal
import socket
import struct
import sys
import threading
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
import hands  # noqa: E402
import xreal  # noqa: E402

VIDEO_PORT = 52995
START, STOP, FRAME = 0x2781, 0x2782, 0x2785
HEVC_AT = 97
POSE_PORT = 47995
SHOW_PORT = 47996
CALIBRATION = os.path.expanduser("~/.local/state/xreal-desk/calibration-1s.json")
# check_imu_cam.py on a 1S (2026-11-30): the picture moves as the gyro says 8 ms after the frame's stamp.
FRAME_TO_IMU_NS = 8_000_000


# ---- the camera: intrinsics of the 1280x720 stream, its axes in the IMU's ----

def camera_model(path, w=1280, h=720):
    """K, distortion, R (camera -> IMU) and where the camera is from the middle of the eyes (IMU axes, m), from the
    factory calibration xdesk keeps; the stream is the centred 16:9 band of the 2016x1512 picture
    (tools/linux/vio/make_config.py). Without the file: K from a 93 degree width, the camera 3 cm ahead of the eyes."""
    import json

    try:
        cal = json.load(open(path))
        rgb, slam = cal["RGB_camera"]["device_1"], cal["SLAM_camera"]["device_1"]
        fw, fh = rgb["resolution"]
        s, y0 = w / fw, (fh - fw * h / w) / 2
        K = np.array([[rgb["fc"][0] * s, 0, rgb["cc"][0] * s], [0, rgb["fc"][1] * s, (rgb["cc"][1] - y0) * s], [0, 0, 1]])
        x, y, z, qw = slam["imu_q_cam"]  # JPL: R_CtoI
        n = math.sqrt(x * x + y * y + z * z + qw * qw)
        x, y, z, qw = x / n, y / n, z / n, qw / n
        v = np.array([x, y, z])
        skew = np.array([[0, -z, y], [z, 0, -x], [-y, x, 0]])
        R = (2 * qw * qw - 1) * np.eye(3) - 2 * qw * skew + 2 * np.outer(v, v)
        disp = cal["display"]
        eyes = (np.array(disp["target_p_left_display"]) + np.array(disp["target_p_right_display"])) / 2
        return K, np.array(rgb["kc"], np.float64), R, np.array(slam["imu_p_cam"]) - eyes, "factory calibration"
    except (OSError, KeyError, ValueError):
        return hands.fov_K(93, h, w).astype(np.float64), np.zeros(5), np.eye(3), np.array([0, 0, 0.03]), "a guessed 93 degree width"


def qmat(w, x, y, z):
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
                     [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
                     [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]])


def slerp(a, b, t):
    d = float(np.dot(a, b))
    if d < 0:
        b, d = -b, -d
    if d > 0.9995:
        q = a + (b - a) * t
    else:
        th = math.acos(d)
        q = (math.sin((1 - t) * th) * a + math.sin(t * th) * b) / math.sin(th)
    return q / np.linalg.norm(q)


class HeadPoses:
    """xdesk's head orientations (sensor -> world, on the glasses' clock), from UDP; looked up by a frame's time."""

    def __init__(self, port=POSE_PORT):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(("127.0.0.1", port))
        self.s.settimeout(0.5)
        self.ring = collections.deque(maxlen=1000)  # 4 s at 250 a second
        self.lock = threading.Lock()
        self.n = 0
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                b = self.s.recv(64)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(b) < 36 or b[:4] != b"XDH1":
                continue
            ts, _ = struct.unpack_from("<QQ", b, 4)
            q = np.array(struct.unpack_from("<4f", b, 20), np.float64)
            with self.lock:
                self.ring.append((ts, q))
                self.n += 1

    def at(self, t):
        """sensor -> world rotation at glasses time t, or None (no pose within 50 ms of it)."""
        with self.lock:
            ring = list(self.ring)
        if not ring:
            return None
        ts = [r[0] for r in ring]
        i = int(np.searchsorted(ts, t))
        if i == 0 or i == len(ring):
            k = 0 if i == 0 else len(ring) - 1
            return qmat(*ring[k][1]) if abs(int(ts[k]) - int(t)) < 50_000_000 else None
        (t0, q0), (t1, q1) = ring[i - 1], ring[i]
        if t1 - t0 > 50_000_000:
            return None
        return qmat(*slerp(q0, q1, (t - t0) / max(t1 - t0, 1)))


# ---- the Eye's colour video (tools/linux/eye_rgb.py): the newest decoded frame ----

class EyeVideo:
    def __init__(self):
        import av

        self.av = av
        self.video = socket.create_connection((xreal.HOST, VIDEO_PORT), timeout=3)
        self.ctl = xreal.Control()
        self.cond = threading.Condition()
        self.latest, self.seq, self.frames, self.stopped, self.error = None, 0, 0, False, None
        self.dec = av.CodecContext.create("hevc", "r")
        self.dec.thread_type = "SLICE"  # frame threads hold frames back: latency
        status = xreal.fields(self.ctl.transact(START, xreal.EMPTY_SET, wait=10.0)).get(1, 0)
        if status != 0:
            self.close()
            raise SystemExit(f"the glasses refused the camera (status {status}); is the XREAL Eye on?")
        self.started = time.monotonic()
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        buf = b""
        self.video.settimeout(1.0)
        try:
            while not self.stopped:
                try:
                    chunk = self.video.recv(1 << 20)
                except socket.timeout:
                    if not self.frames and time.monotonic() - self.started > 4:
                        self.error = "no video 4 s after Start: the camera is stuck; unplug the glasses and plug them back in"
                        break
                    continue
                if not chunk:
                    self.error = "the glasses closed the video stream"
                    break
                buf += chunk
                while len(buf) >= 6:
                    magic, length = struct.unpack(">HI", buf[:6])
                    if len(buf) < 6 + length:
                        break
                    body, buf = buf[6:6 + length], buf[6 + length:]
                    if magic != FRAME or length < HEVC_AT:
                        continue
                    t_recv = time.monotonic_ns()
                    captured = struct.unpack_from("<Q", body, 24)[0]
                    for f in self.dec.decode(self.av.Packet(body[HEVC_AT:])):
                        with self.cond:
                            self.latest = (f, captured, t_recv)
                            self.seq += 1
                            self.frames += 1
                            self.cond.notify()
        except OSError as e:
            self.error = f"video: {e}"
        with self.cond:
            self.stopped = True
            self.cond.notify()

    def next(self, after, timeout=1.0):
        """The newest frame after sequence number [after]: (seq, bgr, captured ns glasses clock, received ns host)."""
        with self.cond:
            self.cond.wait_for(lambda: self.seq > after or self.stopped, timeout)
            if self.seq <= after:
                return None
            f, captured, t_recv = self.latest
            seq = self.seq
        return seq, f.to_ndarray(format="bgr24"), captured, t_recv

    def close(self):
        self.stopped = True
        try:
            self.ctl.transact(STOP, xreal.EMPTY_SET)  # even after a failed Start: the camera may run all the same
        except (OSError, IOError) as e:
            print(f"camera stop: {e}", file=sys.stderr)
        self.ctl.close()
        self.video.close()


# ---- the virtual mouse (uinput; the device node's ACL lets the seat's user open it) ----

class Mouse:
    EV_SYN, EV_KEY, EV_REL = 0, 1, 2
    REL_X, REL_Y, REL_WHEEL, REL_WHEEL_HI_RES = 0, 1, 8, 11
    BTN = {"left": 0x110, "right": 0x111, "middle": 0x112}
    NAME = "fah-handmouse"

    def __init__(self):
        self.fd = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
        fcntl.ioctl(self.fd, 0x40045564, self.EV_KEY)  # UI_SET_EVBIT
        fcntl.ioctl(self.fd, 0x40045564, self.EV_REL)
        for b in self.BTN.values():
            fcntl.ioctl(self.fd, 0x40045565, b)  # UI_SET_KEYBIT
        for r in (self.REL_X, self.REL_Y, self.REL_WHEEL, self.REL_WHEEL_HI_RES):
            fcntl.ioctl(self.fd, 0x40045566, r)  # UI_SET_RELBIT
        fcntl.ioctl(self.fd, 0x405C5503, struct.pack("<HHHH80sI", 0x06, 0x1D6B, 0x0F48, 1, self.NAME.encode(), 0))  # UI_DEV_SETUP, BUS_VIRTUAL
        fcntl.ioctl(self.fd, 0x5501)  # UI_DEV_CREATE
        self.down, self.rx, self.ry, self.rw, self.notch = set(), 0.0, 0.0, 0.0, 0

    def ev(self, t, c, v):
        os.write(self.fd, struct.pack("<qqHHi", 0, 0, t, c, v))

    def move(self, dx, dy):
        """Sub-pixel motion is kept and sent once it adds up to a pixel. Returns the pixels sent."""
        self.rx, self.ry = self.rx + dx, self.ry + dy
        ix, iy = int(self.rx), int(self.ry)
        if ix or iy:
            self.rx, self.ry = self.rx - ix, self.ry - iy
            if ix:
                self.ev(self.EV_REL, self.REL_X, ix)
            if iy:
                self.ev(self.EV_REL, self.REL_Y, iy)
            self.ev(self.EV_SYN, 0, 0)
        return ix, iy

    def wheel(self, notches):
        """High-resolution wheel (120 a notch), with the notch events too once a whole one adds up."""
        self.rw += notches * 120
        hi = int(self.rw)
        if not hi:
            return 0
        self.rw -= hi
        self.ev(self.EV_REL, self.REL_WHEEL_HI_RES, hi)
        self.notch += hi
        whole = int(self.notch / 120)
        if whole:
            self.notch -= whole * 120
            self.ev(self.EV_REL, self.REL_WHEEL, whole)
        self.ev(self.EV_SYN, 0, 0)
        return hi

    def button(self, name, down):
        if (name in self.down) == down:
            return
        self.ev(self.EV_KEY, self.BTN[name], 1 if down else 0)
        self.ev(self.EV_SYN, 0, 0)
        (self.down.add if down else self.down.discard)(name)

    def close(self):
        for b in list(self.down):
            self.button(b, False)
        try:
            fcntl.ioctl(self.fd, 0x5502)  # UI_DEV_DESTROY
        finally:
            os.close(self.fd)


def flat_acceleration(name):
    """Hyprland's per-device settings: no pointer acceleration, so the hand's degrees map to pixels linearly."""
    import subprocess

    lua = f'hl.device({{ name = "{name}", accel_profile = "flat", sensitivity = 0 }})'
    r = subprocess.run(["hyprctl", "eval", lua], capture_output=True, text=True)
    return r.returncode == 0 and "error" not in (r.stdout + r.stderr).lower()


def toast(text):
    """A line in view for 3 s, through xdesk's command FIFO (nothing if xdesk isn't running)."""
    path = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), "xdesk.cmd")
    try:
        fd = os.open(path, os.O_WRONLY | os.O_NONBLOCK)
        os.write(fd, f"toast {text}\n".encode())
        os.close(fd)
    except OSError:
        pass


class HandView:
    """The hand as the tracker sees it, to xdesk to draw over the real one: one datagram a frame (desk/handview.h)."""

    STATES = {"none": 0, "point": 1, "left": 2, "right": 3, "scroll": 4, "low": 5}
    OFF = 6
    SEEN, IN_WORLD, PRESS_HELD, DRY_RUN, IS_RIGHT = 1, 2, 4, 8, 16

    def __init__(self, port, a):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addr, self.a = ("127.0.0.1", port), a

    def send(self, state, flags=0, pinch=(0.0, 0.0), joints=None):
        b = b"XDK1" + struct.pack("<BBH4f", state, flags, 0, pinch[0], pinch[1], self.a.pinch_on, self.a.pinch_off)
        b += (np.zeros((21, 3)) if joints is None else joints).astype("<f4").tobytes()
        try:
            self.s.sendto(b, self.addr)
        except OSError:
            pass


def joints_seen(h, K, dist, R_ci, cam_from_eyes, Rw):
    """The hand's 21 joints in xdesk's world axes, metres from the eyes: each along its ray through the picture
    (where it is seen, exactly) at FAH's depth for it."""
    import cv2

    und = cv2.undistortPoints(h["joints2d"].reshape(-1, 1, 2).astype(np.float64), K, dist).reshape(-1, 2)
    z = h["joints3d"][:, 2].astype(np.float64)
    cam = np.c_[und * z[:, None], z]
    return (cam @ R_ci.T + cam_from_eyes) @ Rw.T


# ---- filtering and gestures ----

class OneEuro:
    def __init__(self, mincutoff=1.0, beta=0.3, dcutoff=1.0):
        self.mc, self.beta, self.dc = mincutoff, beta, dcutoff
        self.x = self.dx = self.t = None

    @staticmethod
    def alpha(cutoff, dt):
        tau = 1 / (2 * math.pi * cutoff)
        return 1 / (1 + tau / dt)

    def __call__(self, x, t):
        if self.t is None or t <= self.t:
            self.x, self.dx, self.t = x, 0.0, t
            return x
        dt = t - self.t
        dx = (x - self.x) / dt
        self.dx += self.alpha(self.dc, dt) * (dx - self.dx)
        self.x += self.alpha(self.mc + self.beta * abs(self.dx), dt) * (x - self.x)
        self.t = t
        return self.x


def features(h):
    """Hand-size-relative measures from FAH's 3D joints (camera frame, metres)."""
    j = h["joints3d"].astype(np.float64)
    s = float(np.linalg.norm(j[0] - j[9])) or 1e-3  # wrist to middle MCP, ~8-9 cm
    d = lambda a, b: float(np.linalg.norm(j[a] - j[b])) / s
    # a finger is curled when its tip is nearer the wrist than its MCP (ratio < 1); extended ~1.6-2
    curl = [float(np.linalg.norm(j[t] - j[0]) / max(np.linalg.norm(j[m] - j[0]), 1e-4)) for m, t in ((5, 8), (9, 12), (13, 16), (17, 20))]
    return dict(scale=s, pinch_i=d(4, 8), pinch_m=d(4, 12), tips_im=d(8, 12), curl=curl, dist=float(np.linalg.norm(j[[0, 5, 9, 13, 17]].mean(0))))


class Gestures:
    """Hysteresis and minimum frames on each gesture; one state at a time: idle / point / left / right / scroll."""

    def __init__(self, a):
        self.a = a
        self.state, self.cand, self.cand_n = "point", None, 0

    def wanted(self, f):
        a = self.a
        if self.state == "left":
            return "left" if f["pinch_i"] < a.pinch_off else "point"
        if self.state == "right":
            return "right" if f["pinch_m"] < a.pinch_off else "point"
        if f["pinch_i"] < a.pinch_on and f["pinch_m"] > a.pinch_off:
            return "left"
        if f["pinch_m"] < a.pinch_on and f["pinch_i"] > a.pinch_off:
            return "right"
        c = f["curl"]
        scroll_pose = c[0] > 1.3 and c[1] > 1.3 and c[2] < 1.1 and c[3] < 1.1 and f["tips_im"] < 0.45 and f["pinch_i"] > a.pinch_off
        if self.state == "scroll":
            return "scroll" if c[0] > 1.2 and c[1] > 1.2 and c[2] < 1.2 and c[3] < 1.2 else "point"
        return "scroll" if scroll_pose else "point"

    def __call__(self, f):
        w = self.wanted(f)
        if w == self.state:
            self.cand, self.cand_n = None, 0
            return self.state
        need = 1 if w == "point" else self.a.min_frames  # letting go is immediate; a gesture must hold
        self.cand_n = self.cand_n + 1 if w == self.cand else 1
        self.cand = w
        if self.cand_n >= need:
            self.state, self.cand, self.cand_n = w, None, 0
        return self.state


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--ep", default="migraphx", help="migraphx | webgpu | cpu | vitisai (the NPU)")
    p.add_argument("--hand", default="right", choices=("right", "left", "any"))
    p.add_argument("--seconds", type=float, default=0, help="stop after this long (0: Ctrl+C)")
    p.add_argument("--dry-run", action="store_true", help="track and log; no mouse")
    p.add_argument("--gain", type=float, default=1.5, help="cursor degrees per degree the hand moves")
    p.add_argument("--px-per-deg", type=float, default=44.0, help="cursor pixels per degree (xdesk's arrange cursor on the 1S: ~44)")
    p.add_argument("--min-pitch", type=float, default=-35.0, help="a hand lower than this (degrees from the eyes' horizon) does nothing")
    p.add_argument("--pinch-on", type=float, default=0.25, help="thumb-to-fingertip distance / hand size that presses")
    p.add_argument("--pinch-off", type=float, default=0.40, help="... and that releases")
    p.add_argument("--min-frames", type=int, default=2, help="frames a gesture must hold")
    p.add_argument("--rewind-ms", type=float, default=100, help="motion taken back at a press")
    p.add_argument("--drag-deg", type=float, default=1.0, help="a pressed hand moves this far before the cursor follows")
    p.add_argument("--scroll-gain", type=float, default=0.6, help="wheel notches per degree the hand moves while scrolling")
    p.add_argument("--mincutoff", type=float, default=1.0)
    p.add_argument("--beta", type=float, default=0.3)
    p.add_argument("--det-every", type=int, default=10)
    p.add_argument("--fixed-batch", type=int, default=1)
    p.add_argument("--no-head", action="store_true", help="ignore xdesk's head poses (the ray stays in the camera's frame)")
    p.add_argument("--show-port", type=int, default=SHOW_PORT, help="xdesk draws the hand from UDP here (0: don't send)")
    p.add_argument("--log", default=None, help="CSV per frame (default /tmp/handmouse/<time>.csv)")
    p.add_argument("--analyse", default=None, metavar="CSV", help="summarise a log and exit")
    a = p.parse_args()
    if a.analyse:
        return analyse(a.analyse)

    def stop(*_):
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, stop)
    K, dist, R_ci, cam_from_eyes, k_from = camera_model(CALIBRATION)
    import cv2

    side = {"right": True, "left": False, "any": None}[a.hand]
    t0 = time.perf_counter()
    tr = hands.HandTracker(ep=a.ep, track=True, det_every=a.det_every, max_hands=1, side=side, fixed_batch=a.fixed_batch)
    print(f"# FAH-S on {tr.pose.sess.get_providers()[0]} ({time.perf_counter() - t0:.1f} s to load); intrinsics from {k_from}: "
          f"fx {K[0, 0]:.1f} cx {K[0, 2]:.1f} cy {K[1, 2]:.1f}", file=sys.stderr)
    poses = None if a.no_head else HeadPoses()
    mouse = None if a.dry_run else Mouse()
    view = HandView(a.show_port, a) if a.show_port else None
    if mouse:
        time.sleep(0.3)  # the compositor sees the new device
        print("# Hyprland: flat acceleration for the hand mouse" if flat_acceleration(Mouse.NAME) else
              "# Hyprland's device setting failed: the hand mouse has pointer acceleration", file=sys.stderr)
    log_path = a.log or time.strftime("/tmp/handmouse/%Y%m%d-%H%M%S.csv")
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    log = open(log_path, "w", newline="")
    cols = ("t_recv", "t_done", "seq", "det", "hand", "score", "u", "v", "head", "yaw", "pitch", "fyaw", "fpitch", "dist", "scale",
            "pinch_i", "pinch_m", "tips_im", "curl_i", "curl_m", "curl_r", "curl_p", "state", "dx", "dy", "wheel", "infer_ms")
    w = csv.writer(log)
    w.writerow(cols)
    eye = EyeVideo()
    toast(f"hand mouse on ({a.hand} hand)" + (" - dry run" if a.dry_run else ""))
    gest = Gestures(a)
    fy, fp = OneEuro(a.mincutoff, a.beta), OneEuro(a.mincutoff, a.beta)
    sent = collections.deque()  # (t, dx, dy) pixels sent, for the rewind at a press
    prev = None  # (filtered yaw, pitch, in xdesk's world or not) last frame, with a hand
    held = [0.0, 0.0]  # degrees moved while a button is down, before the cursor follows
    following = True
    seq, n_frames, n_hands, head_ok, started = 0, 0, 0, 0, time.monotonic()
    last_print, warned_head, said_axes = started, False, False
    print(f"# running{'' if not a.seconds else f' {a.seconds:.0f} s'}; log {log_path}", file=sys.stderr)
    try:
        while not a.seconds or time.monotonic() - started < a.seconds:
            got = eye.next(seq)
            if got is None:
                if eye.error or eye.stopped:
                    print(eye.error or "video stopped", file=sys.stderr)
                    break
                continue
            seq, img, captured, t_recv = got
            n_frames += 1
            tm = {}
            found = tr(img, K, timing=tm)
            now = time.perf_counter()
            row = dict(t_recv=t_recv, seq=seq, det=int(tm.get("det_infer", 0) > 0), infer_ms=round(tm.get("total", 0) * 1e3, 2))
            Rw = poses.at(captured + FRAME_TO_IMU_NS) if poses else None
            if Rw is not None and not said_axes:  # a check on the axes: level, looking ahead, this is near 0 0
                c = Rw @ R_ci @ np.array([0, 0, 1.0])
                print(f"# head poses from xdesk; the camera looks {math.degrees(math.atan2(c[0], -c[2])):.0f} deg right, "
                      f"{math.degrees(math.asin(max(-1, min(1, c[1])))):.0f} deg up in xdesk's world", file=sys.stderr)
                said_axes = True
            if poses and Rw is None and not warned_head and time.monotonic() - started > 3:
                print("# no head poses from xdesk (restart the desk with the new build): turning the head moves the cursor",
                      file=sys.stderr)
                warned_head = True
            state, dx, dy, wh = "none", 0.0, 0.0, 0.0
            seen = None
            if found:
                h = found[0]
                f = features(h)
                j2 = h["joints2d"][[0, 5, 9, 13, 17]].mean(0)
                und = cv2.undistortPoints(j2.reshape(1, 1, 2).astype(np.float64), K, dist).reshape(2)
                ray = R_ci @ np.array([und[0], und[1], 1.0])
                ray /= np.linalg.norm(ray)
                if Rw is not None:
                    d = Rw @ ray  # xdesk's world: x right, y up, z behind
                    head_ok += 1
                else:
                    d = np.array([ray[0], -ray[1], -ray[2]])  # the camera's frame, as if the head were still
                yaw, pitch = math.degrees(math.atan2(d[0], -d[2])), math.degrees(math.asin(max(-1, min(1, d[1]))))
                if prev is not None and prev[2] != (Rw is not None):  # the head poses came or went: start again
                    prev = None
                    fy, fp = OneEuro(a.mincutoff, a.beta), OneEuro(a.mincutoff, a.beta)
                if prev is not None:  # continuous yaw for the filter
                    yaw = prev[0] + ((yaw - prev[0] + 180) % 360 - 180)
                raised = pitch >= a.min_pitch if Rw is not None else True
                t = time.monotonic()
                syaw, spitch = fy(yaw, t), fp(pitch, t)
                seen = h
                row.update(hand="R" if h["is_right"] else "L", score=round(h["score"], 3), u=round(float(j2[0]), 1), v=round(float(j2[1]), 1),
                           head=int(Rw is not None), yaw=round(yaw, 3), pitch=round(pitch, 3), fyaw=round(syaw, 3), fpitch=round(spitch, 3),
                           dist=round(f["dist"], 3), scale=round(f["scale"], 4), pinch_i=round(f["pinch_i"], 3), pinch_m=round(f["pinch_m"], 3),
                           tips_im=round(f["tips_im"], 3), curl_i=round(f["curl"][0], 3), curl_m=round(f["curl"][1], 3),
                           curl_r=round(f["curl"][2], 3), curl_p=round(f["curl"][3], 3))
                if not raised:
                    state = "low"
                    if gest.state in ("left", "right") and mouse:
                        mouse.button(gest.state, False)
                    gest.state, prev, following = "point", None, True
                else:
                    was = gest.state
                    state = gest(f)
                    if prev is not None:
                        dyaw, dpitch = syaw - prev[0], spitch - prev[1]
                        if abs(dyaw) > 25 or abs(dpitch) > 25:  # a recenter, or a jump: no motion this frame
                            dyaw = dpitch = 0.0
                        if state != was and state in ("left", "right"):
                            following = False
                            held = [0.0, 0.0]
                            if mouse:  # the click lands where the hand pointed before the pinch
                                back = [(x, y) for (ts, x, y) in sent if ts > t - a.rewind_ms / 1e3]
                                bx, by = -sum(x for x, _ in back), -sum(y for _, y in back)
                                mouse.move(bx, by)
                                mouse.button(state, True)
                            sent.clear()
                            dyaw = dpitch = 0.0
                        elif state != was and was in ("left", "right"):
                            if mouse:
                                mouse.button(was, False)
                            following = True
                            dyaw = dpitch = 0.0
                        if state in ("left", "right") and not following:
                            held[0] += dyaw
                            held[1] += dpitch
                            if math.hypot(*held) >= a.drag_deg:
                                following = True
                                dyaw, dpitch = held
                            else:
                                dyaw = dpitch = 0.0
                        if state == "scroll":
                            wh = dpitch * a.scroll_gain
                            if mouse:
                                mouse.wheel(wh)
                        else:
                            k = a.gain * a.px_per_deg
                            dx, dy = dyaw * math.cos(math.radians(spitch)) * k, -dpitch * k
                            if mouse:
                                ix, iy = mouse.move(dx, dy)
                                if ix or iy:
                                    sent.append((t, ix, iy))
                    prev = (syaw, spitch, Rw is not None)
                while sent and sent[0][0] < time.monotonic() - 1:
                    sent.popleft()
                n_hands += 1
            else:
                if gest.state in ("left", "right") and mouse:
                    mouse.button(gest.state, False)  # the hand went: let go
                gest.state, prev, following = "point", None, True
                fy, fp = OneEuro(a.mincutoff, a.beta), OneEuro(a.mincutoff, a.beta)
            if view:
                flags = view.DRY_RUN if a.dry_run else 0
                joints, pinch = None, (0.0, 0.0)
                if seen is not None:
                    flags |= view.SEEN | (view.IS_RIGHT if seen["is_right"] else 0)
                    flags |= view.PRESS_HELD if state in ("left", "right") and not following else 0
                    pinch = (f["pinch_i"], f["pinch_m"])
                    if Rw is not None:
                        flags |= view.IN_WORLD
                        joints = joints_seen(seen, K, dist, R_ci, cam_from_eyes, Rw)
                view.send(view.STATES.get(state, 0), flags, pinch, joints)
            row.update(state=state, dx=round(dx, 2), dy=round(dy, 2), wheel=round(wh, 3), t_done=time.monotonic_ns())
            w.writerow([row.get(c, "") for c in cols])
            if time.monotonic() - last_print >= 2:
                el = time.monotonic() - started
                print(f"{el:5.0f} s  {n_frames / el:4.1f} fps  hand in {100 * n_hands / max(n_frames, 1):3.0f}% of frames  "
                      f"head poses {'yes' if head_ok else 'no'}  state {state:6s}  {tm.get('total', 0) * 1e3:5.1f} ms", file=sys.stderr)
                last_print = time.monotonic()
    except KeyboardInterrupt:
        pass
    finally:
        if mouse:
            mouse.close()
        if view:
            view.send(view.OFF)
        eye.close()
        log.close()
        toast("hand mouse off")
        el = time.monotonic() - started
        print(f"# {n_frames} frames in {el:.0f} s ({n_frames / max(el, 1e-3):.1f} fps), a hand in {n_hands}; log {log_path}", file=sys.stderr)
    analyse(log_path)


def analyse(path):
    """Jitter while held still, rates, gestures, from a log."""
    rows = list(csv.DictReader(open(path)))
    if not rows:
        print("empty log")
        return
    t = np.array([int(r["t_done"]) for r in rows]) / 1e9
    dur = t[-1] - t[0]
    hand = [r for r in rows if r["hand"]]
    proc = np.array([(int(r["t_done"]) - int(r["t_recv"])) / 1e6 for r in rows])
    inf = np.array([float(r["infer_ms"]) for r in rows])
    print(f"{len(rows)} frames in {dur:.1f} s ({len(rows) / max(dur, 1e-3):.1f} fps); a hand in {len(hand)} ({100 * len(hand) / len(rows):.0f}%); "
          f"head poses on {sum(r['head'] == '1' for r in hand)}")
    print(f"per frame: tracker {np.median(inf):.1f} ms median / {np.percentile(inf, 95):.1f} p95; frame arrival to mouse event "
          f"{np.median(proc):.1f} / {np.percentile(proc, 95):.1f} ms (+ ~38 ms camera to PC before that)")
    # still: windows of 0.5 s where the raw angle stays within 1.5 degrees, no button
    th = np.array([int(r["t_done"]) / 1e9 for r in hand])
    yaw = np.array([float(r["yaw"]) for r in hand])
    pit = np.array([float(r["pitch"]) for r in hand])
    fyaw = np.array([float(r["fyaw"]) for r in hand])
    fpit = np.array([float(r["fpitch"]) for r in hand])
    st = [r["state"] for r in hand]
    raw_sd, filt_sd, i = [], [], 0
    while i < len(hand):
        j = i
        while j < len(hand) and th[j] - th[i] < 0.5:
            j += 1
        if j - i >= 10 and j < len(hand) and all(s == "point" for s in st[i:j]) and np.ptp(yaw[i:j]) < 1.5 and np.ptp(pit[i:j]) < 1.5:
            # spread about a line (slow drift of the hand isn't jitter)
            for v, out in ((yaw, raw_sd), (pit, raw_sd), (fyaw, filt_sd), (fpit, filt_sd)):
                x = th[i:j] - th[i]
                c = np.polyfit(x, v[i:j], 1)
                out.append(float(np.std(v[i:j] - np.polyval(c, x))))
            i = j
        else:
            i += 1
    if raw_sd:
        print(f"held still ({len(raw_sd) // 2} half-second windows): jitter (SD about a line) raw {np.median(raw_sd):.3f} deg, "
              f"filtered {np.median(filt_sd):.3f} deg (= {np.median(filt_sd) * 44:.1f} px at 44 px/deg, x gain)")
    else:
        print("no still stretch of 0.5 s found")
    trans = collections.Counter()
    for a, b in zip(st, st[1:]):
        if a != b:
            trans[(a, b)] += 1
    presses = {k: v for k, v in trans.items() if k[0] == "point"}
    print("gestures started: " + (", ".join(f"{b} {n}" for (_, b), n in sorted(presses.items())) or "none"))
    pi = np.array([float(r["pinch_i"]) for r in hand]) if hand else np.array([0])
    print(f"thumb-index / hand size: min {pi.min():.2f}, 5% {np.percentile(pi, 5):.2f}, median {np.median(pi):.2f}; "
          f"hand size {np.median([float(r['scale']) for r in hand]) * 100:.1f} cm, distance {np.median([float(r['dist']) for r in hand]):.2f} m"
          if hand else "")


if __name__ == "__main__":
    main()
