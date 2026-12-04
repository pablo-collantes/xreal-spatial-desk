# The spatial desk: displays the glasses hold in the room (Linux, XREAL 1S)

Several monitors and windows are placed anywhere around you. The XREAL glasses' own X1 chip holds
them still as your head moves, without XREAL's SDK. This document covers what we built on
2026-11-30, how it works and how we found out how to do it. Tested on an XREAL 1S, firmware 2.1.0,
with the XREAL Eye, on Arch Linux with Hyprland.

The research notes behind it, with the firmware addresses and a confidence mark on every claim, are
in `docs/research/notes-lsr-host-render.md`. This is the readable version.

## Run it

```
tools/linux/desk/build.sh                 # once, and after changing the C sources
tools/linux/desk/desk.py --lsr            # the desk, held still by the glasses (60 Hz)
tools/linux/lsr/lsr.py                    # the bare test: two displays, no desk
```

`desk.py --lsr` sets up the glasses and Hyprland, starts xdesk and, 2 s later, puts the glasses in
host render. It puts everything back at exit (Alt+Shift+X). If a run dies, the next one undoes it
first. The glasses' own log goes to `~/.local/state/xreal-desk/glasses-log-<time>.txt`
(`--no-netlog` leaves it off).

Only the displays are seen: the space behind them is black, and the glasses light no black pixel.
Alt+Shift+G shows an angle grid behind them instead, as a reference while placing things.

### Placing displays (Alt+Q to arrange, Alt+Q or Esc to go back)

These are the defaults: **K** while arranging opens the keys panel, which changes any of them.

| Do | What it does |
|---|---|
| Drag an item, or a corner | moves it around you (up to 80 degrees up or down), or resizes it (the outline is thicker at the corners) |
| Right click | its menu: resolution, scale (a slider), curve, square to you, take out |
| Shift+wheel | brings it nearer or pushes it away |
| ← → / ↑ ↓ / Q E | turns it about its own up, tilts it about its own right, rolls it |
| Shift with those | 1 degree a press instead of 5; 0 squares it to you again |
| Wheel, middle click | zooms the whole space (everything closer and bigger, or farther and smaller); back to 1x |
| Ctrl+drag | moves everything together |
| A | centers everything where you look |
| C / Del / M / W | curve or flatten / take out / add a monitor / add the window used last |
| Alt+A / Alt+M | add an empty display for an app / add a virtual monitor |
| L / K / S | saved layouts / keys / settings |
| Double click, Esc | back to using it |

Turn and tilt stop at 75 degrees, because beyond that an item is seen nearly edge on. Every
position, size, turn, tilt, roll and the space zoom are saved in `~/.local/state/xreal-desk/layout`.
The next run puts them back.

- **Keys (K).** A panel opens where you look and stays there in the room (drag its background to
  move it). Click a key, then press the new one: a key, a mouse button or a turn of the wheel, with
  any of Ctrl, Alt, Shift and Super. A key another action had moves over, and that action is left
  with none. ↺ puts a row back; Reset all, clicked twice, puts every key back. The keys from any
  window need Alt, Ctrl or Super; desk.py binds them in Hyprland again as soon as they change. Your
  keys are kept in `~/.config/xreal-desk/keys` (only the changed ones).
- **Layouts (L).** Saves the space under a name: its monitors and windows, where each one is, their
  resolution and scale, and the zoom, relative to the front you face when you recenter. Opening one
  moves what's already there into place and sends windows not in it back to the monitors. Its
  windows come from the open ones (the same window, else the same app). An app with none open is
  started from its desktop entry, and its window goes into place when it appears (within 30 s).
  The panel lists each layout's windows with their resolution and scale. Kept in
  `~/.local/state/xreal-desk/layouts/`.
- **Empty displays (Alt+A, or close a window's app).** Closing the app in a window's display
  (Super+W) leaves the display there, empty: black, with a rounded white outline and "Empty" in the
  middle, at the same place, resolution and scale. Put the cursor on it and open an app (Super+B,
  Super+Enter, or anything from Super+Space): it opens there and fills it. Alt+A adds one.
- **Virtual monitors (Alt+M).** A display with a desktop of its own, at a resolution and scale you
  choose, so your real monitors stay as they are. Windows open and tile on it as on any monitor,
  with its bar.
- **Settings (S).** Where new things go (the cursor, or where you look), the resolution and scale of
  a window's new display and of a new virtual monitor (1920×1200 at 1.5× to start), and what closing
  a virtual monitor does with its apps. Kept in `~/.config/xreal-desk/settings`.
- **Resolution and scale (right click on a window).** Resolution: 720p, 1080p, 1920×1200, 1440p,
  2560×1600, 3440×1440, 4K, or free (drag its corners and sides). The window keeps its width in the
  room; its height follows the shape. Scale: a slider from 0.5× to 3× with a tick at each scale the
  resolution divides evenly (Hyprland needs a whole number of points each way); drag along it, or
  turn the wheel over it.

Outside arrange mode the mouse works normally. The real cursor moves across the monitors and
windows in the space, from one item to the next across the gap between them. A window in the space
fills its display to the edges: Hyprland holds it fullscreen there, so the bar doesn't show.

**Alt+W**, from any window, closes what the cursor is on, display and all. On a window's display it
closes the app and removes the display (Super+W would leave it empty). On a virtual monitor it closes
its apps and the monitor; the settings can make it move the apps to your monitor instead. An app
that asks to save first goes to your monitor rather than being lost. Del while arranging never
closes an app: the window, or a virtual monitor's windows, go back to your monitor.

## What we set out to do

The goal was to anchor **at least two displays** in the room using the glasses' spatial
anchoring, with the X1 chip doing the holding. The displays should not be confined to the glasses'
single canvas window. We could use the SDK or not. If not, we would decompile the SDK and firmware
to see how its streams and anchors are made, and talk to the glasses directly.

## What we found: "spatial anchoring" means three different things

1. **The glasses' own Spatial Anchor** (the menu's Anchor, with 6DoF from the XREAL Eye) holds
   **one** thing: the whole DisplayPort picture, as one canvas. It cannot hold two windows apart.
   This is the "canvas window" lock.
2. **The SDK's spatial anchors run on the phone, not in the glasses.** `libnr_spatial_anchor.so`
   is a map of the room (missions, landmarks, relocalisation) kept on the host. The SDK's app draws
   every window itself, from the host's own head tracker.
3. **What the X1 adds for content the host draws is the late warp ("LSR", host render).**
   1. The host draws a frame.
   2. In the frame's top rows it writes the head pose it drew that frame for.
   3. The X1 re-aims the frame to where the head is at the moment the picture lights up. It does
      this every 32 display lines.

   The host's latency and prediction errors drop out, so text holds still. There can be any number
   of windows, anywhere: they are whatever the host draws.

So the way to get several anchored displays is **(3)**. The host draws all the displays into one
frame from its head pose, and the X1 holds that frame in the room. We do this from Linux, without
the SDK.

## How the glasses do host render

Read from the firmware's compositor (`libnr_flinger.so`) and its control daemon (`pilot`), then
confirmed on the 1S.

### Every frame says whether it is held

The compositor decodes a record in the top two rows of every frame that arrives over DisplayPort.

- **The record decodes:** that frame is shown in host render (scene mode 1), warped.
- **It doesn't decode:** the frame is shown at once as an ordinary picture (scene mode 0).

There is no grace period. Host render needs a 60 or 72 Hz input; the 1S's 90 and 120 Hz are not
in its table. A single 2D picture for both eyes works.

### The record (`FrameEmbeddedInfo`)

The record is a small protobuf, written as black and white pixels:

- **Pixel code:** 9 pixels per byte, 8 data pixels with bit 0 leftmost, then a parity pixel that
  is white when the byte has an even number of ones.
- **Framing:** `[len lo] [len hi] [lo + hi + 0x3F]`, then the payload, then `[sum]`.
- **Header:** magic `0x5AF48B7B`, the length (big endian), then `0xB2DCF8E6`.
- **Body fields:**
  - 3, the warp mode: 2 is the full late warp.
  - 4 and 5, the GUID: they choose the head tracker the warp turns to (see below).
  - 7, the pose time: used only for the glasses' latency statistics.
  - 8, the eye. It holds:
    - the pose the frame was drawn from: rotation as x y z w, OpenGL axes (x right, y up, looking
      down −z);
    - the field of view as signed tangents, with **left < 0 < right** and **bottom < 0 < top**;
    - a plane point and normal: the plane the warp holds still. xdesk sends it 100 km ahead, as
      XREAL's SDK does, so the warp only turns the picture (it sent 1.6 m until 2026-12-04; see
      "Still open").
  - 9, a frame counter.

The glasses skip the record's two rows themselves.

### The head pose the X1 warps to comes from the host

Entering scene mode 1 switches the glasses from their own tracker to a **remote** one
(`nr_perception_head_tracking_remote`, tracker type 100). Their own trackers stop, the Eye's 6DoF
included. This tracker is on in the One and 1S firmware. An earlier note said it was Aura only;
that was wrong and is corrected in `tools/linux/nraxr/FINDINGS.md`.

- **The record's GUID picks the tracker.** Field 5's low 32 bits are the "definition": 1 means 3DoF
  with times in ns.
  - A GUID of (0, 0) means no tracker: the remote one answers "no turn", and the picture stays on
    the head.
  - This is why our earlier Android test, which sent (0, 0), could not have been the glasses
    warping.
- **The host streams head poses to that tracker** as device messages `0x2AF8` on the control port
  (TCP 52999). Each message is:
  - a 32-byte little-endian header: category `0x10` at 0, description length at 16, message length
    at 28;
  - the description `nr_perception_head_tracking_remote`;
  - then `PerceptionMsg {1: GUID, 3: definition, 4: DevicePose {1: {1: position, 2: rotation},
    2: time}}`, with the time on the glasses' own IMU clock.

  The glasses carry the newest pose forward with their own 1 kHz IMU to each 32-line block, then
  warp.
- **With no poses**, every block is warped by a half turn. The glasses count `pose_error` and ask
  for poses at most every 2 s.

### The commands around it (control port 52999)

- **Heartbeat** `0x2710` every 50 ms on one connection that stays open, as XREAL's software does.
  The answers also give the glasses' clock.
- **Scene mode** `0x2829 {1: 1}`. This updates pilot's own copy: it stops the menu and refuses
  recenters. To re-enter after a drop, send 0 then 1.
- **Glasses mode LSR:** render message 205 `{3: 2}` inside a device message `0x2AF8` of category 32.
  No reply comes. The 1S is already in LSR; we send it because XREAL's software does.
- **Net log** `0x2828 {1: 1}`: the glasses' modules connect back to `169.254.2.10:51989` and write
  their log. The compositor prints a status line every 1000 frames, for example:
  `space:1 scene:1 plane:0 percep:100 dp_in:0 fps:60_60 duty:0.27 src/read_…:1920x1198 …`
  - **scene 1 with percep 100:** host render is on.
  - **scene 0 with percep 2:** the ordinary picture.
  - **duty 0:** the display is off (the glasses are not worn).

## How we built it

### 1. Read the firmware and the SDK (offline)

Ghidra 12.2 was run on:

- the One/1S firmware 2.1.0: `pilot` and `libnr_flinger.so`, extracted to
  `external/xreal-one-fw/extract/`;
- XREAL's SDK 3.1 libraries.

From these we traced the per-frame decode, the warp math, scene mode, the remote tracker and the
pose message. Nothing was sent to the glasses until the formats were known.

The warp, per frame and eye:

```
Δ = inv(T_frame) · T_head(t_block)
H = P_frame · Δ · Π(plane) · inv(P_display)
```

This is display pixel to source pixel, for each 32-line block.

### 2. Prove it with two test displays: `tools/linux/lsr/`

`lsrcard.c` draws two displays, A and B, 1.6 m ahead and 22 degrees apart. It:

- tracks the head from the glasses' IMU;
- streams every IMU sample's pose to the remote tracker (definition 1, on the IMU's clock);
- writes the record into every frame.

We checked the record byte for byte against the Android encoder and decoded it back. `lsr.py` puts
the glasses in Follow mode with the stabilizer off, at 1920x1200@60. It turns on the net log, then
scene mode 1 and LSR, and puts everything back at exit.

Result, 19:14: **A and B stayed put in the room** as the head turned ("That's exactly it").

- Turning the drawn pose by 5 degrees moved only the picture's edges, not the displays.
- Turning the remote tracking off locked the picture to the head again.
- The glasses' log showed `scene_mode changed from: 0 to 1` and "Switch perception type from 2 to
  100". It held for 76 s, with `pose_error` only in the first moment.
- Side find: in host render the glasses start their grey 504x378 tracking camera.

### 3. Put xdesk in host render: `xdesk --host-render 1`

xdesk already drew a head-tracked space of Hyprland monitors and windows. The glasses showed each
frame head-locked, and xdesk turned the world against the head. Three changes put it in host
render:

- **`desk/hostrender.c`** has the same formats as lsrcard, checked byte for byte:
  - a thread holds a control connection and sends every IMU sample's pose (1000 a second) to the
    remote tracker;
  - after each frame is drawn, `hr_draw_record` writes the record over the top two rows from a
    small texture.
- **The poses are xdesk's own head:**
  - the displays' axes come from the factory calibration, levelled by gravity and recentered by R;
  - every frame's record carries the rotation it was drawn from, so the prediction now only moves
    the picture's edges;
  - the GUID is named only while poses are going out (one in the last 100 ms) and the head is
    tracked. Otherwise the record says "no turn" and the frame is shown as drawn.
- **The picture spans the displays' real angle:** the half-angle tangent is 960 / fx of the
  calibration's display intrinsics. On this 1S that is 0.3855, 42.2 degrees wide. In host render
  the glasses put each pixel at the angle the record says, so their own picture size and distance
  setting is not used.

### 4. Start it from the desk: `desk.py --lsr` and `tools/linux/hostrender.py`

`desk.py --lsr`:

1. Sets 60 Hz, Follow mode and stabilizer off (its Alt+Shift+S key is not bound in this mode).
2. Uses vsync pacing.
3. Starts xdesk with `--host-render 1` and the calibrated angle.
4. After 2 s, once xdesk's frames carry their records, calls `hostrender.start()`: the
   heartbeat link, the net log, the glasses' own size and distance printed, scene mode 1, then LSR.
5. At exit, sends scene mode 0 first, then puts back the glasses and Hyprland. An `lsr` flag in
   `before-1s.json` makes the next run undo a run that died.

`hostrender.py` also watches the compositor's status line. If the glasses are worn and the status
is not scene 1 with tracker 100, it prints a plain warning within about 17 s:

```
*** The glasses are NOT holding the picture … Quit (Alt+Shift+X) and start again.
```

When host render comes back, it prints "holding the picture again".

Result, 20:37 (the user's words): "a lot steadier than what it was before", "the text is pretty
stable with no swimming of the displays". xdesk ran at 60.0 fps with no late frames and 1000
poses/s, none failed. The glasses held scene 1 with tracker 100 for 10 minutes.

### 5. Turn, tilt and roll each display; zoom the space (`desk/app.c`)

Asked for next: per-display roll, pitch and yaw, and a way to push everything farther away ("it
does feel a bit close").

- **Every item has a direction** (yaw, pitch), a distance and a width. From facing you, it can then
  be **turned** about its own up, **tilted** about its own right and **rolled** about its facing,
  all about its own centre.
  - The surface math is in one place: `Surface` (`surface_of`, `surface_point`, `surface_hit`).
    Drawing, pointing, dragging and resizing all use it.
  - A curved item is a cylinder about its own up. Pointing at a turned curved item takes the
    nearest hit that lands on the item.
- **Checked offline before it went to the glasses:**
  - unrotated items hit exactly as before (3.6e-7);
  - turned flat items round-trip exactly;
  - curved ones round-trip up to 45 degrees of turn and tilt.
- **The layout gains three numbers per item** (turn, tilt, roll; older layouts load as 0 0 0) and a
  `zoom` line.
- **The wheel zooms the space, not the view.** In host render the glasses place each pixel at its
  true angle, so a view zoom or field-of-view change would only move the picture's edges, or make
  it swim. Instead the wheel scales the space about straight ahead:
  - every item's direction and angular size is multiplied by the same factor, by moving it nearer
    or farther (and resizing it only where the distance hits its limit);
  - the range is 0.4x to 4x, in steps of 1.1x;
  - middle click or Z puts it back to 1x.
- **Ctrl+Q stays xdesk's quit:** Q rolls only without Ctrl.

Result (the user's words): "working quite well now. The stability is quite good now and adjusting
monitors and applications is finally quite easy to do."

### 6. Only the displays: a black background (`desk/app.c`, `desk/xdesk.c`)

Asked for next: the windows as the only thing seen, without the grid sphere behind them, so they
float in the room.

- **Black is see-through on these glasses:** the 1S's displays light no black pixel, and the frame
  is warped onto black. A black background leaves only the items, with no edge where the frame ends.
- **The grid is off by default.** The sky shader draws pure black unless the grid is on; the FIFO's
  `grid` (Alt+Shift+G through desk.py) turns it on and off, with a toast.
- **Checked offscreen:** the sky shader lights 0 of 4096 pixels with the grid off, all of them with it
  on. The record's two rows stay as they were; the glasses hide them (`hide_metadata_lines`).

Result (the user's words): "it works, the windows float now."

### 7. Your own keys, saved layouts, resolutions (`desk/keys.c`, `desk/app.c`, `desk/apps.c`)

Asked for next:
- Alt+Q instead of Alt+L, one-handed.
- A keys panel that hangs in the room and takes any combination, wheel combos included, with a
  reset for each key and for all.
- A cleaner right-click menu with a scale slider, and real control of a window's resolution.
- Layouts saved by name, as Android saves them.
- Moving everything at once and centering it, so a layout is saved around the right front.

How:
- **One table of actions** (`keys.c`): an id, whether it works from any window, a default. A
  binding is modifiers plus a key, a mouse button, or one direction of the wheel, so the wheel's two
  directions are two actions (nearer, farther) and either can go on a key instead. Keys are read
  without their modifiers (Shift+[ is still [), so Shift can be part of any combination.
- **The keys from any window still go through Hyprland, now from xdesk's table.** xdesk writes them
  to `$XDG_RUNTIME_DIR/xdesk.binds` at start and on every change; desk.py watches that file and
  binds them again. In xdesk's own window they work too, for when Hyprland already uses the key.
  Arrange's key is taken over if something else has it (its line is put back at exit), as Alt+L
  was; Alt+Shift+E, its stand-in, is gone.
- **Panels are drawn into a texture of their own** and shown as a flat item where you looked, a panel
  pixel to a glasses pixel, so the cursor's ray finds their buttons as it finds items.
- **Scales are kept to the ones Hyprland takes:** a whole number of points each way, in 1/120ths
  (Wayland's fractional scale). Preset resolutions can't keep the old rule of multiples of 30
  pixels (1280 and 2560 aren't), so the slider shows the scales each resolution allows.
- **Opening a layout moves, it doesn't rebuild:** windows already on displays keep them, so no output
  is closed and made again. Apps are started with `gio launch` on their desktop entry, through
  Hyprland, never with a command line read from a running process (those can hold secrets).
- **Checked offscreen** (`XDESK_TEST=1`, which now also leaves displays and apps alone, since a
  running desk owns them):
  - Keys: rebinding by key and by Alt+wheel, a key moving over from another action, refusals (Esc;
    R alone from any window), Alt+F5 reaching the binds file, reset and reset all.
  - Menu: 1080p, then 1.5× by the slider and 1.6× by the wheel over it.
  - Layouts: save "Work", move everything 15° right and 5° up, center where the head looks, open
    "Work": every item back where it was. A layout with a closed app starts it from
    `Alacritty.desktop`; delete asks first.
  - desk.py's rebinding, against a stand-in `hyprctl`.

Result in the glasses (the user's words): "it works."

### 8. Windows fill their displays, slimmer corners, the magnetometer holds yaw, the gyro's offset follows temperature (`desk/displays.c`, `desk/app.c`, `desk/mag.c`, `desk/xdesk.c`)

Asked for next:
- Layouts that keep each window's resolution and scale.
- Windows fullscreen on their displays, with no bar along the top.
- Corners that are the outline, padded, instead of big squares.
- The magnetometer fix for the yaw drift.
- Then the factory's temperature table for the gyro's offset.

How:
- **Layouts already kept resolution and scale;** now it's proven and shown. Each saved window line
  has its pixels and scale (scale now to 4 digits). The layouts panel lists each layout's windows
  as "class 1920×1080 at 1.5×".
- **Fullscreen for Hyprland only.** displays.c moves the window onto its display, then sets
  `fullscreen_state` to internal 2, client 0: the window fills the output, and the app isn't told,
  so a browser keeps its tabs. Omarchy's bar (quickshell, top layer) fades out over a window held
  fullscreen (`underFullscreen` in its `Bar.qml`). If the window leaves fullscreen, xdesk puts it
  back after 1.5 s, three times at most. The cursor's bar strip at a display's top is then 0.
- **Corners:** the outline (0.2°) thickens to 0.42° in an L along each corner, outside the picture,
  2.2° long each way (the grab distance). Under the cursor or dragged: 0.55° and brighter. A free
  shape's sides get a padded middle the same way.
- **The magnetometer** (report 0x04 on 52998: 400 Hz, µT at body offset 0x34):
  - **Not calibrated at the factory:** `mag_bias` is 0. The glasses' own parts add a field that turns
    with the head, about as strong as the Earth's.
  - **Its axes are the gyro's turned.** The factory's `gyro_q_mag` is (−0.5, −0.5, 0.5, 0.5).
  - **The offset is learned from ordinary head turns, with no figure eight.** In each pose the gyro
    gives R, and the room's field F is the same in every pose. So a reading is b + (R P)ᵀ F, which
    is linear in b and F for each of the 24 square mountings P. Least squares over the last minute
    (25 readings a second), every 2 s.
  - **When a fit is accepted:**
    - The poses turned at least ±25° one way and ±9° another.
    - The field's misfit is under 4 µT.
    - The heading spreads under 2.5° over the poses.
    - A mounting is taken once it fits clearly better than every other.
  - **Then it holds a heading.** The heading over 5 s is taken when the world is set (the start, a
    recenter). The world is turned toward it, at most 0.15°/s, by a PI loop that also learns the
    gyro's offset about up.
  - **Readings are left out** when they're more than 10% off in strength, 5° off in dip, or 20° off
    in heading (a phone, a speaker), and the fit doesn't learn from them. Ten seconds of that and
    the heading is taken again.
  - **While it holds,** a recenter's turn is the viewer's, so it isn't learned from as drift.
  - **Kept** in `~/.local/state/xreal-desk/magnetometer-1s`, so the next run holds from its first
    5 s. It's checked again as the head turns, and dropped after 30 s of not fitting.
- **The gyro's offset follows temperature** (`--gyro-temp`, from the factory's
  `gyro_bias_temp_data`):
  - The table gives the offset at each degree from 24 to 43 °C. On the 1S it moves about 0.05°/s
    from 30 to 40 °C, the size of the drift seen while the glasses warm up.
  - The table's own values aren't the stream's offset (kevindurb measured the One's X 0.27°/s
    apart). So only its change is used: the offset xdesk measured (on the desk, held still, set
    down, or learned at a recenter) at the temperature then, moved by the table's change to the
    temperature now.
  - The temperature is the IMU record's float at 0x40 (as xr-tools reads it), smoothed over 5 s. The
    table is interpolated, and its end values are used outside it.
  - `gyro-bias-1s` now keeps the temperature its offset was measured at. An older file without one
    takes the first reading's.
  - Whatever is left, the magnetometer's loop takes up.
- **Checked:**
  - Offscreen:
    - A window saved at 1920×1080 and 1.5×, changed to 720p and 1.25×, then "Work" opened: back to
      1920×1080 and 1.5×.
    - The corners drawn, hovered and dragged.
  - In a simulation (`mag.c` alone, a made-up head turning ±35° and nodding ±12°, the gyro drifting
    0.05°/s, an offset of (−24, 12, 30) µT, 0.5 µT of noise):
    - The mounting found matches `gyro_q_mag` read as a JPL quaternion.
    - The offset was learned to within 0.25 µT.
    - The room held within 1.5° for 8 minutes, against 22° without it.
    - A phone set by the glasses for 6 s was left out.
    - A second run holds from the saved file at once.
  - Against the 1S's own table, with no glasses: the interpolation matches its steps. A stored
    offset at 30 °C, then a minute at 40 °C, gives the offset plus the table's change from 30 to
    40, to the sixth decimal. Measured again at 40, it's the measurement.
- **In the glasses** (the 1S, from the `magnetometer-1s` it saved):
  - The mounting it found is `gyro_q_mag` read as a JPL quaternion, as in the simulation.
  - Its own offset: (25.4, −22.3, −23.5) µT. The room's field: 48.5 µT, 58° below the horizon.
- **What to watch:**
  - The stats line goes from `mag learning: turned …%, tilted …%` to `mag holds yaw`, and a toast
    says "Magnetometer: holding the room's yaw".
  - The same line shows `imu … C, offset moved … deg/s for it`. A temperature stuck at one value
    (25.0 is the magnetometer record's placeholder) would mean the IMU record doesn't carry it; the
    offset then stays put.

Result in the glasses (the user's words): "it works."

### 9. Empty displays, virtual monitors, settings, Alt+W; the bar kept down; Alt+Q takes the keyboard (`desk/app.c`, `desk/displays.c`, `desk/hypr.c`, `desk/keys.c`)

Asked for next:
- **Two bugs:**
  - A window's display still showed the bar until Shift+F11.
  - Alt+Q left the keyboard in the window until the mouse moved.
- **Placeholders:** closing an app leaves its display, empty, for the next app to fill where it is.
- **New keys:** Alt+A adds one of those, Alt+M a virtual monitor, S opens a settings page.
- **Defaults in the settings:** where new things go, and a default resolution and scale (1.5×).
- **Then:** Alt+W closes the app and its display together, and the same for a virtual monitor and
  its apps, with a setting to move those apps to a monitor instead.

How:
- **The bar.** Hyprland 0.56 hides the top layers (bar, dock) under a fullscreen window only when
  the window's fullscreen mode changes: it marks each layer on that monitor "not above fullscreen"
  and fades it out. A layer mapped later is put above again (`CLayerSurface::onMap`). The bar on a
  new output often comes up just after the window went fullscreen there. So does a bar the shell
  makes again.
  - Seen live: XDESK-5's bar was `above_fullscreen = true` over its fullscreen window.
  - **The fix:** displays.c asks Hyprland every second (`hyprctl repl`, Lua: `hl.get_layers()`,
    `hl.get_windows()`) which XDESK display has a top layer above its fullscreen window.
  - Each one's window is set maximized and then fullscreen again, in one eval, so the layers go
    back under. A fullscreen request to the same mode changes nothing, which is why the
    maximized step is needed.
- **Alt+Q.** Entering arrange mode now focuses xdesk's own window as well as moving the cursor
  there. Hyprland moves the keyboard on a warp only once the mouse moves.
- **Empty displays.**
  - **The same display, kept.** When a display's window closes (or is moved off it for 3 s), the
    item stays, marked empty. Its XDESK-n output stays too, with its resolution, scale and place.
  - **What it shows.** xdesk draws it black with a rounded white line (a shader on its surface),
    "Empty", a hint, and the cursor, since nothing of the output is shown.
  - **A launcher over it.** When a layer that isn't always there opens on its output (Omarchy's
    menu from Super+Space), the output's picture is shown instead. `hyprctl layers` is read every
    250 ms; bars, docks, wallpapers and notifications don't count.
  - **Opening an app there.** While the cursor is on it, its monitor is focused (a warp alone
    doesn't), so Hyprland opens new windows there. The first new window seen on its workspace
    becomes its window and is made fullscreen.
  - **Layouts.** An empty display is saved as an `empty` line. A window from a layout that isn't
    found within 15 s becomes an empty display where it was, and keeps its class, so its app is
    looked for again next run.
- **Virtual monitors.** A `virtual` item: a headless output like a window's, but without the
  no-gaps workspace rule and never filled. Its windows tile, with its bar. When it's taken out, or
  the desk quits, its windows are moved to the first monitor before the output goes.
- **Alt+W** is a global key (`close`, through the FIFO). displays.c asks each window on the output
  to close, waits up to 1.5 s, moves any still open (one asking to save) to the first monitor, then
  removes the output.
- **Settings (S)** is a panel like the keys and layouts.
  - It covers: placement (cursor or gaze), a window's display and a virtual monitor (resolution
    chips, scale − and + through the scales that resolution divides evenly), and closing a virtual
    monitor (close its apps or move them).
  - New displays from W, Alt+Shift+W and Alt+A use the window shape. Alt+M uses the virtual one.
  - Item names no longer draw over an open panel.
- **Checked offscreen** (XDESK_TEST, a layout with a monitor, an empty display, a virtual monitor
  and a window that doesn't exist):
  - Both new items draw as intended.
  - Alt+A and Alt+M add at the cursor.
  - The settings panel's clicks are saved (`place gaze`, `window 2560 1440 1.667`,
    `close-virtual move`), and the next Alt+A goes where the head looks, at 2560×1440.
  - Alt+W removes an empty display and a virtual monitor.
  - The keys panel shows the four new rows, and a layout saves `empty` and `virtual` lines.
  - After 15 s the missing window became an empty display, its `window` line kept.
- **Not checked yet (needs the desk in the glasses):**
  - the bar staying down;
  - Alt+Q's focus;
  - an app opened on an empty display filling it;
  - the launcher showing on one;
  - virtual monitors in Hyprland;
  - Alt+W closing apps.
- **First run in the glasses:**
  - The bar stays down, Alt+Q takes the keyboard, an emptied display fills, and Alt+W closes.
  - Alt+A and Alt+M failed ("Hyprland wouldn't make that display", gone after about a second).
    Cause: `hypr.c` read at most 8 outputs. Three monitors and five displays made eight, so the
    new display was never seen and its open timed out. A window's display (W) would have failed
    the same way.
  - Fix: up to 32 outputs and 128 windows. Checked against a fake Hyprland socket listing ten outputs.

### 10. Each display's own brightness; bright screens dimmed (`desk/app.c`, `desk/keys.c`)

White is hard on the eyes in the glasses; dark pictures aren't.

- **Each item has a brightness**, 20% to 100% in steps of 10. It multiplies the item's pixel values.
  - **Alt+Shift+-** and **Alt+Shift+=** (`brightness-`, `brightness+`): from any window, for what the
    cursor is on. The toast says the brightness and, if the dimming below is also at work, what it
    comes to.
  - **Right click → Brightness ›:** a page of 100% to 20%. It stays open to try the next.
  - Kept as the last number of the item's layout line. Older layouts load at 100%.
- **Bright screens dimmed** (settings: not dimmed, gentle, medium, strong; medium by default;
  `dim-bright` in the settings file).
  - Each picture's mean light is measured as it comes in: about 16 000 of its pixels, made linear
    (value^2.2), weighted as the eye weights red, green and blue.
  - A display may give off at most as much light, on average, as a white one shown at 80%, 65% or
    50%. A darker picture is left alone; a brighter one is scaled down to that. So a dark-mode
    editor is untouched, a white page is shown at 65% (medium), and a half-white one at 89%.
  - The dimming follows a brighter picture with a 20 ms time constant (most of the way in 3 frames
    at 90 Hz), and a darker one with 0.6 s, so scrolling doesn't flicker. An item's first picture is
    dimmed from its first frame.
  - The item's own brightness goes on top, so each step of it is seen.
- **Checked offscreen** (XDESK_TEST, `app.c` included in a test that feeds the item made-up pictures):
  - Mean light: white 1, black 0, half white 0.5; red and blue told apart in both byte orders.
  - A white picture is 166 (65% of 255) from its first frame. Grey 40 after white rises from 26 to
    39 over 150 frames. White after grey is back to 166 within 15 frames.
  - Alt+Shift+- three times: 70%, white drawn at 116 (70% × 65%). It stops at 20%.
  - The menu's 90% row: 149, page still open. Dimming off: 228, rising to 230.
  - The layout line ends in `0.90` and reads back as 0.90; the settings file says `dim-bright off`.
- **Not checked yet:** in the glasses; whether medium is the right default.

### 11. Sharper windows: XRealDesk's filter (`desk/app.c`)

In the current layout, windows are drawn at 1.1 to 3.1 window pixels per glasses pixel. That is where
trilinear, as xdesk had it (mipmaps, one sample a pixel), blurs most.

- **Alt+Shift+F** (`filter`): from any window, the next way of sampling every window and monitor. A
  toast names it. Kept in the settings file (`window-filter`).
  - **trilinear:** as before.
  - **sharp** (the default): XRealDesk's filter (MIT; `external/XRealDesk`, `RendererShaders.swift`).
    Each pixel picks by its footprint: the window pixels it covers.
    - Under 1.2: Catmull-Rom bicubic, eased to bilinear from 0.9.
    - Up to 3.2: a Catmull-Rom shrink 0.75 × the footprint wide, clamped to the pixels it covers, so
      there are no halos.
    - Past 3.2: the mipmaps, as before.
  - **sharp+:** sharp, then an unsharp mask one glasses pixel wide, at XRealDesk's default 35%,
    clamped to its four neighbours. It is meant to make up for the X1's second resample.
  - A program of its own (`WINDOW_FRAGMENT`). Text, panels and the cursor keep the old one.
- **One change from XRealDesk:** its shrink always reads 6 × 6 pixels, so its width stops growing at
  a footprint of 2.
  - From 2 to 3.2 it aliased: strokes broke, and small text came out 4 to 5 dB further from the
    reference than trilinear.
  - Here it reads 10 × 10 past 2, so the width keeps to 0.75 × the footprint up to 3.2.
- **Mipmaps only where they're used.** They were made for every new picture of every window.
  - Now they're made only for a picture drawn small enough to use them: past 0.75 window pixels a
    glasses pixel with trilinear, past 2.8 with sharp (which uses them from 3.2).
  - The footprint is estimated from 9 points on the item.
  - A picture drawn through its mipmaps last frame gets them as it comes in. One that has just
    become that small gets them as it's drawn. Made mid-frame, they cost about 0.4 ms more each.
- **Measured offscreen** (XDESK_TEST, `app.c` included in a test, Radeon 8060S):
  - The pictures: a made-up screenshot of 13 to 16 px text (a dark terminal and a white document),
    and a zone plate. Each was drawn square on at an exact footprint, at three sub-pixel offsets.
  - The reference: the same picture shrunk onto the same pixels with Lanczos.
  - Sharpness: mean gradient over the reference's (1 = as sharp).

  | Footprint | trilinear: PSNR, sharpness | sharp | sharp+ | XRealDesk's 6 × 6 |
  |---|---|---|---|---|
  | 1.0 | 26.9 dB, 0.70 | 30.5 dB, 0.81 | 30.2 dB, 0.84 | (same as sharp) |
  | 1.5 | 23.7 dB, 0.60 | 27.7 dB, 0.96 | 25.4 dB, 1.01 | (same) |
  | 2.0 | 24.3 dB, 0.64 | 26.8 dB, 1.03 | 23.9 dB, 1.14 | (same) |
  | 2.5 | 26.4 dB, 0.75 | 26.6 dB, 1.03 | 23.7 dB, 1.18 | 22.5 dB, 1.16 |
  | 3.0 | 26.1 dB, 0.63 | 27.8 dB, 1.02 | 24.6 dB, 1.18 | 21.0 dB, 1.22 |

  - **After the X1's resample** (modelled as a bilinear shift by part of a pixel), against Lanczos
    straight onto the final pixels:
    - sharp is 1.0 to 2.6 dB closer than trilinear at every footprint.
    - sharp+ is 0.4 dB closer than sharp at 1.0, the same at 1.5, and 0.4 to 0.5 dB further from 2
      on. It is also the sharpest: 0.63 to 0.78 of the reference's gradient, against 0.60 to 0.72
      for sharp and 0.45 to 0.56 for trilinear.
  - **Zone plate:**
    - sharp keeps 84% to 97% of the contrast at half to 0.7 of the glasses' Nyquist. Trilinear
      keeps 58% to 72%.
    - sharp lets more through past Nyquist: 19 to 36 levels RMS of aliasing, against trilinear's 11
      to 21 (XRealDesk's 6 × 6: 31 to 48). That's the price of its sharpness, and may show as
      shimmer on fine patterns.
  - **Mipmaps made only when used draw exactly what mipmaps for every picture drew**, every byte:
    - from 0.6 to 5 window pixels a glasses pixel, with both filters;
    - and a picture drawn big, then small, with no new picture in between.
  - **The footprint estimate** matched the shader's own within 0.05: flat, off to the side, turned
    40° and 70°, tilted, rolled, curved.
  - **GPU time** to draw four windows filling a 1920 × 1200 frame:
    - trilinear: 0.07 to 0.10 ms.
    - sharp: 0.10 ms at a footprint of 1.1, 0.23 at 1.5, 0.35 at 2, 0.73 at 2.5, 0.80 at 3.
    - sharp+: 0.02 to 0.05 ms more than sharp.
    - XRealDesk's 6 × 6: 0.36 at 2.5, 0.46 at 3.
  - **Mipmaps** cost 0.06 ms (a 0.7 Mpx picture) to 0.1 ms (5 Mpx) per new picture. sharp skips
    them below 2.8, so four windows with new frames every frame save 0.1 to 0.3 ms a frame.
- **Not checked yet:** in the glasses; whether sharp+ beats sharp through the X1; text shimmer while
  the head moves (the test held each offset still).

## Starts that didn't hold

Three `desk.py --lsr` starts in a row (21:09, 21:10, 21:11) never entered host render. Scene mode 1
was accepted, but the compositor stayed at `scene:0 percep:2` and never set the GUID. The frames
were shown as an ordinary picture, so nothing was held: "not stable at all". The next start
(21:14), with the same build, held at once.

- **Not the new code:** the record path is unchanged, and the same build works.
- **Not the restart the glasses do before every run, nor colour, HDR or display mode:** all the
  same in good and bad runs.
- **The one difference:** the part of each frame the glasses read (`src`).
  - Failed runs: 1560x952 or 1760x1100.
  - Good runs: 1920x1198.
  - The failed runs also had the glasses' own picture at 2 m and 4 m with a smaller `fov` factor.
- **Suspect (unconfirmed):** a small picture setting of their own makes the glasses read a
  scaled-down frame, where the record can't decode.

The warning above now says so within about 17 s. Each start prints the glasses' own size and
distance, so the next failure can be compared. **What to do when it happens:** quit with
Alt+Shift+X and start again.

## Still open

- **The displays drifted slowly to the right.** Gravity fixes pitch and roll but not yaw, so the
  gyro's offset error about up slid the room. The magnetometer now holds yaw, and the gyro's offset
  follows the factory's temperature table (section 8); both work in the glasses. Not measured yet:
  how far the room moves over an hour, whether the magnetometer's offset changes with the display's
  brightness, and whether the IMU record's temperature is the one the table was made with.
- **Fixed 2026-12-04: things held still swayed as the head turned (seen 2026-12-01).** The Mac port of the desk
  (`conner-replogle/xreal-spaces`, read into `external/xreal-spaces/`) hit the same sway and fixed
  it in the record, not with a lens pass: the warp's plane went from 1.6 m to 100 km ahead, as XREAL's
  SDK sends it (its commit 2ad022f, "fixed it a lot" in the glasses). Its reading: with a plane
  1.6 m ahead the glasses also shift each eye's half for that depth, and a picture drawn once from
  between the eyes doesn't match the shift, so screens folded toward the wearer as the head moved. At
  100 km the warp only turns the picture. xdesk does the same from 2026-12-04; Alt+Shift+D
  (`plane`) switches back to 1.6 m to compare. The rest of the port's method xdesk already had: the
  picture's angle from the factory focal length, and the head axes from the displays' factory
  rotation. **Confirmed in the glasses (1S, 2026-12-04): "There's no sway at all."** The record is
  checked byte for byte against the port's golden fixture at both distances.
  - The lens pass (`desk/lens.c`) is still there and off from the start (`--lens-on 1`, Alt+Shift+L;
    Alt+Shift+, and Alt+Shift+. change its strength a quarter at a time). An offscreen test put every
    line where the factory grid says, within 0.1 px, but it was never checked in the glasses. The Mac
    port has no lens pass of its own.
- **Slight distortion when shaking the head fast.** It is not missing poses: `pose_error` comes
  only in the first moment. More likely each 32-line block is warped to its own moment, as designed,
  and the IMU's extrapolation strains in a fast shake.
- **Screen-door look on windows.** In host render each window is resampled twice:
  1. xdesk draws it into the frame (trilinear, mipmapped; 1.1x to 3.1x window pixels per glasses
     pixel in the current layout);
  2. the X1 warps the frame again, at a sub-pixel offset that changes with every small movement.

  The tablet's own mode shows its pixels as sent. One run without `--lsr` would show which step
  causes it. Step 1 is now sharper by default, with Alt+Shift+F to compare (section 11).
- **`fps:60_90` after the glasses come off and back on:** host render comes back by itself, but the
  panel then runs at 90 Hz from a 60 Hz input. It has looked fine so far.
- **`--lsr` with `--6dof` (the Eye's position, through xvio) is untested.** xdesk draws the eyes'
  position, and the warp turns only.
- **The Android app's record (not in this repository) sends all four FOV tangents positive.** That makes
  the frame's projection infinite: a bug to fix before the Android desk can use host render.

## What not to send to the glasses

Learned the hard way, or read from the firmware as dangerous.

- **On the control port (52999):**
  - No unknown command IDs: `0x2711` hangs control.
  - Never `0x2826` to the 1S.
  - RGB camera Create, then `0x2780` resolution 10, restarted the 1S.
- **On gRPC:**
  - Never the firmware commands (23–26), RebootDevice (30), Settings, the Display setters, or
    SetLsrTransport (38).
  - Never cancel a session mid-stream: one hung 50051 and 52999 until a replug.
- **Never touch port 50180.**

## Files

| File | What it is |
|---|---|
| `tools/linux/desk/desk.py` | `--lsr`: the glasses' mode, 60 Hz, xdesk, host render on and off, undo |
| `tools/linux/desk/xdesk.c` | `--host-render`: a pose to the glasses per IMU sample, a record per frame |
| `tools/linux/desk/hostrender.c`, `.h` | the record's encoding and drawing; the pose stream |
| `tools/linux/desk/app.c`, `.h` | the space: items, `Surface`, turn, tilt and roll, the space zoom, layout, menus and panels |
| `tools/linux/desk/keys.c`, `.h` | every action's keys: defaults, yours, the ones desk.py binds |
| `tools/linux/desk/displays.c`, `.h` | displays as headless outputs: a window's, an empty one, a virtual monitor; the bar kept under fullscreen |
| `tools/linux/desk/apps.c`, `.h` | a saved layout's apps started from their desktop entries |
| `tools/linux/desk/lens.c`, `.h` | the lens pass: each frame bent the opposite way to the optics, from the factory grid |
| `tools/linux/desk/handview.c`, `.h` | the hand mouse's hand from UDP 47996, which app.c draws over the real one (`docs/research/notes-hand-tracking-fah.md` section 8) |
| `tools/linux/desk/mag.c`, `.h` | the magnetometer: its offset and mounting learned from head turns; the yaw held |
| `tools/linux/hostrender.py` | the control link, scene mode, LSR, the glasses' log, the watchdog |
| `tools/linux/lsr/lsrcard.c`, `lsr.py` | the two-display test that proved the formats |
| `docs/research/notes-lsr-host-render.md` | the research notes: addresses, confidence, logs |
| `tools/linux/nraxr/FINDINGS.md` | §2 corrected: remote head tracking is on in the One and 1S |
