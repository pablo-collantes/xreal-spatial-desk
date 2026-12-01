# XREAL Spatial Desk

Put your monitors and windows **around you in the room** on XREAL One or 1S glasses,
from Linux. Each one floats where you put it, at its own size, distance and angle, and the
glasses' own **X1 chip holds them still** while you turn your head. No XREAL SDK, no
phone, no cloud.

> Unofficial and unaffiliated with XREAL. It talks to glasses you own over their USB
> connection, using formats read from their firmware 2.1.0. Some commands can reboot the
> glasses: read [What not to send](docs/spatial-desk.md#what-not-to-send-to-the-glasses)
> before you experiment.

```
 ┌───────────────────────────┐  DisplayPort: one frame, with the pose  ┌──────────────────────────┐
 │ Linux (Hyprland)          │  it was drawn from in its top two rows  │ XREAL 1S / One           │
 │ xdesk draws your monitors │ ──────────────────────────────────────▶ │ X1 chip: just before     │
 │ and windows into a frame  │  USB network: head poses, 1000 a second │ each strip lights up,    │
 │ from your head pose       │ ──────────────────────────────────────▶ │ re-aims it to where the  │
 └───────────────────────────┘ ◀────────────────────────────────────── │ head is (late warp)      │
                                 USB network: the glasses' IMU         └──────────────────────────┘
```

## Status

| Part | State |
|---|---|
| Several displays held in the room by the glasses (`desk.py --lsr`) | **Works** on the XREAL 1S, firmware 2.1.0. The One runs the same firmware, untested in this mode |
| Monitors mirrored; windows moved onto displays of their own, fullscreen there; arranged with the mouse | Works |
| Turn, tilt and roll each display; zoom the whole space | Works |
| Your own keys (a panel in the room), saved layouts, each window's resolution and scale | Works |
| Empty displays (closing an app leaves its display; the next app opened there fills it), virtual monitors with a desktop of their own, a settings panel | Works. Virtual monitors are the least tested |
| Only the displays are seen: the space behind them is black, which the glasses don't light | Works |
| Head tracking | 3DoF from the glasses' IMU. The magnetometer holds yaw (its offset learned from ordinary head turns), and the gyro's offset follows the factory's temperature table. **Works** on the 1S |
| The older path, xdesk warping by itself (90 or 120 Hz, no `--lsr`) | Works on the One and the 1S, with some judder. `--lsr` replaces it |
| 6DoF from the XREAL Eye (`tools/linux/vio`, OpenVINS) and hand tracking (`tools/linux/hands`) | Experimental |

## Quick start

1. **You need:**
   - XREAL One or 1S on firmware 2.1.0, plugged into a USB-C port with DisplayPort.
   - Linux with Hyprland 0.56 (tested on 0.56.2). The desk binds its keys through Hyprland's Lua
     API (`hyprctl eval`).
   - SDL3, OpenGL ES, Wayland and Pango to build, and Python 3 (standard library only) to run.
     On Arch:
     ```sh
     sudo pacman -S --needed sdl3 wayland wayland-protocols pango mesa
     ```
2. **Check the glasses answer.** They show up as a USB network device at 169.254.2.1;
   Linux routes there by itself:
   ```sh
   tools/linux/xreal.py state
   ```
3. **Build:**
   ```sh
   tools/linux/desk/build.sh
   ```
4. **Run the desk:**
   ```sh
   tools/linux/desk/desk.py --lsr
   ```
   It sets up the glasses and Hyprland, starts xdesk, then hands the holding over to the
   glasses. **Alt+Shift+X** quits and puts everything back. If a run dies, the next one
   undoes it first. The first run puts one monitor in front of you: `--mirror DP-1` picks
   which (by its Hyprland name; the default is HDMI-A-1).
5. **Arrange it.** Press **Alt+Q**, look where you want something, and press **M** to add
   a monitor or **W** to add the window you used last. Drag to move, drag a corner to
   resize. **Alt+Q** again to go back to using it.

Outside arrange mode the mouse works normally: the cursor moves across the monitors and
windows in the space, from one to the next across the gap between them.

## Keys

These are the defaults. **K** while arranging opens a panel where you look, and it stays there in
the room: click a key, then press the new one (a key, a mouse button or a turn of the wheel, with
any of Ctrl, Alt, Shift and Super). Each row resets on its own, or all at once. Your keys are kept
in `~/.config/xreal-desk/keys`.

While arranging (**Alt+Q**):

| Do | What it does |
|---|---|
| Drag an item, or a corner | moves it around you, or resizes it |
| Right click | its menu: resolution (720p to 4K, or free), scale (a slider), curve |
| Shift+wheel | brings it nearer or pushes it away |
| ← → / ↑ ↓ / Q E | turns, tilts or rolls it (5° a press, Shift for 1°); 0 squares it to you again |
| Wheel, middle click | zooms the whole space; back to 1x |
| Ctrl+drag / A | moves everything together / centers everything where you look |
| C / Del / M / W | curve or flatten / take out / add a monitor / add the window used last |
| Alt+A / Alt+M | add an empty display for an app / add a virtual monitor |
| L / K / S | saved layouts / keys / settings |

From any window, while the desk runs:

| Keys | What they do |
|---|---|
| Alt+Shift+R | recenter: face your usual front and press it. Two presses a minute or two apart also teach the tracker its drift |
| Alt+Shift+C | calibrate the gyro: glasses lying still on the desk for 4 s |
| Alt+Shift+W | the window you used last into the space, or back onto your monitors |
| Alt+W | close what the cursor is on: an app and its display, or a virtual monitor and its apps |
| Alt+Shift+G | an angle grid behind the displays, as a reference while placing them |
| Alt+Shift+X | quit |

**Settings (S)** sets where new things go (the cursor, or where you look), the resolution and scale
of new displays and virtual monitors (1920×1200 at 1.5× to start), and whether closing a virtual
monitor closes its apps or moves them to your monitor. They are kept in `~/.config/xreal-desk/settings`.

Positions, sizes, angles and the zoom are saved in `~/.local/state/xreal-desk/layout`. The
next run puts them back. **Layouts (L)** keep the space under a name to open again later: what's
already there moves into place, and the apps of windows that aren't open are started from their
desktop entries.

## How it works

The glasses' menu can anchor one thing: the whole picture, as one canvas. XREAL's SDK
does more on phones: the phone draws every window itself, and the glasses' X1 re-aims each
frame to the head at the last moment. This is **late warp** (LSR, "host render"). This
repo does the same from Linux, without the SDK:

- **xdesk** tracks the head from the glasses' IMU and draws every monitor and window into
  one frame. Into the frame's top two rows it writes the head pose it drew from, as a small
  pixel code.
- It **streams its head poses** to the glasses, 1000 a second, into their "remote" head
  tracker.
- In host render, just before the glasses light each 32-line strip, the X1 takes the
  newest pose, compares it to the frame's, and **shifts that strip by the difference**.
  Rendering delay and late frames no longer move the room.

The formats came from reading firmware 2.1.0's compositor and XREAL's SDK, and were proven
with a two-display test picture (`tools/linux/lsr`) before going into the desk. The full
story, the record's format and every command: [docs/spatial-desk.md](docs/spatial-desk.md).

## Layout

```
tools/linux/desk/    xdesk (C: SDL3, GLES, Wayland capture) and desk.py, which runs it
tools/linux/         xreal.py (the glasses' control channel and IMU), hostrender.py (host
                     render on and off, the glasses' own log), eye*.py (the XREAL Eye)
tools/linux/lsr/     the two-display test that proved the late warp's formats
tools/linux/nraxr/   the glasses' gRPC schema, rebuilt from the firmware, and a read-only probe
tools/linux/vio/     xvio: 6DoF from the XREAL Eye with OpenVINS (experimental)
tools/linux/hands/   hand tracking from the Eye's camera (experimental)
tools/linux/omarchy/ an Omarchy bar widget: brightness, tint, shape, size, distance, recenter
docs/                spatial-desk.md (start here), research/ (protocol and firmware notes)
```

## License

[MIT](LICENSE). `tools/linux/vio` builds against [OpenVINS](https://github.com/rpng/open_vins)
(GPL-3.0), so a built `xvio` is GPL-3.0. Hand-tracking models are fetched separately, under
their own licenses.
