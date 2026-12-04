# XREAL Spatial Desk

Your Linux monitors and windows, placed around you in the room on XREAL One and 1S glasses and held still in
space as you turn your head. No XREAL SDK, no phone, no cloud.

**The first implementation of XREAL's host render outside XREAL's own SDK.** Until now only apps built on that
SDK could draw their own scene and have the glasses' X1 chip re-aim it to the head at the last moment. This
project drives the X1 directly from a Linux PC, with formats read from the glasses' firmware.

- **Host render (late warp):** every frame carries the head pose it was drawn from, and the desk streams head
  poses to the glasses 1000 times a second. Just before each 32-line strip of the display lights up, the X1
  turns it to the newest pose, so screens stay put with no rendering lag and no sway.
- **Head tracking:** the glasses' own IMU at 1000 Hz. The gyro's offset follows the factory temperature table,
  and the magnetometer holds yaw, its offset learned from ordinary head turns.
- **Displays:** mirror any monitor, or move any window onto a display of its own. Each sits at its own size,
  distance and angle, flat or curved, with its own resolution, scale and brightness. Virtual monitors get a
  desktop of their own.
- **Arranging:** the mouse crosses from one display to the next across the gap between them. Drag to place and
  resize, rebind every key, and save layouts that reopen their apps.
- **Picture:** windows are resampled with bicubic filters sized to each pixel's footprint, which keeps small
  text sharper than mipmaps. Bright screens are dimmed automatically, so white pages aren't harsh.

## Requirements

- XREAL One or 1S on firmware 2.1.0, plugged into a USB-C port with DisplayPort. Host render is tested on the
  1S; the One runs the same firmware.
- Linux with Hyprland 0.56 (tested on 0.56.2). The desk binds its keys through Hyprland's Lua API
  (`hyprctl eval`).
- SDL3, OpenGL ES, Wayland and Pango to build, and Python 3 (standard library only) to run. On Arch:
  ```sh
  sudo pacman -S --needed sdl3 wayland wayland-protocols pango mesa
  ```

## Quick start

1. **Check the glasses answer.** They show up as a USB network device at 169.254.2.1;
   Linux routes there by itself:
   ```sh
   tools/linux/xreal.py state
   ```
2. **Build:**
   ```sh
   tools/linux/desk/build.sh
   ```
3. **Run the desk:**
   ```sh
   tools/linux/desk/desk.py --lsr
   ```
   It sets up the glasses and Hyprland, starts xdesk, then hands the holding over to the
   glasses. **Alt+Shift+X** quits and puts everything back. If a run dies, the next one
   undoes it first. The first run puts one monitor in front of you: `--mirror DP-1` picks
   which (by its Hyprland name; the default is HDMI-A-1).
4. **Arrange it.** Press **Alt+Q**, look where you want something, and press **M** to add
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
| Right click | its menu: resolution (720p to 4K, or free), scale (a slider), brightness, curve |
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
| Alt+Shift+- / Alt+Shift+= | dims or brightens what the cursor is on, 20% to 100% |
| Alt+Shift+F | the next window filter: sharp (the default), sharp+ (a light unsharp mask), trilinear |
| Alt+Shift+G | an angle grid behind the displays, as a reference while placing them |
| Alt+Shift+X | quit |

**Settings (S)** sets where new things go (the cursor, or where you look), the resolution and scale
of new displays and virtual monitors (1920×1200 at 1.5× to start), how much bright screens are dimmed,
and whether closing a virtual monitor closes its apps or moves them to your monitor. They are kept in
`~/.config/xreal-desk/settings`.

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
- The record also names the plane the warp holds still. xdesk puts it 100 km ahead, as
  XREAL's SDK does, so the warp only turns the picture. A nearer plane makes the glasses
  shift each eye's half for that depth, and screens swayed as the head turned. The fix
  came from [XREAL Spaces](https://github.com/conner-replogle/xreal-spaces), a macOS port
  of this desk.

The formats came from reading firmware 2.1.0's compositor and XREAL's SDK, and were proven
with a two-display test picture (`tools/linux/lsr`) before going into the desk. The full
story, the record's format, every command and the ones never to send:
[docs/spatial-desk.md](docs/spatial-desk.md).

## Layout

```
tools/linux/desk/    xdesk (C: SDL3, GLES, Wayland capture) and desk.py, which runs it
tools/linux/         xreal.py (the glasses' control channel and IMU), hostrender.py (host
                     render on and off, the glasses' own log), eye*.py (the XREAL Eye)
tools/linux/lsr/     the two-display test that proved the late warp's formats
tools/linux/nraxr/   the glasses' gRPC schema, rebuilt from the firmware, and a read-only probe
tools/linux/vio/     xvio: 6DoF from the XREAL Eye with OpenVINS (experimental)
tools/linux/hands/   hand tracking from the Eye's camera, and a hand mouse drawn in the
                     glasses, on the iGPU or the Ryzen AI NPU (experimental)
tools/linux/omarchy/ an Omarchy bar widget: brightness, tint, shape, size, distance, recenter
docs/                spatial-desk.md (start here), research/ (protocol and firmware notes)
```

## License

[MIT](LICENSE). `tools/linux/vio` builds against [OpenVINS](https://github.com/rpng/open_vins)
(GPL-3.0), so a built `xvio` is GPL-3.0. Hand-tracking models are fetched separately, under
their own licenses.
