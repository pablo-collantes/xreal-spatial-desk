#!/usr/bin/env python3
"""Runs xdesk on the glasses, and puts the glasses and Hyprland back the way they were after.

    tools/linux/desk/desk.py                  # mirror HDMI-A-1 onto the three virtual monitors
    tools/linux/desk/desk.py --mirror none    # test pattern only
    tools/linux/desk/desk.py --hz 90          # 16:9 at 90 Hz instead of 120
    tools/linux/desk/desk.py --stabilizer     # the glasses' stabilizer takes the fast motion
    tools/linux/desk/desk.py --6dof           # with the XREAL Eye: the head's position too (xvio)
    tools/linux/desk/desk.py --lsr            # the glasses hold the picture still themselves (60 Hz)

While it runs the glasses are in their own panel's shape (16:9 on the One, 16:10 at 1920x1200 on
the 1S), Follow mode, stabilizer off: they show each frame head-locked, and xdesk turns the world
against the head. Their picture size and distance are the
desk's own: xdesk sets them (Ctrl+wheel, Ctrl+Shift+wheel in its space), keeps them in its layout,
and reads them back every 2 s, so a change from the glasses' buttons is followed too. They're put
back as they were at exit. Keys are in xdesk.c and app.c.

With --stabilizer (or Alt+Shift+S while it runs) the glasses' stabilizer is on instead: the X1
eases its picture toward the head itself, with no delay to speak of, and xdesk draws from the same
eased pose, so the X1 covers the fast motion and xdesk the slow. The X1 eases faster the further
behind it is, and so does xdesk: Alt+Shift+[ and ] tune the ease's time constant when close,
Alt+Shift+; and ' how far behind it goes twice as fast (both shown in view), until the room holds
still.

With --lsr the glasses hold the picture still themselves, as XREAL's SDK has them do
(docs/research/notes-lsr-host-render.md): xdesk writes into every frame the head pose it drew it
from and streams its head poses to the glasses (xdesk --host-render), and this puts the glasses in
host render (tools/linux/hostrender.py), where the X1 turns each strip of the frame to the head as
it lights up. Small text holds still while the head moves. It runs at 60 Hz (host render takes 60
or 72), the picture spans the displays' own angle from the factory calibration (no zoom, no picture
size or distance), and the stabilizer isn't used. The glasses' own log goes to
<state>/glasses-log-<time>.txt (--no-netlog: not).

With --6dof (the XREAL Eye on the 1S) xdesk also follows where the head is, not only where it
faces: tools/linux/vio runs beside it (record.py streams the Eye's camera and the IMU into xvio,
OpenVINS on the host) and sends the head's position to xdesk over UDP, so leaning in brings the
items nearer and stepping aside moves near ones against far ones. Lift the glasses gently from the
desk to start it (it begins at the first movement after a moment still); Alt+Shift+6 turns it off
and on to compare, and a recenter puts the eyes back in the middle. xvio's own log is
<state>/xvio.log. Build it first: tools/linux/vio/build.sh.

While it runs these work from any window (added to Hyprland at start, removed at exit, and only
where the key is free): Alt+Q arrange the space with the mouse (Alt+Q again or Esc: back to using
it), Alt+Shift+W the window used last into the space on a display of its own, or back onto the
monitors, Alt+Shift+R recenter, Alt+Shift+C calibrate (glasses lying still on the desk),
Alt+Shift+V pacing, Alt+Shift+H head-locked test, Alt+Shift+[ and ] prediction (the stabilizer's
time constant while it's on), Alt+Shift+; and ' the stabilizer's catch-up, Alt+Shift+S stabilizer,
Alt+Shift+6 6DoF (with --6dof), Alt+Shift+G the angle grid behind the items (off: black, which the
glasses don't light, so only the items are seen), Alt+Shift+X quit. Those are the defaults: the keys
panel (K while arranging) changes them, and xdesk writes the ones it has to
$XDG_RUNTIME_DIR/xdesk.binds, which this binds, and binds again whenever it changes.

A window in the space lives on a display of its own while the desk runs (a headless output named
XDESK-n, see displays.c); at exit it waits out of sight on a special workspace (special:xdesk...,
not onto the monitors), for the next run to bring back; if xdesk died without doing that, this
does it after.

What the glasses were before is kept in <state>/before.json (the One's; before-1s.json for the 1S)
until it has been put back: if the glasses are gone when the desk ends (asleep, unplugged), the next
run with the same glasses puts back that, not the desk's own settings it would otherwise find. The
head axes and gyro bias xdesk learns are kept per model the same way (xdesk --unit).

At 120 Hz the glasses refuse mode and shape changes (status 5001, measured 2026-11-29), so every
change is made at 90 Hz and 120 comes last; going back, 90 comes first. The 1S is treated the same.
"""
import argparse
import glob
import json
import math
import os
import re
import signal
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import hostrender  # noqa: E402
import xreal  # noqa: E402

SET_SCREEN_SIZE = 0x289E
SET_STABILIZER = 0x28A7
FOLLOW = 1
SETTLE_S = 2.5  # after a shape switch, as the Android app waits (SHAPE_SETTLE_MS)
SAFE_HZ = 90  # the rate of the flat shape that takes commands
VIO = os.path.join(os.path.dirname(HERE), "vio")
VIO_PORT = 47290  # xvio -> xdesk, the head's pose (UDP on localhost)
VIO_AFTER_S = 4  # the camera starts this long after the desk
LSR_AFTER_S = 2  # host render this long after the desk: its frames carry their records by then
MODBITS = {"SHIFT": 1, "CTRL": 4, "ALT": 8, "SUPER": 64}  # Hyprland's modmask
# The one command whose key the desk takes over if it's bound already (the binding's own line in the
# Hyprland config is run again at exit): without it there's no getting into the space to change it.
TAKE_OVER = "arrange"
# "stabilizer" is desk.py --toggle-stabilizer, which tells xdesk; the rest go into xdesk's FIFO.
STABILIZER = "stabilizer"


def hypr_env():
    env = dict(os.environ)
    env.setdefault("WAYLAND_DISPLAY", "wayland-1")
    if "HYPRLAND_INSTANCE_SIGNATURE" not in env:
        d = f"/run/user/{os.getuid()}/hypr"
        env["HYPRLAND_INSTANCE_SIGNATURE"] = max(os.listdir(d), key=lambda n: os.path.getmtime(os.path.join(d, n)))
    return env


def glasses_monitor(env):
    """Hyprland's monitor for the glasses: "XREAL One" or "XREAL 1S" in its description."""
    for m in json.loads(subprocess.check_output(["hyprctl", "monitors", "all", "-j"], env=env)):
        if any(g.name in m.get("description", "") or m.get("model") == g.name for g in xreal.MODELS):
            return m
    return None


def flat_mode(glasses, hz):
    """'WxH@hz' of [glasses]' own panel shape (xreal.Model.flat)."""
    w, h = glasses.pixels[glasses.flat]
    return f"{w}x{h}@{hz}"


def mode_of(m):
    return f"{m['width']}x{m['height']}@{round(m['refreshRate'])}"


def wait_for_mode(env, mode, timeout=15):
    """Until the glasses' monitor offers [mode] (after a shape switch re-plugs it); the monitor."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        m = glasses_monitor(env)
        if m and any(a.startswith(mode + ".") for a in m.get("availableModes", [])):
            return m
        time.sleep(0.5)
    raise SystemExit(f"the glasses never offered {mode}")


def set_mode(env, m, mode):
    lua = f'hl.monitor({{ output = "{m["name"]}", mode = "{mode}", position = "{m["x"]}x{m["y"]}", scale = 1 }})'
    subprocess.run(["hyprctl", "eval", lua], env=env, check=True, capture_output=True)


def key_name(mods, key):
    return mods.title().replace(" + ", "+") + "+" + key


def binds_path(env):
    return os.path.join(env.get("XDG_RUNTIME_DIR", "/tmp"), "xdesk.binds")


def read_binds(path):
    """xdesk's keys from any window, as its keys panel has them (keys.c writes them): (command,
    modifiers, key) as Hyprland names them; None if there's no file."""
    try:
        with open(path) as f:
            return [tuple(line.rstrip("\n").split("\t")) for line in f if line.count("\t") == 2]
    except OSError:
        return None


def config_bind_line(mods, key):
    """The line in ~/.config/hypr/*.lua that binds [mods] + [key], to run again later; or None."""
    want = re.compile(r'^\s*(o\.bind|hl\.bind)\(\s*"' + re.escape(f"{mods} + {key}") + r'"\s*,.*\)\s*(--.*)?$', re.I)
    for path in sorted(glob.glob(os.path.expanduser("~/.config/hypr/*.lua"))):
        with open(path) as f:
            for line in f:
                if want.match(line):
                    return re.sub(r"\)\s*--.*$", ")", line.strip())
    return None


def bind_keys(env, keys, skip=()):
    """The desk's commands [keys] (read_binds) on keys nobody else uses (or taken over), but for the
    commands in [skip]: the ones bound, to unbind later; the config lines that bound the taken-over
    ones before; and the ones left out because they're taken."""
    taken = {(b["modmask"], b["key"].lower()) for b in json.loads(subprocess.check_output(["hyprctl", "binds", "-j"], env=env))}
    fifo = os.path.join(env.get("XDG_RUNTIME_DIR", "/tmp"), "xdesk.cmd")
    bound, before, refused = [], [], []
    for cmd, mods, key in keys:
        if cmd in skip or not re.fullmatch(r"[\w+\- ]+", mods + key) or not re.fullmatch(r"[\w\-+]+", cmd):
            continue
        mask = sum(MODBITS.get(m.strip(), 0) for m in mods.split("+"))
        if (mask, key.lower()) in taken:
            line = config_bind_line(mods, key) if cmd == TAKE_OVER else None
            if not line:
                print(f"{key_name(mods, key)} is taken; '{cmd}' only works in the desk's window")
                refused.append((cmd, mods, key))
                continue
            subprocess.run(["hyprctl", "eval", f'hl.unbind("{mods} + {key}")'], env=env, capture_output=True)
            before.append(line)
            print(f"{key_name(mods, key)} is the desk's while it runs (put back after: {line})")
        if cmd == STABILIZER:
            shell = f"timeout 5 python3 -B {os.path.abspath(__file__)} --toggle-stabilizer"
        else:
            # A FIFO nobody reads would block the writer: timeout, and only if it's there.
            shell = f"timeout 1 sh -c '[ -p \"$0\" ] && echo {cmd} > \"$0\"' {fifo}"
        lua = f'hl.bind("{mods} + {key}", hl.dsp.exec_cmd([[{shell}]]), {{ description = "xdesk: {cmd}" }})'
        subprocess.run(["hyprctl", "eval", lua], env=env, check=True, capture_output=True)
        bound.append((mods, key))
    print("keys from any window: " + ", ".join(f"{key_name(m, k)} {c}" for c, m, k in keys if (m, k) in bound))
    return bound, before, refused


def unbind_keys(env, bound, before, quiet=False):
    for mods, key in bound:
        subprocess.run(["hyprctl", "eval", f'hl.unbind("{mods} + {key}")'], env=env, capture_output=True)
    for line in before:
        r = subprocess.run(["hyprctl", "eval", line], env=env, capture_output=True, text=True)
        if not quiet or r.returncode != 0:
            print(f"put back: {line}" if r.returncode == 0 else f"couldn't put back ({r.stdout.strip()}): {line}")


class Binder:
    """The keys from any window bound in Hyprland as xdesk has them: once its file appears, again
    whenever it changes (the keys panel), and unbound at the end. Commands in [skip] are left out."""

    def __init__(self, env, skip=()):
        self.env, self.skip, self.path = env, skip, binds_path(env)
        self.bound, self.before, self.seen = [], [], None
        self.lock = threading.Lock()
        self.stopping = threading.Event()
        threading.Thread(target=self.watch, daemon=True).start()

    def watch(self):
        while not self.stopping.wait(0.5):
            try:
                stamp = os.stat(self.path).st_mtime_ns
            except OSError:
                continue
            keys = read_binds(self.path) if stamp != self.seen else None
            if keys is None:
                continue
            self.seen = stamp
            with self.lock:
                if self.stopping.is_set():
                    return
                unbind_keys(self.env, self.bound, self.before, quiet=True)
                try:
                    self.bound, self.before, refused = bind_keys(self.env, keys, self.skip)
                except (OSError, ValueError, subprocess.CalledProcessError) as e:
                    print(f"couldn't bind the desk's keys: {e}")
                    self.bound, self.before, refused = [], [], []
            for cmd, mods, key in refused:
                tell_xdesk(f"toast {key_name(mods, key)} is Hyprland's already: {cmd} works only in the desk's window")

    def stop(self):
        self.stopping.set()
        with self.lock:
            unbind_keys(self.env, self.bound, self.before)
            self.bound, self.before = [], []


def take_back_displays(env):
    """Windows left on xdesk's displays (XDESK-n: it died before parking them) out of sight on
    special:xdesk, as xdesk leaves them, for the next run to find (not onto the monitors), and the
    displays removed."""
    monitors = json.loads(subprocess.check_output(["hyprctl", "monitors", "-j"], env=env))
    ours = [m for m in monitors if m["name"].startswith("XDESK-")]
    if not ours:
        return
    ids = {m["id"] for m in ours}
    for c in json.loads(subprocess.check_output(["hyprctl", "clients", "-j"], env=env)):
        if c.get("monitor") in ids:
            a = c["address"]
            for lua in (f'hl.dsp.window.fullscreen_state({{ internal = 0, client = 0, window = "address:{a}" }})',
                        f'hl.dsp.window.move({{ window = "address:{a}", workspace = "special:xdesk", silent = true }})'):
                subprocess.run(["hyprctl", "dispatch", lua], env=env, capture_output=True)
    for m in ours:
        subprocess.run(["hyprctl", "output", "remove", m["name"]], env=env, capture_output=True)
    print(f"took back {len(ours)} display(s) xdesk left: their windows wait out of sight on special:xdesk for the next run")


def tell_xdesk(cmd):
    """One line into xdesk's FIFO, if xdesk is there to read it."""
    fifo = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), "xdesk.cmd")
    try:
        fd = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
    except OSError:
        return False
    try:
        os.write(fd, (cmd + "\n").encode())
    finally:
        os.close(fd)
    return True


def toggle_stabilizer():
    """Alt+Shift+S: the glasses' stabilizer the other way, then xdesk told which way it went."""
    def flip(c):
        on = not c.get(xreal.GET_STABILIZER).get(2, 0)
        c.set(SET_STABILIZER, xreal.int_body(1 if on else 0))
        return on
    on = glasses(flip)
    tell_xdesk("stab-on" if on else "stab-off")
    print(f"stabilizer {'on' if on else 'off'}")


def unit(glasses):
    """What the desk's per-glasses files get after their name: nothing for the One, whose files had these
    names before there was another model; "-1s" for the 1S."""
    return "" if glasses is xreal.ONE else "-" + glasses.slug


def before_path(glasses):
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return os.path.join(base, "xreal-desk", f"before{unit(glasses)}.json")


def keep_before(glasses, before):
    """[before] on disk until it has been put back."""
    path = before_path(glasses)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".tmp", "w") as f:
        json.dump(before, f)
    os.replace(path + ".tmp", path)


def calibration(glasses_model):
    """The factory calibration: read from the glasses, kept as calibration{unit}.json for when they
    don't answer. None without either."""
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    path = os.path.join(base, "xreal-desk", f"calibration{unit(glasses_model)}.json")
    try:
        cal = glasses(xreal.calibration)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + ".tmp", "w") as f:
            json.dump(cal, f)
        os.replace(path + ".tmp", path)
        return cal
    except (OSError, ValueError) as e:
        print(f"no calibration from the glasses ({e}); trying {path}")
        try:
            with open(path) as f:
                return json.load(f)
        except (OSError, ValueError):
            return None


def display_rotation(cal):
    """The displays' rotation in the IMU's frame (xreal.display_rotation), None if not in [cal]."""
    if not cal:
        return None
    try:
        return xreal.display_rotation(cal)
    except (KeyError, TypeError, ValueError) as e:
        print(f"calibration without the displays' pose ({e})")
        return None


def display_tan(cal):
    """Half the displays' width over their focal length in the factory calibration: the half-angle
    tangent of a picture that fills them. None if not in [cal]."""
    try:
        d = cal["display"]
        fx = (d["k_left_display"][0] + d["k_right_display"][0]) / 2
        return d["resolution"][0] / 2 / fx
    except (KeyError, TypeError, IndexError, ZeroDivisionError):
        return None


def lens_grid(cal, glasses_model):
    """The optics' bend for xdesk's lens pass (lens.c says the format), from the calibration's
    display_distortion grids: for each node, where in the ideal picture that panel pixel must show,
    minus the pixel; averaged over the eyes, which see one picture. Written as lens{unit}.txt next to
    the calibration; its path, or None if [cal] has no grid xdesk reads."""
    try:
        d = cal["display_distortion"]
        eyes = [d["left_display"], d["right_display"]]
        cols, rows = eyes[0]["num_col"], eyes[0]["num_row"]
        if any(e["type"] != 1 or e["num_col"] != cols or e["num_row"] != rows or len(e["data"]) != cols * rows * 4 for e in eyes):
            return None
        width, height = cal["display"]["resolution"]
        nodes = [eyes[0]["data"][i * 4:i * 4 + 2] for i in range(cols * rows)]
        step = nodes[1][0] - nodes[0][0]
        if any(nodes[r * cols + c] != [c * step, r * step] for r in range(rows) for c in range(cols)) or not step:
            return None  # not the even grid from the top left that lens.c expects
        lines = [f"{cols} {rows} {int(step)} {int(width)} {int(height)}"]
        for i, (u, v) in enumerate(nodes):
            dx = sum(e["data"][i * 4 + 2] for e in eyes) / len(eyes) - u
            dy = sum(e["data"][i * 4 + 3] for e in eyes) / len(eyes) - v
            lines.append(f"{dx:.4f} {dy:.4f}")
    except (KeyError, TypeError, ValueError, IndexError):
        return None
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    path = os.path.join(base, "xreal-desk", f"lens{unit(glasses_model)}.txt")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".tmp", "w") as f:
        f.write("# xdesk's lens grid (desk.py, from the factory calibration's display_distortion): cols rows step width height,\n")
        f.write("# then each node's ideal - panel position (px, both eyes' mean), row-major from the top left\n")
        f.write("\n".join(lines) + "\n")
    os.replace(path + ".tmp", path)
    return path


def gyro_temperatures(cal):
    """The factory's gyro offset at each temperature (gyro_bias_temp_data), for xdesk's --gyro-temp:
    "temp:x,y,z/...", coolest first. None if not in [cal]."""
    try:
        table = sorted((float(e["temp"]), [float(v) for v in e["bias"]]) for e in cal["IMU"]["device_1"]["gyro_bias_temp_data"])
        if len(table) < 2 or any(len(b) != 3 for _, b in table):
            return None
        return "/".join(f"{t:.2f}:{b[0]:.7f},{b[1]:.7f},{b[2]:.7f}" for t, b in table)
    except (KeyError, TypeError, ValueError):
        return None


def eye_position(cal):
    """Where the eyes are in the IMU's axes (x right, y down, z forward; m): the middle of the two
    displays' poses in the calibration. xvio tracks the IMU; xdesk draws from here."""
    try:
        d = cal["display"]
        if d.get("target_type") != "IMU":
            return None
        return [(a + b) / 2 for a, b in zip(d["target_p_left_display"], d["target_p_right_display"])]
    except (KeyError, TypeError):
        return None


def start_vio(glasses_model):
    """record.py | xvio, sending the head's pose to xdesk; their output in <state>/xvio.log."""
    xvio = os.path.join(VIO, "build", "xvio")
    if not os.path.exists(xvio):
        raise SystemExit(f"--6dof needs xvio: build it with {os.path.join(VIO, 'build.sh')}")
    if not os.path.exists(os.path.join(VIO, "build", "config", "estimator_config.yaml")):
        subprocess.run([sys.executable, os.path.join(VIO, "make_config.py")], check=True)
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    log = open(os.path.join(base, "xreal-desk", "xvio.log"), "w")
    rec = subprocess.Popen([sys.executable, os.path.join(VIO, "record.py"), "0", "-"], stdout=subprocess.PIPE, stderr=log)
    track = subprocess.Popen([xvio, "--udp", f"127.0.0.1:{VIO_PORT}", "-"], stdin=rec.stdout, stdout=log, stderr=log)
    rec.stdout.close()  # xvio's now: when it goes, record.py's next write fails and it stops
    print(f"6dof: camera and IMU into xvio (log {log.name}); lift the glasses to start it")
    stopping = threading.Event()
    threading.Thread(target=watch_vio, args=(track, log.name, stopping), daemon=True).start()
    return rec, track, log, stopping


def watch_vio(track, log_path, stopping):
    """The desk only shows "waiting for xvio" in the glasses: say here why 6DoF ended."""
    track.wait()
    if stopping.is_set():
        return
    with open(log_path, errors="replace") as f:
        lines = [l.rstrip() for l in f if l.strip() and not l.startswith(("Traceback", "  "))]
    print("6dof stopped; the desk goes on in 3DoF. The log's last lines:\n  " + "\n  ".join(lines[-3:]), flush=True)


def stop_vio(procs):
    """record.py stops the camera on Ctrl+C; xvio ends at the end of its input."""
    rec, track, log, stopping = procs
    stopping.set()
    if rec.poll() is None:
        rec.send_signal(signal.SIGINT)
    for p in (rec, track):
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
    log.close()


def running_after(proc, seconds):
    """True if [proc] still runs [seconds] from now."""
    try:
        proc.wait(timeout=seconds)
        return False
    except subprocess.TimeoutExpired:
        return True


def glasses(fn):
    c = xreal.Control()
    try:
        return fn(c)
    finally:
        c.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hz", type=int, default=120, choices=(60, 90, 120))
    ap.add_argument("--mirror", default="HDMI-A-1", help="the output to mirror, or none")
    ap.add_argument("--stabilizer", action="store_true", help="the glasses' stabilizer on; xdesk draws from its eased pose")
    ap.add_argument("--tau", type=int, default=125, help="the ease's time constant to start from (when close), ms")
    ap.add_argument("--catch", type=int, default=5, help="how far behind (degrees) the ease goes twice as fast; 0 for never")
    ap.add_argument("--6dof", dest="six_dof", action="store_true", help="the head's position too, from the XREAL Eye (tools/linux/vio)")
    ap.add_argument("--lsr", action="store_true", help="the glasses hold the picture still themselves (host render, 60 Hz)")
    ap.add_argument("--no-netlog", action="store_true", help="with --lsr: leave the glasses' own log off")
    ap.add_argument("--toggle-stabilizer", action="store_true", help=argparse.SUPPRESS)
    args = ap.parse_args()
    if args.toggle_stabilizer:
        return toggle_stabilizer()
    if args.lsr and args.stabilizer:
        raise SystemExit("--lsr and --stabilizer don't go together: in host render the glasses' own tracking stops")
    if args.lsr:
        args.hz = 60  # host render takes 60 or 72 Hz only (pilot's "nebula" refresh map)
    env = hypr_env()
    build = os.path.join(HERE, "build", "xdesk")
    sources = [os.path.join(HERE, n) for n in os.listdir(HERE) if n.endswith((".c", ".h", ".sh"))]
    if not os.path.exists(build) or os.path.getmtime(build) < max(map(os.path.getmtime, sources)):
        subprocess.run([os.path.join(HERE, "build.sh")], check=True)

    monitor = glasses_monitor(env)
    if not monitor:
        raise SystemExit("no XREAL glasses among Hyprland's monitors")
    model = xreal.model()
    flat = model.flat
    flat_w, flat_h = model.pixels[flat]
    shape_name = next(k for k, v in model.shapes.items() if v == flat)
    safe = flat_mode(model, SAFE_HZ)
    print(f"glasses: {model.name}")
    try:
        with open(before_path(model)) as f:
            before = json.load(f)
        before_mode = before["mode"]
        print(f"an earlier run didn't put the glasses back: putting back what it found ({before_path(model)})")
        if before.get("lsr"):
            hostrender.stop()
    except (OSError, ValueError, KeyError):
        before_mode = mode_of(monitor)
        before = glasses(lambda c: {
            "aspect": c.get(xreal.GET_ASPECT).get(2, 0),
            "spatial": c.get(xreal.GET_SPATIAL_MODE).get(2, 0),
            "stabilizer": c.get(xreal.GET_STABILIZER).get(2, 0),
            "mode": before_mode,
        })
        keep_before(model, before)
    print(f"before: shape slot {before['aspect']}, mode {before['spatial']}, stabilizer {before['stabilizer']}, Hyprland {before_mode}")
    binder = vio = link = netlog = None
    want = flat_mode(model, args.hz)
    now_aspect = glasses(lambda c: c.get(xreal.GET_ASPECT).get(2, 0))
    if now_aspect == flat and mode_of(monitor) != safe:
        set_mode(env, monitor, safe)
        time.sleep(1)
    try:
        if now_aspect != flat:
            glasses(lambda c: xreal.set_shape(c, flat))
            monitor = wait_for_mode(env, safe)
            set_mode(env, monitor, safe)
            time.sleep(SETTLE_S)
        if args.lsr and not before.get("lsr"):
            before["lsr"] = True  # host render to leave, even if this run dies
            keep_before(model, before)
        # The flat shape's own size and distance, put back at exit: xdesk sets the desk's.
        if "size" not in before:
            before["size"], before["distance"] = glasses(lambda c: (c.get(xreal.GET_SCREEN_SIZE).get(2, 0.0), c.get(xreal.GET_DISTANCE).get(2, 0.0)))
            keep_before(model, before)
        glasses(lambda c: (
            c.set(xreal.SET_SPATIAL_MODE, xreal.int_body(FOLLOW)),
            c.set(SET_STABILIZER, xreal.int_body(1 if args.stabilizer else 0)),
        ))
        diagonal, distance = glasses(lambda c: (c.get(xreal.GET_DIAGONAL).get(2, 0.0), c.get(xreal.GET_DISTANCE).get(2, 0.0)))
        if want != safe:
            set_mode(env, monitor, want)
        tan_x = diagonal * 0.0254 / 2 / distance * flat_w / math.hypot(flat_w, flat_h)
        if not args.lsr:
            print(f"glasses: {shape_name} at {args.hz} Hz, {diagonal:.1f}\" at {distance:.1f} m, {math.degrees(2 * math.atan(tan_x)):.1f} degrees wide, Follow, stabilizer {'on' if args.stabilizer else 'off'} (xdesk sets the desk's size)")
        time.sleep(1)  # Hyprland settles the new mode before the window asks for it
        # The keys xdesk writes out as it starts. In host render the glasses' stabilizer does
        # nothing: its key is left alone.
        try:
            os.remove(binds_path(env))
        except OSError:
            pass
        binder = Binder(env, skip=(STABILIZER,) if args.lsr else ())
        own = ["--unit", unit(model)] if unit(model) else []
        cal = calibration(model)
        if args.lsr:
            tan_x = display_tan(cal) or tan_x
            own += ["--host-render", "1"]
            print(f"glasses: {shape_name} at {args.hz} Hz, host render: the picture spans the displays, {math.degrees(2 * math.atan(tan_x)):.1f} degrees wide")
        rotation = display_rotation(cal)
        if rotation:
            own += ["--display-q", ",".join(f"{v:.7f}" for v in rotation)]
            print("displays' pose from the factory calibration")
        lens = lens_grid(cal, model)
        if lens:
            own += ["--lens", lens]
        temperatures = gyro_temperatures(cal)
        if temperatures:
            own += ["--gyro-temp", temperatures]
        if args.six_dof:
            own += ["--vio", str(VIO_PORT)]
            eye = eye_position(cal)
            if eye:
                own += ["--eye", ",".join(f"{v:.4f}" for v in eye)]
        desk = subprocess.Popen([build, "--tan-x", f"{tan_x:.5f}", "--picture", f"{flat_w}x{flat_h}", *own, "--mirror", args.mirror,
                                 "--stab", "1" if args.stabilizer else "0", "--tau", str(args.tau), "--catch", str(args.catch)], env=env)
        try:
            if args.lsr and running_after(desk, LSR_AFTER_S):
                path = None if args.no_netlog else os.path.join(os.path.dirname(before_path(model)), time.strftime("glasses-log-%Y%m%d-%H%M%S.txt"))
                link, netlog = hostrender.start(path)
                print("host render on: scene mode 1, glasses mode LSR" + (f"; the glasses' own log: {path}" if path else ""))
            # The camera once the desk is drawing, not with the display's mode change: 1 s after
            # the switch to 120 Hz the glasses didn't answer its Start for 3 s (2026-11-30).
            if args.six_dof and running_after(desk, VIO_AFTER_S):
                vio = start_vio(model)
            desk.wait()
        except BaseException:
            try:
                desk.wait(timeout=1)  # its own Ctrl+C
            except subprocess.TimeoutExpired:
                desk.kill()
            raise
    finally:
        if vio:
            stop_vio(vio)
        if before.get("lsr"):
            hostrender.stop(link, netlog, netlog=bool(netlog))
        if binder:
            binder.stop()
        try:
            take_back_displays(env)
        except (OSError, ValueError, subprocess.CalledProcessError) as e:
            print(f"couldn't look for displays xdesk left: {e}")
        now = xreal.model()
        if now.slug != model.slug:
            # Glasses swapped while the desk ran: these aren't the ones [before] is for.
            print(f"the glasses are now an {now.name}: the {model.name}'s settings stay in {before_path(model)} for its next run")
        else:
            print("putting the glasses back")
            monitor = glasses_monitor(env)
            if monitor and mode_of(monitor) != safe and any(a.startswith(safe + ".") for a in monitor.get("availableModes", [])):
                set_mode(env, monitor, safe)
                time.sleep(1)
            if before.get("size"):
                def put_back_size(c):
                    # Only what the desk changed: no setter sent for nothing. Distance first: the 1S keeps
                    # the inches when the distance changes, so its size factor moves with it (the One
                    # keeps the factor); the size is checked after.
                    if before.get("distance") and abs(c.get(xreal.GET_DISTANCE).get(2, 0.0) - before["distance"]) > 0.05:
                        c.set(xreal.SET_DISTANCE, xreal.float_body(before["distance"]))
                    if abs(c.get(xreal.GET_SCREEN_SIZE).get(2, 0.0) - before["size"]) > 0.005:
                        c.set(SET_SCREEN_SIZE, xreal.float_body(before["size"]))
                glasses(put_back_size)
            # The stabilizer before the mode: on the 1S changing the stabilizer drops Anchor to Follow
            # (measured 2026-11-29), so the mode is set last.
            glasses(lambda c: (
                c.set(SET_STABILIZER, xreal.int_body(before["stabilizer"])),
                c.set(xreal.SET_SPATIAL_MODE, xreal.int_body(before["spatial"])),
            ))
            if before["aspect"] != flat:
                glasses(lambda c: xreal.set_shape(c, before["aspect"]))
                time.sleep(SETTLE_S)
            # The shape may have changed under us (the glasses' buttons): then the shape's own mode.
            width = model.pixels.get(before["aspect"], (flat_w, flat_h))[0]
            try:
                monitor = wait_for_mode(env, before_mode, timeout=8)
            except SystemExit:
                monitor = glasses_monitor(env)
                offered = [a.split("@")[0] + "@" + str(round(float(a.split("@")[1].rstrip("Hz")))) for a in monitor.get("availableModes", [])]
                before_mode = next((m for m in offered if m.startswith(f"{width}x")), offered[0])
            set_mode(env, monitor, before_mode)
            os.remove(before_path(model))
            print(f"back: shape slot {before['aspect']}, mode {before['spatial']}, stabilizer {before['stabilizer']}, Hyprland {before_mode}")


if __name__ == "__main__":
    main()
