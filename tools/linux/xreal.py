#!/usr/bin/env python3
"""The XREAL One's and 1S's control channel and IMU stream, from a Linux host. Standard library only.

    tools/linux/xreal.py state              # model, firmware, shape, size, distance, mode
    tools/linux/xreal.py state --json       # the same, plus diagonal range, angle and last brightness/tint, as JSON
    tools/linux/xreal.py shape 32:9         # One: 16:9, 21:9, 32:9; 1S: 16:10, 21:9, 32:9, 16:18. The display re-plugs
    tools/linux/xreal.py mode anchor        # anchor, follow, sideview, ultrawide
    tools/linux/xreal.py recenter
    tools/linux/xreal.py brightness 5       # 0-9; the glasses have no getter, so the value sent is remembered
    tools/linux/xreal.py dimmer clear       # lens tint: clear, medium, dark (or 0, 1, 2); remembered too
    tools/linux/xreal.py size 1.04          # the shape's size factor, or a diagonal: size 690in
    tools/linux/xreal.py distance 10        # metres, 1-10
    tools/linux/xreal.py stabilizer on      # on/off
    tools/linux/xreal.py sixdof on          # Anchor in 6DoF (the menu's Spatial Anchor); only with the XREAL Eye on
    tools/linux/xreal.py imu 5              # rate, gaps and clock of the IMU stream for 5 s
    tools/linux/xreal.py get 271d           # any getter by its command number
    tools/linux/xreal.py set 271c 5         # any integer setter (brightness 5)
    tools/linux/xreal.py setf 289e 1.1      # any float setter (size factor)

The glasses are 169.254.2.1 on their USB NCM link; Linux routes there directly, no binding needed.
Which glasses they are comes from their USB product id (model()): the One and the 1S speak the same
protocol on firmware 2.1.0, but number their shapes differently (MODELS).
Wire format and command table: docs/research/notes-xreal-usb-protocol.md §2.
"""
import collections
import glob
import json
import math
import os
import random
import socket
import struct
import sys
import time

HOST = "169.254.2.1"
CONTROL_PORT = 52999
SENSOR_PORT = 52998

GET_FIRMWARE = 0x271D
GET_CONFIG = 0x271F  # the factory calibration, JSON (~215 KB); read by xr-tools and one-xr too
GET_DSP = 0x272D
SET_BRIGHTNESS = 0x271C  # 0..9, no known getter
SET_DIMMER = 0x2727  # lens tint 0 clear, 1, 2 darkest; no known getter
RECENTER = 0x2827
SET_SPATIAL_MODE = 0x282C
GET_SPATIAL_MODE = 0x28B5
GET_ASPECT = 0x286A
SET_ASPECT = 0x286B
GET_SCREEN_SIZE = 0x289D
SET_SCREEN_SIZE = 0x289E
GET_DISTANCE = 0x28A0
SET_DISTANCE = 0x28A1
GET_DIAGONAL_RANGE = 0x28B8
GET_DIAGONAL = 0x28B9
GET_STABILIZER = 0x28A6
SET_STABILIZER = 0x28A7
# The X1's 6DoF ("Spatial Anchor", translation_enable in the firmware): with the XREAL Eye on, Anchor
# holds the picture as the head moves, not only as it turns. Refused with no camera. 2026-11-30 on the 1S.
GET_SIX_DOF = 0x28A4
SET_SIX_DOF = 0x28A5

UNSUPPORTED = 0xFFDE
SENSOR_MAGIC = (0x2836, 0x2736)

MODES = {"anchor": 0, "follow": 1, "sideview": 2, "ultrawide": 3}
TINTS = {"clear": 0, "medium": 1, "dark": 2}
BRIGHTNESS_MAX = 9
DISTANCE_RANGE = (1.0, 10.0)

# A model of glasses: its USB product ids, its shapes (name -> firmware slot), the display each slot gives
# the host (slot -> width, height), and `flat`, the slot of its own panel's shape, which the desk runs in.
Model = collections.namedtuple("Model", "name slug products shapes pixels flat")
# Slots measured on 2.1.0 by a sweep of SET_ASPECT. The One refuses 0 and 4.
ONE = Model("XREAL One", "one", (0x0438,), {"16:9": 1, "21:9": 3, "32:9": 2},
            {1: (1920, 1080), 3: (2560, 1080), 2: (3840, 1080)}, flat=1)
# The 1S (2026-11-29): its panel is 1920x1200, slot 4; it refuses 0 and 1 (5002) and rejects 6 and 8
# (10001); 5 gives the same 3840x1080 as 2. 16:10 is UltraWide (0x2825) 0, every other shape 1.
ONE_S = Model("XREAL 1S", "1s", (0x043D, 0x043E), {"16:10": 4, "21:9": 3, "32:9": 2, "16:18": 7},
              {4: (1920, 1200), 3: (2560, 1080), 2: (3840, 1080), 5: (3840, 1080), 7: (1920, 2160)}, flat=4)
# Others of vendor 3318 (the One Pro, 0x0436) are taken for a One, as they were before there was a 1S.
MODELS = (ONE, ONE_S)

GET = b"\x18\x00"
EMPTY_SET = b"\x1a\x00"


def varint(v):
    out = bytearray()
    while v & ~0x7F:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def int_body(v):
    b = varint(v)
    return bytes([0x1A, 1 + len(b), 0x08]) + b


def float_body(v):
    return b"\x1a\x05\x0d" + struct.pack("<f", v)


def read_varint(p, i):
    result = shift = 0
    while i < len(p) and shift < 64:
        b = p[i]
        i += 1
        result |= (b & 0x7F) << shift
        if not b & 0x80:
            break
        shift += 7
    return result, i


def fields(body):
    """A reply body `22 <len> <fields>`: field number -> int (varint), float (fixed32) or bytes."""
    out = {}
    if len(body) < 2 or body[0] != 0x22:
        return out
    length, i = read_varint(body, 1)
    end = min(len(body), i + length)
    while i < end:
        tag, i = read_varint(body, i)
        field, kind = tag >> 3, tag & 7
        if kind == 0:
            out[field], i = read_varint(body, i)
        elif kind == 1:
            i += 8
        elif kind == 2:
            n, i = read_varint(body, i)
            out[field] = body[i:i + n]
            i += n
        elif kind == 5:
            out[field] = struct.unpack_from("<f", body, i)[0]
            i += 4
        else:
            break
    return out


def model():
    """The plugged-in glasses' Model, by the USB product id in sysfs; ONE when none of MODELS is there."""
    for d in glob.glob("/sys/bus/usb/devices/*"):
        try:
            with open(os.path.join(d, "idVendor")) as f:
                vendor = f.read().strip()
            with open(os.path.join(d, "idProduct")) as f:
                product = int(f.read(), 16)
        except (OSError, ValueError):
            continue
        if vendor == "3318":
            for m in MODELS:
                if product in m.products:
                    return m
    return ONE


def recv_exact(s, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = s.recv(n - len(buf))
        if not chunk:
            raise IOError("the glasses closed the connection")
        buf += chunk
    return bytes(buf)


class Control:
    def __init__(self):
        self.s = socket.create_connection((HOST, CONTROL_PORT), timeout=3)
        self.txid = random.randrange(0x10000)

    def close(self):
        self.s.close()

    def transact(self, command, body, wait=3.0):
        self.txid = (self.txid + 1) & 0x7FFFFFFF
        self.s.settimeout(wait)
        self.s.sendall(struct.pack(">HII", command, len(body) + 4, self.txid | 0x80000000) + body)
        deadline = time.monotonic() + wait
        while time.monotonic() < deadline:
            magic, length = struct.unpack(">HI", recv_exact(self.s, 6))
            if length > 1 << 20:
                raise IOError(f"bad frame length {length}")
            rest = recv_exact(self.s, length)
            if magic == UNSUPPORTED and length >= 2 and struct.unpack_from(">H", rest)[0] == command:
                raise IOError(f"0x{command:04x} is not supported by this firmware")
            if magic != command or length < 4 or struct.unpack_from(">I", rest)[0] & 0x7FFFFFFF != self.txid:
                continue  # an event, or a reply to someone else
            return rest[4:]
        raise IOError(f"no reply to 0x{command:04x}")

    def get(self, command):
        return fields(self.transact(command, GET))

    def set(self, command, body):
        f = fields(self.transact(command, body))
        if f.get(1, 0) != 0:
            raise IOError(f"the glasses rejected 0x{command:04x} (status {f[1]})")
        return f


def show(v):
    if isinstance(v, bytes):
        try:
            return v.decode()
        except UnicodeDecodeError:
            return v.hex()
    if isinstance(v, float):
        return f"{v:.3f}"
    return str(v)


def state(c, glasses=None):
    glasses = glasses or model()
    shape = {v: k for k, v in glasses.shapes.items()}
    mode = {v: k for k, v in MODES.items()}
    aspect = c.get(GET_ASPECT).get(2, 0)
    spatial = c.get(GET_SPATIAL_MODE).get(2, 0)
    rng = c.get(GET_DIAGONAL_RANGE)
    print(f"model       {glasses.name}")
    print(f"firmware    {show(c.get(GET_FIRMWARE).get(2, b''))}")
    print(f"dsp         {show(c.get(GET_DSP).get(2, b''))}")
    print(f"shape       slot {aspect} ({shape.get(aspect, 'unknown')})")
    print(f"mode        {spatial} ({mode.get(spatial, 'unknown')})")
    print(f"size        {show(c.get(GET_SCREEN_SIZE).get(2, 0.0))}")
    print(f"distance    {show(c.get(GET_DISTANCE).get(2, 0.0))} m")
    print(f"diagonal    {show(c.get(GET_DIAGONAL).get(2, 0.0))} in (allowed {show(rng.get(2, 0.0))}-{show(rng.get(3, 0.0))})")
    print(f"stabilizer  {c.get(GET_STABILIZER).get(2, 0)}")
    six = six_dof(c)
    print(f"6dof        {'unsupported' if six is None else int(six)}")


def calibration(c):
    """The glasses' factory calibration (display intrinsics and their pose in the IMU's frame, the IMU's
    own), parsed."""
    raw = c.get(GET_CONFIG).get(2, b"")
    if not raw:
        raise IOError("the glasses gave no calibration")
    return json.loads(raw)


def display_rotation(cal):
    """The displays' rotation in the IMU's frame, both eyes averaged: a quaternion x, y, z, w. The
    displays' axes are a camera's (x right, y down, z forward); the IMU's are within a degree of them."""
    d = cal["display"]
    if d.get("target_type") != "IMU":
        raise ValueError(f"display poses are relative to {d.get('target_type')}, not the IMU")
    left, right = d["target_q_left_display"], d["target_q_right_display"]
    if sum(a * b for a, b in zip(left, right)) < 0:
        right = [-v for v in right]
    q = [a + b for a, b in zip(left, right)]
    n = math.sqrt(sum(v * v for v in q))
    return [v / n for v in q]


def horizontal_degrees(diagonal, width, distance, height=1080):
    """The horizontal angle a screen of `diagonal` inches and `width`x`height` pixels fills at `distance` m."""
    if diagonal <= 0 or width <= 0 or distance <= 0:
        return 0.0
    half = diagonal * 0.0254 * width / math.hypot(width, height) / 2
    return math.degrees(2 * math.atan(half / distance))


def size_range(c):
    """(smallest factor, largest factor, inches per factor) for the current shape at the current distance.

    The glasses give the range only in inches (GET_DIAGONAL_RANGE fields 2 and 3), so it is divided by the
    inches one unit of the factor makes now: GET_DIAGONAL / GET_SCREEN_SIZE.
    """
    size = c.get(GET_SCREEN_SIZE).get(2, 0.0)
    diagonal = c.get(GET_DIAGONAL).get(2, 0.0)
    rng = c.get(GET_DIAGONAL_RANGE)
    if size <= 0 or diagonal <= 0:
        raise IOError("the glasses reported no screen size")
    per = diagonal / size
    return rng.get(2, 0.0) / per, rng.get(3, 0.0) / per, per


def state_dict(c, full=True, glasses=None):
    """The state as one dict: what `state` prints plus the derived limits and angle. `full` adds firmware and DSP."""
    glasses = glasses or model()
    shapes = {v: k for k, v in glasses.shapes.items()}
    modes = {v: k for k, v in MODES.items()}
    out = {"model": glasses.name, "shapes": list(glasses.shapes)}
    if full:
        out["firmware"] = show(c.get(GET_FIRMWARE).get(2, b""))
        out["dsp"] = show(c.get(GET_DSP).get(2, b""))
    slot = c.get(GET_ASPECT).get(2, 0)
    spatial = c.get(GET_SPATIAL_MODE).get(2, 0)
    size = c.get(GET_SCREEN_SIZE).get(2, 0.0)
    distance = c.get(GET_DISTANCE).get(2, 0.0)
    diagonal = c.get(GET_DIAGONAL).get(2, 0.0)
    rng = c.get(GET_DIAGONAL_RANGE)
    low, high = rng.get(2, 0.0), rng.get(3, 0.0)
    per = diagonal / size if size > 0 else 0.0
    width, height = glasses.pixels.get(slot, (0, 0))
    out.update(
        shapeSlot=slot,
        shape=shapes.get(slot, "unknown"),
        width=width,
        height=height,
        mode=spatial,
        modeName=modes.get(spatial, "unknown"),
        size=size,
        sizeMin=low / per if per else 0.0,
        sizeMax=high / per if per else 0.0,
        distance=distance,
        diagonal=diagonal,
        diagonalMin=low,
        diagonalMax=high,
        inchesPerSize=per,
        degrees=horizontal_degrees(diagonal, width, distance, height),
        stabilizer=bool(c.get(GET_STABILIZER).get(2, 0)),
        sixDof=six_dof(c),
    )
    last = remembered()
    out["brightness"] = last.get("brightness")  # the last value sent: the glasses can't be asked
    out["dimmer"] = last.get("dimmer")
    return out


# Brightness and tint have no getter, so the last value sent is kept here (as the Android app keeps it
# in its preferences). Outside the repo: it is per machine, not source.
def _memory_path():
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return os.path.join(base, "xreal", "last-set.json")


def remembered():
    try:
        with open(_memory_path()) as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def remember(key, value):
    data = remembered()
    data[key] = value
    path = _memory_path()
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + ".tmp", "w") as f:
            json.dump(data, f)
        os.replace(path + ".tmp", path)
    except OSError:
        pass  # remembering is a convenience; the glasses already have the value


def set_brightness(c, level):
    level = int(level)
    if not 0 <= level <= BRIGHTNESS_MAX:
        raise ValueError(f"brightness is 0-{BRIGHTNESS_MAX}, not {level}")
    c.set(SET_BRIGHTNESS, int_body(level))
    remember("brightness", level)
    return level


def set_dimmer(c, tint):
    tint = TINTS[tint] if tint in TINTS else int(tint)
    if tint not in TINTS.values():
        raise ValueError(f"the tint is {', '.join(TINTS)} or 0-2, not {tint}")
    c.set(SET_DIMMER, int_body(tint))
    remember("dimmer", tint)
    return tint


def set_distance(c, metres):
    metres = float(metres)
    low, high = DISTANCE_RANGE
    if not low <= metres <= high:
        raise ValueError(f"the distance is {low:g}-{high:g} m, not {metres:g}")
    c.set(SET_DISTANCE, float_body(metres))
    return metres


def set_size(c, factor=None, inches=None):
    """Sets the size factor, given directly or as a diagonal in inches, within the current shape's range."""
    low, high, per = size_range(c)
    if inches is not None:
        factor = float(inches) / per
    factor = float(factor)
    slack = 0.0005  # the range comes back as floats; a value a rounding away from an end is that end
    if not low - slack <= factor <= high + slack:
        raise ValueError(f"the size is {low:.3f}-{high:.3f} here ({low * per:.0f}-{high * per:.0f} in), not {factor:.3f}")
    factor = min(max(factor, low), high)
    c.set(SET_SCREEN_SIZE, float_body(factor))
    return factor


BUSY = 5001  # a setter refused for now: the One at 120 Hz, the 1S for a few seconds after a shape switch
SHAPE_TRIES = 3
SHAPE_RETRY_S = 1.5


def set_shape(c, slot):
    """SET_ASPECT to [slot], again after a moment while the glasses answer BUSY: the 1S refuses a second
    switch within about 3 s of the first (measured 2026-11-29)."""
    for attempt in range(SHAPE_TRIES):
        status = fields(c.transact(SET_ASPECT, int_body(slot))).get(1, 0)
        if status != BUSY or attempt == SHAPE_TRIES - 1:
            break
        time.sleep(SHAPE_RETRY_S)
    if status != 0:
        raise IOError(f"the glasses rejected 0x{SET_ASPECT:04x} (status {status})")


def set_stabilizer(c, on):
    if isinstance(on, str):
        if on.lower() not in ("on", "off", "1", "0", "true", "false"):
            raise ValueError(f"the stabilizer is on or off, not {on}")
        on = on.lower() in ("on", "1", "true")
    c.set(SET_STABILIZER, int_body(1 if on else 0))
    return bool(on)


def six_dof(c):
    """Whether Anchor holds the picture in 6DoF; None on firmware without the switch."""
    try:
        return bool(c.get(GET_SIX_DOF).get(2, 0))
    except IOError as e:
        if "not supported" in str(e):
            return None
        raise


def set_six_dof(c, on):
    """6DoF on or off, read back: the glasses only take on with the XREAL Eye plugged in."""
    if isinstance(on, str):
        if on.lower() not in ("on", "off", "1", "0", "true", "false"):
            raise ValueError(f"6dof is on or off, not {on}")
        on = on.lower() in ("on", "1", "true")
    c.set(SET_SIX_DOF, int_body(1 if on else 0))
    now = six_dof(c)
    if now != bool(on):
        raise IOError(f"6dof reads {now} after setting it {'on' if on else 'off'}; is the XREAL Eye plugged in?")
    return now


def imu(seconds):
    """Reads the IMU stream: sample rate, the biggest gaps, and how the glasses' clock runs against ours."""
    s = socket.create_connection((HOST, SENSOR_PORT), timeout=3)
    start = time.monotonic_ns()
    n = mags = 0
    first = last = None
    gaps = []
    lost = 0
    counter = None
    try:
        while time.monotonic_ns() - start < seconds * 1e9:
            magic, length = struct.unpack(">HI", recv_exact(s, 6))
            body = recv_exact(s, length)
            now = time.monotonic_ns()
            if magic not in SENSOR_MAGIC or length < 0x48:
                continue
            kind = struct.unpack_from("<I", body, 0x18)[0]
            if kind != 0x0B:
                mags += 1
                continue
            ts = struct.unpack_from("<Q", body, 0x08)[0]
            frame = int.from_bytes(body[0x45:0x48], "little")
            if counter is not None:
                lost += max(0, ((frame - counter) & 0xFFFFFF) - 1)
            counter = frame
            if last is not None:
                gaps.append(ts - last[0])
            if first is None:
                first = (ts, now)
            last = (ts, now)
            n += 1
    finally:
        s.close()
    if n < 2:
        print("no IMU samples")
        return
    span = (last[0] - first[0]) / 1e9
    host = (last[1] - first[1]) / 1e9
    gaps.sort()
    print(f"imu         {n} samples in {span:.2f} s of glasses time: {n / span:.0f} Hz; {mags} other reports")
    print(f"gaps        median {gaps[len(gaps) // 2] / 1e6:.3f} ms, 99% {gaps[int(len(gaps) * 0.99)] / 1e6:.3f} ms, max {gaps[-1] / 1e6:.3f} ms")
    print(f"lost        {lost} by the frame counter")
    print(f"clock       glasses ran {(span - host) / host * 1e6:+.0f} ppm against this host")


def main(argv):
    if len(argv) < 2:
        print(__doc__.strip())
        return 2
    cmd, args = argv[1], argv[2:]
    if cmd == "imu":
        imu(float(args[0]) if args else 5)
        return 0
    if cmd in ("brightness", "dimmer", "size", "distance", "stabilizer", "sixdof") and not args:
        print(f"{cmd} needs a value; see {argv[0]} --help", file=sys.stderr)
        return 2
    c = Control()
    try:
        if cmd == "state":
            if "--json" in args:
                print(json.dumps(state_dict(c)))
            else:
                state(c)
        elif cmd == "brightness":
            print(f"brightness {set_brightness(c, args[0])}")
        elif cmd == "dimmer":
            tint = set_dimmer(c, args[0])
            print(f"tint {next(k for k, v in TINTS.items() if v == tint)} ({tint})")
        elif cmd == "size":
            value = args[0].rstrip('"')
            if value.endswith("in"):
                factor = set_size(c, inches=float(value[:-2]))
            elif args[0].endswith('"'):
                factor = set_size(c, inches=float(value))
            else:
                factor = set_size(c, float(value))
            print(f"size {factor:.3f} ({c.get(GET_DIAGONAL).get(2, 0.0):.0f} in)")
        elif cmd == "distance":
            print(f"distance {set_distance(c, args[0]):g} m")
        elif cmd == "stabilizer":
            print(f"stabilizer {'on' if set_stabilizer(c, args[0]) else 'off'}")
        elif cmd == "sixdof":
            print(f"6dof {'on' if set_six_dof(c, args[0]) else 'off'}")
        elif cmd == "shape":
            glasses = model()
            if not args or args[0] not in glasses.shapes:
                raise ValueError(f"the {glasses.name}'s shapes are {', '.join(glasses.shapes)}")
            set_shape(c, glasses.shapes[args[0]])
            print(f"shape {args[0]} set; the glasses re-plug their display in a few seconds")
        elif cmd == "mode":
            c.set(SET_SPATIAL_MODE, int_body(MODES[args[0]]))
            print(f"mode {args[0]} set")
        elif cmd == "recenter":
            c.set(RECENTER, EMPTY_SET)
            print("recentered")
        elif cmd == "get":
            f = c.get(int(args[0], 16))
            print(" ".join(f"{k}={show(v)}" for k, v in sorted(f.items())) or "(empty)")
        elif cmd == "set":
            c.set(int(args[0], 16), int_body(int(args[1])))
            print("ok")
        elif cmd == "setf":
            c.set(int(args[0], 16), float_body(float(args[1])))
            print("ok")
        else:
            print(__doc__.strip())
            return 2
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    finally:
        c.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
