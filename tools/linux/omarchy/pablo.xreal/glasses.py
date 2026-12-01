#!/usr/bin/env python3
"""The Omarchy XREAL panel's backend: one short control connection per call, one JSON line out.

    glasses.py status [--full]         # the glasses' state and the Hyprland output showing them
    glasses.py set brightness 5        # brightness 0-9, dimmer 0-2, mode 0-3, size <factor>,
                                       # distance <m>, stabilizer 0/1
    glasses.py recenter
    glasses.py shape 21:9              # switch shape, wait for the re-plugged display, set its mode
    glasses.py display                 # set the Hyprland mode the current shape needs

Every call prints {"ok": bool, "error": str, "glasses": {...} | null, "display": {...}} and exits 0,
so the panel always has something to show. The protocol is tools/linux/xreal.py; this file adds the
Hyprland side, which the panel needs and the CLI doesn't.

Why the display step exists: a shape switch makes the glasses re-plug their display. The kernel then
offers only the new shape's modes, but Hyprland may not notice the re-plug and keeps the old mode (and
an old availableModes list). So after a switch this waits for the kernel's connector to list the new
resolution, gives Hyprland a moment to list it too, and sets the mode explicitly at the output's old
position and scale. It returns no sooner than 2.5 s after the switch, which the glasses want before the
next setter.

At 1920x1080@120 the glasses refuse a mode or shape change (status 5001); at @90 they take it. So both
drop a 120 Hz output to 90 first, wait a second, change, and a mode change puts 120 back afterwards.
The 1S (1920x1200 in its own shape) is treated the same.

Which glasses they are (xreal.model(), by USB product id) picks the shapes and their modes: the One and
the 1S number them differently.
"""
import glob
import json
import os
import re
import socket
import subprocess
import sys
import time

sys.dont_write_bytecode = True  # no __pycache__ next to xreal.py
sys.path.insert(0, os.path.normpath(os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "..")))
import xreal  # noqa: E402

# The mode each shape gets in Hyprland, by model and firmware slot: resolution, preferred refresh, fallbacks.
MODEL = xreal.model()
SHAPE_MODES = {
    "one": {1: ("1920x1080", (90, 60, 120)), 3: ("2560x1080", (60,)), 2: ("3840x1080", (60,))},
    "1s": {4: ("1920x1200", (90, 60, 120)), 3: ("2560x1080", (60, 90)), 2: ("3840x1080", (60,)),
           5: ("3840x1080", (60,)), 7: ("1920x2160", (60,))},
}[MODEL.slug]
DESCRIPTION = MODEL.name
FLAT = "%dx%d" % MODEL.pixels[MODEL.flat]
SWITCH_TIMEOUT = 15.0  # s for the re-plugged display to show its new modes
HYPR_GRACE = 2.0  # s to wait for Hyprland's list once the kernel has the mode
SHAPE_SETTLE = 2.5  # s after SET_ASPECT before the next setter


def hypr_env():
    env = dict(os.environ)
    if not env.get("HYPRLAND_INSTANCE_SIGNATURE"):
        base = f"/run/user/{os.getuid()}/hypr"
        try:
            dirs = sorted(os.listdir(base), key=lambda d: os.path.getmtime(os.path.join(base, d)), reverse=True)
            if dirs:
                env["HYPRLAND_INSTANCE_SIGNATURE"] = dirs[0]
        except OSError:
            pass
    return env


ENV = hypr_env()


def hyprctl(*args):
    try:
        r = subprocess.run(["hyprctl", *args], capture_output=True, text=True, timeout=4, env=ENV)
        return r.stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""


def glasses_monitor():
    """The Hyprland output whose description names the glasses, or None."""
    try:
        monitors = json.loads(hyprctl("monitors", "all", "-j") or "[]")
    except ValueError:
        return None
    for m in monitors:
        if DESCRIPTION in str(m.get("description", "")):
            return m
    return None


def kernel_connector(name):
    """(status, modes) of the DRM connector behind a Hyprland output, e.g. ("connected", ["3840x1080"])."""
    for path in glob.glob(f"/sys/class/drm/card*-{name}"):
        try:
            with open(os.path.join(path, "status")) as f:
                status = f.read().strip()
            with open(os.path.join(path, "modes")) as f:
                modes = f.read().split()
            return status, modes
        except OSError:
            continue
    return "", []


def hypr_resolutions(m):
    return {mode.split("@")[0] for mode in m.get("availableModes", [])}


def wanted_mode(m, slot):
    """'WxH@R' for the shape in slot, picking the first preferred refresh Hyprland lists."""
    if slot not in SHAPE_MODES:
        return ""
    res, rates = SHAPE_MODES[slot]
    listed = set()
    for mode in m.get("availableModes", []) if m else []:
        r, _, hz = mode.partition("@")
        if r == res:
            try:
                listed.add(round(float(hz.rstrip("Hz"))))
            except ValueError:
                pass
    for hz in rates:
        if hz in listed:
            return f"{res}@{hz}"
    return f"{res}@{rates[0]}"


def display_info(slot, m=None):
    m = m or glasses_monitor()
    if not m:
        return {"present": False}
    status, kmodes = kernel_connector(m["name"])
    want = wanted_mode(m, slot)
    current = f"{m['width']}x{m['height']}"
    return {
        "present": True,
        "name": m["name"],
        "mode": f"{current}@{m.get('refreshRate', 0):.0f}",
        "x": m.get("x", 0),
        "y": m.get("y", 0),
        "scale": m.get("scale", 1),
        "disabled": bool(m.get("disabled", False)),
        "kernel": status,
        "kernelModes": sorted(set(kmodes)),
        "wanted": want,
        "matches": bool(want) and current == want.split("@")[0],
    }


def apply_mode(name, mode, x, y, scale):
    if not re.fullmatch(r"[A-Za-z0-9-]+", name) or not re.fullmatch(r"\d+x\d+@\d+", mode):
        raise ValueError(f"refusing to set {name!r} to {mode!r}")
    lua = f'hl.monitor({{ output = "{name}", mode = "{mode}", position = "{int(x)}x{int(y)}", scale = {float(scale):g} }})'
    hyprctl("eval", lua)


def wait_for(predicate, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        m = glasses_monitor()
        if m and predicate(m):
            return m
        time.sleep(0.2)
    return None


def ease_refresh():
    """At 1920x1080@120 the glasses refuse SET_SPATIAL_MODE and SET_ASPECT with status 5001; at @90 they take
    them (measured 2026-11-29). So this drops a 120 Hz output to 90 and waits a second. Returns what to put
    back, or None when nothing was changed."""
    m = glasses_monitor()
    if not m or f"{m.get('width')}x{m.get('height')}" != FLAT or m.get("refreshRate", 0) < 100:
        return None
    hz = round(m["refreshRate"])
    place = (m["name"], m.get("x", 0), m.get("y", 0), m.get("scale", 1))
    apply_mode(place[0], f"{FLAT}@90", *place[1:])
    wait_for(lambda mon: abs(mon.get("refreshRate", 0) - 90) < 2, 3)
    time.sleep(1.0)
    return place + (hz,)


def restore_refresh(eased):
    if eased:
        name, x, y, scale, hz = eased
        apply_mode(name, f"{FLAT}@{hz}", x, y, scale)
        wait_for(lambda mon: abs(mon.get("refreshRate", 0) - hz) < 2, 3)


def settle_display(slot, place):
    """Waits for the glasses' output to offer the shape's resolution, then sets it. Returns a note."""
    res, _ = SHAPE_MODES[slot]
    start = time.monotonic()
    kernel_since = None
    m = None
    path = ""
    while time.monotonic() - start < SWITCH_TIMEOUT:
        m = glasses_monitor()
        if m:
            status, kmodes = kernel_connector(m["name"])
            if status == "connected" and res in kmodes:
                kernel_since = kernel_since or time.monotonic()
                if res in hypr_resolutions(m):
                    path = "hyprland lists it"
                    break
                if time.monotonic() - kernel_since >= HYPR_GRACE:
                    path = "kernel lists it, Hyprland's list is stale"
                    break
            else:
                kernel_since = None
        time.sleep(0.25)
    if not path:
        return False, f"the display did not offer {res} within {SWITCH_TIMEOUT:.0f} s"
    name = m["name"]
    x, y, scale = place if place else (m.get("x", 0), m.get("y", 0), m.get("scale", 1))
    mode = wanted_mode(m, slot)
    for attempt in range(2):
        apply_mode(name, mode, x, y, scale)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            m = glasses_monitor()
            if m and f"{m['width']}x{m['height']}" == res:
                waited = time.monotonic() - start
                return True, f"{name} set to {mode} after {waited:.1f} s ({path})"
            time.sleep(0.25)
    return False, f"Hyprland did not take {mode} on {name}"


def read(c, full):
    return xreal.state_dict(c, full=full, glasses=MODEL)


def result(ok=True, error="", glasses=None, note=""):
    slot = glasses["shapeSlot"] if glasses else 0
    return {"ok": ok, "error": error, "note": note, "glasses": glasses, "display": display_info(slot)}


def usb_link():
    """Whether 169.254.2.1 is reached over the glasses' own link-local network. Without the glasses the
    address routes out the default gateway and a connect just times out, so ask the kernel which source
    address it would use (a UDP connect sends nothing)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((xreal.HOST, xreal.CONTROL_PORT))
        return s.getsockname()[0].startswith("169.254.")
    except OSError:
        return False
    finally:
        s.close()


def connect():
    if not usb_link():
        raise ConnectionError("the glasses aren't plugged in (no USB link to 169.254.2.1)")
    try:
        return xreal.Control()
    except OSError as e:
        raise ConnectionError(f"the glasses are not reachable at {xreal.HOST}:{xreal.CONTROL_PORT} ({e.strerror or e})")


def set_mode(c, value):
    value = int(value)
    if value not in xreal.MODES.values():
        raise ValueError(f"mode is 0-3, not {value}")
    eased = ease_refresh()
    try:
        c.set(xreal.SET_SPATIAL_MODE, xreal.int_body(value))
    finally:
        restore_refresh(eased)


SETTERS = {
    "brightness": lambda c, v: xreal.set_brightness(c, int(v)),
    "dimmer": lambda c, v: xreal.set_dimmer(c, int(v)),
    "mode": set_mode,
    "size": lambda c, v: xreal.set_size(c, float(v)),
    "distance": lambda c, v: xreal.set_distance(c, float(v)),
    "stabilizer": lambda c, v: xreal.set_stabilizer(c, v),
}


def run(argv):
    cmd = argv[0] if argv else "status"
    args = argv[1:]
    if cmd == "status":
        c = connect()
        try:
            return result(glasses=read(c, "--full" in args))
        finally:
            c.close()
    if cmd == "set":
        if len(args) != 2 or args[0] not in SETTERS:
            raise ValueError(f"set takes one of {', '.join(SETTERS)} and a value")
        c = connect()
        try:
            SETTERS[args[0]](c, args[1])
            return result(glasses=read(c, False))
        finally:
            c.close()
    if cmd == "recenter":
        c = connect()
        try:
            c.set(xreal.RECENTER, xreal.EMPTY_SET)
            return result(glasses=read(c, False), note="recentered")
        finally:
            c.close()
    if cmd == "shape":
        if not args or args[0] not in MODEL.shapes:
            raise ValueError(f"the {MODEL.name}'s shape is one of {', '.join(MODEL.shapes)}")
        slot = MODEL.shapes[args[0]]
        before = glasses_monitor()
        place = (before.get("x", 0), before.get("y", 0), before.get("scale", 1)) if before else None
        c = connect()
        sent = None
        try:
            current = c.get(xreal.GET_ASPECT).get(2, 0)
            if current != slot:
                eased = ease_refresh()
                try:
                    xreal.set_shape(c, slot)
                    sent = time.monotonic()
                except OSError:
                    restore_refresh(eased)  # still the old shape: put its refresh back
                    raise
        finally:
            c.close()
        ok, note = settle_display(slot, place)
        # The glasses want a moment after a shape switch before the next setter (the Android app's
        # SHAPE_SETTLE_MS); returning only after it keeps the panel from sending one sooner.
        if sent is not None:
            time.sleep(max(0.0, SHAPE_SETTLE - (time.monotonic() - sent)))
        # The glasses answer again once their display is back; each shape has its own size, distance and
        # range. For a few seconds after a switch their diagonal and range come back scaled wrong (32:9 at
        # 4 m read 222" of 157-222 at 2.6 s, 319" of 226-319 later; measured 2026-11-29). The factor the
        # panel derives stays right, as both come from the same reading, and its next poll fixes the inches.
        c = connect()
        try:
            glasses = read(c, False)
        finally:
            c.close()
        return result(ok=ok, error="" if ok else note, glasses=glasses, note=note if ok else "")
    if cmd == "display":
        c = connect()
        try:
            glasses = read(c, False)
        finally:
            c.close()
        slot = glasses["shapeSlot"]
        info = display_info(slot)
        if not info.get("present") or slot not in SHAPE_MODES:
            return result(ok=False, error="no XREAL output in Hyprland", glasses=glasses)
        if info["matches"]:
            return result(glasses=glasses, note=f"{info['name']} already runs {info['mode']}")
        ok, note = settle_display(slot, (info["x"], info["y"], info["scale"]))
        return result(ok=ok, error="" if ok else note, glasses=glasses, note=note if ok else "")
    raise ValueError(f"unknown command {cmd}")


def main(argv):
    try:
        out = run(argv[1:])
    except (ValueError, KeyError) as e:
        out = {"ok": False, "error": str(e), "glasses": None, "display": display_info(0)}
    except (OSError, ConnectionError) as e:
        out = {"ok": False, "error": str(e), "glasses": None, "display": display_info(0)}
    print(json.dumps(out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
