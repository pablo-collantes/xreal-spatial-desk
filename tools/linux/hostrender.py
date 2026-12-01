"""Host render from Linux: the glasses hold still what the host draws. Standard library only.

The host's frames carry the pose each was drawn from, and the host streams its head poses to the
glasses' remote tracker (lsr/lsrcard.c, desk/hostrender.c; docs/research/notes-lsr-host-render.md).
This is the rest: the connection to the control port that tells the glasses' pilot (scene mode 1,
glasses mode LSR) and stays open while it runs, and the glasses' own log. lsr/lsr.py and
desk/desk.py --lsr use it.

A frame whose record decodes puts the glasses' compositor in host render by itself, and one that
doesn't takes it out at once; 0x2829 tells pilot the same (it stops the menu, and refuses recenters
while on). Glasses mode LSR (render message 205 in 0x2AF8) is sent as XREAL's software does, though
the 1S is in LSR already. With the net log on (0x2828) the glasses' modules connect to this machine
(169.254.2.10:51989) and write their own log.
"""
import collections
import random
import re
import socket
import struct
import threading
import time

import xreal

HEARTBEAT = 0x2710
BUTTON = 0x272E
NET_LOG = 0x2828
SCENE_MODE = 0x2829
DEVICE_MESSAGE = 0x2AF8
SET_GLASSES_MODE = 205
LSR = 2
RENDERING = 32
HEARTBEAT_BODY = 33
BEAT_S = 0.05
SILENT_S = 1.5
LOG_PORT = 51989
# The compositor's lines worth seeing as they come.
SHOWN = re.compile(r"scene_mode changed|not_shown|space:\d+ scene|recenter|Warp error|invalid scene|unsupported|"
                   r"unexpected metadata|metadata_internal|change glasses mode|perception_type|pose_error|LSR", re.I)
# The compositor's status, every 1000 frames: host render is scene 1 with the remote tracker (100); a
# duty of 0 is the display off (the glasses taken off).
STATUS = re.compile(r"space:\d+ scene:(\d+) plane:\d+ percep:(\d+) .*?duty:([\d.]+) src/read_\d+/\d+:(\d+x\d+)")


class Link:
    """One connection to 52999 that stays open, with a heartbeat every 50 ms whose answers give the
    glasses' clock, as XREAL's own software keeps. Commands sent through it share it."""

    def __init__(self):
        self.s = socket.create_connection((xreal.HOST, xreal.CONTROL_PORT), timeout=3)
        self.s.settimeout(None)
        self.write_lock = threading.Lock()
        self.pending = {}
        self.txid = random.randrange(0x10000)
        self.samples = collections.deque(maxlen=40)
        self.offset_ns = None
        self.last_answer = time.monotonic()
        self.open = True
        self.why = None
        threading.Thread(target=self.read, daemon=True).start()
        threading.Thread(target=self.beat, daemon=True).start()

    def send(self, data):
        if not self.open:
            raise IOError(f"the link to the glasses {self.why}")
        with self.write_lock:
            self.s.sendall(data)

    def transact(self, command, body, wait=3.0):
        self.txid = (self.txid + 1) & 0x7FFFFFFF
        key = (command, self.txid)
        done = threading.Event()
        self.pending[key] = [done, None]
        try:
            self.send(struct.pack(">HII", command, len(body) + 4, self.txid | 0x80000000) + body)
            if not done.wait(wait):
                raise IOError(f"no reply to 0x{command:04x}")
            reply = self.pending[key][1]
            if isinstance(reply, Exception):
                raise reply
            return reply
        finally:
            self.pending.pop(key, None)

    def get(self, command):
        return xreal.fields(self.transact(command, xreal.GET))

    def set(self, command, body):
        f = xreal.fields(self.transact(command, body))
        if f.get(1, 0) != 0:
            raise IOError(f"the glasses rejected 0x{command:04x} (status {f[1]})")
        return f

    def late_warp(self):
        """Glasses mode LSR: render message 205 in a device message. No reply comes."""
        inner = struct.pack(">HI", SET_GLASSES_MODE, 2) + bytes([0x18, LSR])
        record = bytearray(32)
        struct.pack_into("<Q", record, 0, RENDERING)
        struct.pack_into("<I", record, 28, len(inner))
        self.send(struct.pack(">HI", DEVICE_MESSAGE, len(record) + len(inner)) + bytes(record) + inner)

    def close(self, why="closed"):
        if not self.open:
            return
        self.open, self.why = False, why
        try:
            self.s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.s.close()
        for done, _ in list(self.pending.values()):
            done.set()

    def beat(self):
        body = bytearray(HEARTBEAT_BODY)
        body[0] = 1
        while self.open:
            if self.offset_ns is not None and time.monotonic() - self.last_answer > SILENT_S:
                print(f"glasses link: no heartbeat answer for {SILENT_S} s")
                self.close("went quiet")
                return
            struct.pack_into("<Q", body, 1, time.monotonic_ns())
            try:
                self.send(struct.pack(">HI", HEARTBEAT, len(body)) + bytes(body))
            except OSError as e:
                self.close(f"failed to send: {e}")
                return
            time.sleep(BEAT_S)

    def read(self):
        seen = collections.Counter()
        try:
            while self.open:
                kind, length = struct.unpack(">HI", xreal.recv_exact(self.s, 6))
                if length > 1 << 20:
                    raise IOError(f"bad frame length {length}")
                rest = xreal.recv_exact(self.s, length)
                t4 = time.monotonic_ns()
                if kind == HEARTBEAT and length >= 25 and rest[0] == 0:
                    self.heard(rest, t4)
                elif kind == BUTTON:
                    print(f"glasses button: {rest.hex()}")
                elif kind == xreal.UNSUPPORTED and length >= 2:
                    command = struct.unpack_from(">H", rest)[0]
                    for (c, t), slot in list(self.pending.items()):
                        if c == command:
                            slot[1] = IOError(f"0x{command:04x} is not supported by this firmware")
                            slot[0].set()
                elif length >= 4 and (kind, struct.unpack_from(">I", rest)[0] & 0x7FFFFFFF) in self.pending:
                    slot = self.pending[(kind, struct.unpack_from(">I", rest)[0] & 0x7FFFFFFF)]
                    slot[1] = rest[4:]
                    slot[0].set()
                elif seen[kind] < 3:
                    seen[kind] += 1
                    print(f"glasses link: 0x{kind:04x}, {length} bytes: {rest[:48].hex()}")
        except (OSError, IOError, struct.error) as e:
            if self.open:
                print(f"glasses link dropped: {e}")
                self.close("dropped")

    def heard(self, b, t4):
        t1, t2, t3 = struct.unpack_from("<QQQ", b, 1)
        if not (t1 and t2 and t3):
            return
        rtt = (t4 - t1) - (t3 - t2)
        if not 0 <= rtt <= 1_000_000_000:
            return
        self.last_answer = time.monotonic()
        self.samples.append(((t2 - t1 + t3 - t4) // 2, rtt))
        best = min(self.samples, key=lambda s: s[1])
        if self.offset_ns is None and len(self.samples) >= 3:
            print(f"glasses link: their clock is {best[0] / 1e9:+.3f} s from ours, round trip {best[1] / 1e6:.2f} ms")
        if len(self.samples) >= 3:
            self.offset_ns = best[0]


class NetLog:
    """The glasses' own log: their modules connect here and write lines (0x2828 turns it on)."""

    def __init__(self, path):
        self.path = path
        self.f = open(path, "a", buffering=1)
        self.lines = 0
        self.watch = False  # host render should be on: say so when the status says it isn't
        self.lost = False
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("0.0.0.0", LOG_PORT))
        self.server.listen(16)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        n = 0
        while True:
            try:
                conn, peer = self.server.accept()
            except OSError:
                return
            n += 1
            threading.Thread(target=self.lines_from, args=(conn, n), daemon=True).start()

    def lines_from(self, conn, n):
        buf = b""
        with conn:
            while True:
                try:
                    chunk = conn.recv(65536)
                except OSError:
                    return
                if not chunk:
                    return
                buf += chunk
                *lines, buf = buf.split(b"\n")
                for raw in lines:
                    line = raw.decode("utf-8", "replace").rstrip()
                    self.lines += 1
                    self.f.write(f"{time.monotonic():.3f} [{n}] {line}\n")
                    if SHOWN.search(line):
                        print(f"glasses: {line[-220:]}", flush=True)
                    status = STATUS.search(line)
                    if status:
                        self.status(*status.groups())

    def status(self, scene, percep, duty, src):
        held = scene == "1" and percep == "100"
        if not self.watch or float(duty) == 0:
            return
        if not held and not self.lost:
            self.lost = True
            print(f"\n*** The glasses are NOT holding the picture: their compositor is in scene {scene} with tracker {percep},\n"
                  f"*** reading {src} of each frame. The frames' records aren't being read, so nothing is held still.\n"
                  f"*** Quit (Alt+Shift+X) and start again.\n", flush=True)
        elif held and self.lost:
            self.lost = False
            print("glasses: holding the picture again (scene 1, tracker 100)", flush=True)

    def close(self):
        self.server.close()
        self.f.close()


def start(log_path=None, settle_s=1.5):
    """Into host render, once the host's frames carry their records: the link, kept open; the
    glasses' log into [log_path] if given, on [settle_s] before; scene mode 1; glasses mode LSR.
    (link, log); SystemExit if the glasses won't, with the link closed."""
    log = NetLog(log_path) if log_path else None
    link = Link()
    try:
        deadline = time.monotonic() + 3
        while link.offset_ns is None and time.monotonic() < deadline:
            time.sleep(0.05)
        if link.offset_ns is None:
            raise SystemExit("the glasses didn't answer the heartbeat")
        # Unused in host render, but the glasses read the frame through a smaller window when
        # their own picture is small, and twice that went with no records read: kept, to compare.
        size, distance = link.get(xreal.GET_SCREEN_SIZE).get(2, 0.0), link.get(xreal.GET_DISTANCE).get(2, 0.0)
        print(f"the glasses' own picture: size {size:.2f}, {distance:.1f} m")
        if log:
            link.set(NET_LOG, xreal.int_body(1))
        time.sleep(settle_s)
        status = xreal.fields(link.transact(SCENE_MODE, xreal.int_body(1))).get(1, 0)
        if status != 0:
            raise SystemExit(f"the glasses refused scene mode 1 (status {status})")
        link.late_warp()
        if log:
            log.watch = True
    except BaseException:
        stop(link, log, netlog=bool(log))
        raise
    return link, log


def stop(link=None, log=None, netlog=False):
    """Out of host render: scene mode 0 (and the net log off if [netlog]), through [link] if it's
    still open, else a connection of its own; then the link and the log closed."""
    c = link if link and link.open else None
    if log:
        log.watch = False
    try:
        c = c or xreal.Control()
        c.transact(SCENE_MODE, xreal.EMPTY_SET)
        print("scene mode 0")
        if netlog:
            c.transact(NET_LOG, xreal.int_body(0))
            print("net log off")
    except (OSError, IOError) as e:
        print(f"leaving host render: {e}")
    finally:
        if c and c is not link:
            c.close()
        if link:
            link.close()
        if log:
            print(f"the glasses' log: {log.lines} lines in {log.path}")
            log.close()
