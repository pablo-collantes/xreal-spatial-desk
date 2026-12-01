#!/usr/bin/env python3
"""The glasses' own late warp from Linux: the host draws, the X1 holds it still. Standard library only.

    tools/linux/lsr/lsr.py              # lsrcard's two test displays, one 2D picture at 60 Hz, until Ctrl+C
    tools/linux/lsr/lsr.py --3d         # the glasses' 3D input instead (3840x1080, a half per eye)
    tools/linux/lsr/lsr.py --no-netlog  # without the glasses' own log

This is how XREAL's SDK has the glasses show what a phone renders
(docs/research/notes-lsr-host-render.md). Every frame carries in its top row the pose it was drawn
for (lsrcard.c); in host render the X1 warps each frame to the head pose of its "remote" tracker,
which the host feeds (lsrcard streams its own IMU poses to it) and the glasses carry forward with
their IMU to each moment of the display. The connection that puts the glasses in host render and
their own log are tools/linux/hostrender.py's; the log goes to <state>/glasses-log-<time>.txt, and
the compositor's lines that matter are printed.

The glasses are put back at exit (scene mode 0, 3D off, their shape, mode and stabilizer, Hyprland's
mode). If a run dies first, <state>/lsr-before.json says what to undo, and the next run does it.
"""
import argparse
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "desk"))
sys.path.insert(0, os.path.dirname(HERE))
import desk  # noqa: E402
import hostrender  # noqa: E402
import xreal  # noqa: E402

SET_3D = 0x2822
STEREO_MODE = "3840x1080@60"
STATE = os.path.join(os.environ.get("XDG_STATE_HOME", os.path.expanduser("~/.local/state")), "xreal-desk")
BEFORE = os.path.join(STATE, "lsr-before.json")


def save_before(before):
    os.makedirs(STATE, exist_ok=True)
    with open(BEFORE, "w") as f:
        json.dump(before, f)


def undo(env, before, link=None, card=None, log=None):
    """Everything this changed, back: scene mode 0, lsrcard closed, 3D off, then the glasses' and Hyprland's own."""
    hostrender.stop(link, log, netlog=before.get("netlog"))
    if card and card.poll() is None:
        card.terminate()
        card.wait(timeout=3)
    if before.get("3d", True):
        try:
            desk.glasses(lambda c: c.set(SET_3D, xreal.int_body(0)))
            print("3D off")
        except (OSError, IOError) as e:
            print(f"3D off: {e}")
        time.sleep(desk.SETTLE_S)
    try:
        monitor = desk.wait_for_mode(env, before["mode"], timeout=15)
        desk.set_mode(env, monitor, before["mode"])
    except SystemExit as e:
        print(f"Hyprland: {e}")
    desk.glasses(lambda c: (
        c.set(desk.SET_STABILIZER, xreal.int_body(before["stabilizer"])),
        c.set(xreal.SET_SPATIAL_MODE, xreal.int_body(before["spatial"])),
    ))
    os.remove(BEFORE)
    print(f"back: mode {before['spatial']}, stabilizer {before['stabilizer']}, Hyprland {before['mode']}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-netlog", action="store_true", help="leave the glasses' own log off")
    ap.add_argument("--3d", dest="stereo", action="store_true", help="the glasses' 3D input (3840x1080, a half per eye) instead of one 2D picture")
    ap.add_argument("--predict", default="20", help="ms from drawing to the glasses showing it (lsrcard)")
    args = ap.parse_args()
    env = desk.hypr_env()
    build = os.path.join(HERE, "build", "lsrcard")
    if not os.path.exists(build) or os.path.getmtime(build) < os.path.getmtime(os.path.join(HERE, "lsrcard.c")):
        subprocess.run([os.path.join(HERE, "build.sh")], check=True)
    model = xreal.model()
    monitor = desk.glasses_monitor(env)
    if not monitor:
        raise SystemExit("no XREAL glasses among Hyprland's monitors")
    if os.path.exists(BEFORE):
        with open(BEFORE) as f:
            before = json.load(f)
        print(f"an earlier run didn't finish: undoing it first ({BEFORE})")
        undo(env, before)
        monitor = desk.glasses_monitor(env)
    before = desk.glasses(lambda c: {
        "aspect": c.get(xreal.GET_ASPECT).get(2, 0),
        "spatial": c.get(xreal.GET_SPATIAL_MODE).get(2, 0),
        "stabilizer": c.get(xreal.GET_STABILIZER).get(2, 0),
        "mode": desk.mode_of(monitor),
        "netlog": not args.no_netlog,
        "3d": args.stereo,
    })
    if before["aspect"] != model.flat:
        raise SystemExit(f"the glasses are in shape slot {before['aspect']}; put them in their own ({model.flat}) first (desk.py does)")
    print(f"glasses: {model.name}; before: mode {before['spatial']}, stabilizer {before['stabilizer']}, Hyprland {before['mode']}")
    save_before(before)
    link = log = card = None
    try:
        # As the Android desk's FRAMES test: Follow, stabilizer off (the warp itself reads neither).
        desk.glasses(lambda c: (
            c.set(desk.SET_STABILIZER, xreal.int_body(0)),
            c.set(xreal.SET_SPATIAL_MODE, xreal.int_body(desk.FOLLOW)),
        ))
        if not args.stereo:
            # Host render takes 60 or 72 Hz only (pilot's "nebula" refresh map).
            mode = desk.flat_mode(model, 60)
            desk.set_mode(env, monitor, mode)
            print(f"2D at {mode}")
        else:
            desk.glasses(lambda c: c.set(SET_3D, xreal.int_body(1)))
            print(f"3D on; waiting for the glasses' display to come back offering {STEREO_MODE}")
            try:
                monitor = desk.wait_for_mode(env, STEREO_MODE, timeout=20)
            except SystemExit:
                m = desk.glasses_monitor(env)
                raise SystemExit(f"the glasses never offered {STEREO_MODE}; they offer {', '.join(m.get('availableModes', [])) if m else 'nothing'}")
            desk.set_mode(env, monitor, STEREO_MODE)
        time.sleep(2)
        card = subprocess.Popen([build, "--predict", args.predict], env=env)
        path = None if args.no_netlog else os.path.join(STATE, time.strftime("glasses-log-%Y%m%d-%H%M%S.txt"))
        if path:
            print(f"the glasses' own log: {path}")
        # lsrcard's records are in the picture by the time it's in.
        link, log = hostrender.start(path)
        print("scene mode 1, glasses mode LSR sent. Turn your head: the two displays should stay in the room.\n"
              "  In lsrcard (it has the keyboard): G the glasses' tracking on/off, arrows turn the drawn pose\n"
              "  (the displays should not move, only the picture's edges), 0 back, Q ends it; or Ctrl+C here.")
        while card.poll() is None and link.open:
            time.sleep(0.2)
        if not link.open:
            print(f"the link to the glasses {link.why}")
    except KeyboardInterrupt:
        pass
    finally:
        undo(env, before, link, card, log)


if __name__ == "__main__":
    main()
