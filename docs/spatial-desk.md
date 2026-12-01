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
| Drag an item, or a corner | moves it around you (up to 80 degrees up or down), or resizes it |
| Right click | its menu: resolution, scale (a slider), curve, square to you, take out |
| Shift+wheel | brings it nearer or pushes it away |
| ← → / ↑ ↓ / Q E | turns it about its own up, tilts it about its own right, rolls it |
| Shift with those | 1 degree a press instead of 5; 0 squares it to you again |
| Wheel, middle click | zooms the whole space (everything closer and bigger, or farther and smaller); back to 1x |
| Ctrl+drag | moves everything together |
| A | centers everything where you look |
| C / Del / M / W | curve or flatten / take out / add a monitor / add the window used last |
| L / K | saved layouts / keys |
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
  Kept in `~/.local/state/xreal-desk/layouts/`.
- **Resolution and scale (right click on a window).** Resolution: 720p, 1080p, 1920×1200, 1440p,
  2560×1600, 3440×1440, 4K, or free (drag its corners and sides). The window keeps its width in the
  room; its height follows the shape. Scale: a slider from 0.5× to 3× with a tick at each scale the
  resolution divides evenly (Hyprland needs a whole number of points each way); drag along it, or
  turn the wheel over it.

Outside arrange mode the mouse works normally. The real cursor moves across the monitors and
windows in the space, from one item to the next across the gap between them.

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
    - a plane point and normal (a flat window 1.6 m ahead).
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

- **The displays drift slowly to the right.** In host render the glasses turn the frame by xdesk's
  poses, which come from the gyro with gravity: gravity fixes pitch and roll but not yaw, so an
  offset error about up slides the room. Recentering learns from it (Alt+Shift+R twice, a minute or
  two apart, facing the same front). The planned fix: a slow yaw correction from the glasses'
  magnetometer (report 0x04 on 52998).
- **Slight distortion when shaking the head fast.** It is not missing poses: `pose_error` comes
  only in the first moment. More likely each 32-line block is warped to its own moment, as designed,
  and the IMU's extrapolation strains in a fast shake.
- **Screen-door look on windows.** In host render each window is resampled twice:
  1. xdesk draws it into the frame (trilinear, mipmapped; 1.1x to 3.1x window pixels per glasses
     pixel in the current layout);
  2. the X1 warps the frame again, at a sub-pixel offset that changes with every small movement.

  The tablet's own mode shows its pixels as sent. One run without `--lsr` would show which step
  causes it.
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
| `tools/linux/desk/apps.c`, `.h` | a saved layout's apps started from their desktop entries |
| `tools/linux/hostrender.py` | the control link, scene mode, LSR, the glasses' log, the watchdog |
| `tools/linux/lsr/lsrcard.c`, `lsr.py` | the two-display test that proved the formats |
| `docs/research/notes-lsr-host-render.md` | the research notes: addresses, confidence, logs |
| `tools/linux/nraxr/FINDINGS.md` | §2 corrected: remote head tracking is on in the One and 1S |
