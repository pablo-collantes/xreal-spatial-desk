# Several anchored displays: the glasses' host render and late warp (fw 2.1.0, 2026-11-30)

How XREAL's SDK has the X1 hold content a host draws, and how to do the same from Linux without
the SDK. Read offline from the One/1S firmware 2.1.0 (`external/xreal-one-fw/extract/pilot/`) and the
SDK 3.1 libraries, with Ghidra 12.2 (decompiles in `/tmp/ghidra/out/`, traces in `/tmp/lsr-re/`:
`warp.md`, `lifecycle.md`, `remote.md`). Nothing below has been run on the glasses yet unless marked.
The desk built on this, and how to run it: `docs/spatial-desk.md`.
Confidence: **H** read in code, **M** inferred, **L** a guess. Compositor addresses are Ghidra's
(`libnr_flinger.so` vaddr + 0x100000); `pilot` addresses are its own.

## 1. What "spatial anchoring" is in each place

- **The glasses' own Spatial Anchor** (Anchor + `translation_enable`, the Eye's on-glasses 6DoF
  `6dof_lite`) holds **one** thing: the DisplayPort picture, as a canvas. It can't hold two windows
  apart. (H, config and pilot's `GetPerceptionType`.)
- **The SDK's spatial anchors are host-side.** `libnr_spatial_anchor.so` is a maplab VI-map
  (missions, landmarks, relocalisation) that links nothing that talks to the glasses; the pose it
  anchors to comes from the SDK's own host tracker (`libnr_plugin_6dof.so`). The app draws every
  window itself. (H)
- **What the X1 adds for host-drawn content is the late warp** ("LSR"): the host draws the frame and
  writes into its top row the pose it drew it for; the X1 re-aims the frame, every 32 display lines,
  to the head pose at the moment those lines light up. That's what makes text hold still: the
  host's latency and its prediction errors drop out. Any number of windows, anywhere: they're just
  what the host draws.

## 2. The warp (H)

Per frame, per eye (`FUN_00186b40`, the warper built by `FUN_00224040`, the math in `FUN_00224208`):

```
Δ = inv(T_frame) · T_head(t_block)          T = [R(q) | p], head -> world, metres
H = P_frame · Δ · Π(plane) · inv(P_display) display pixel -> source pixel, per 32-line block
```

- **Absolute:** `T_frame` is the record's pose, `T_head` the head pose looked up for the block's
  display time (+ `pose_timestamp_offset_ns`, 0). The two must be in one world frame.
- **Axes:** OpenGL camera (x right, y up, looking down −z), Hamilton quaternions, fields x, y, z, w.
  Each eye's pose is `head ∘ eye_from_head`; the eye offsets and display projection come from the
  `UpdateHmdInfo` render message (`FUN_00210668`) if the host sends it.
- **Plane:** `BufferMetaData` plane point and normal, in the frame eye's coordinates, give a planar
  homography (6DoF-correct for a flat window). Invalid or absent: a plane 0.6 m ahead. XREAL's own
  path sends (0, 0, −100000), rotation only.
- **FOV:** signed tangents, **left < 0 < right, bottom < 0 < top**, for the whole picture (the
  glasses skip the record's two rows themselves, `hide_metadata_lines` = 1). Our Android
  app (not in this repository) sends all four positive, which makes the frame projection infinite: a bug.
- **warp_mode** (field 3): 0 none, 1 lens correction only (identity pose), **2 full late warp**,
  3 host PTW (off). **buffer_mode** (field 6): 0 one picture and one entry for both eyes, 1 side by
  side with an entry per eye.
- **Pose time** (field 7) only feeds the latency statistics. Fields 4 and 5 are the **GUID** (below).

## 3. Host render turns itself on and off, frame by frame (H)

The compositor's DP receive thread (`0x1c5610`) decodes every frame's record (`FUN_001a0bf8`):
decoded and accepted → scene mode 1 and perception type 100; **not decoded → scene mode 0 at once,
shown as an ordinary picture**. No grace period, no heartbeat needed. `0x2829` only updates pilot's
copy (stops the menu; recenter answers 5004 while it's 1; after a drop, re-sending 1 is a silent
no-op: send 0 then 1). Host render needs a **60 or 72 Hz** input (pilot's `nebula` refresh map);
the 1S's 1920x1200 at 90 has no entry. A 2D picture with `buffer_mode` 0 is accepted (M: untested).
An active image post-process (2D→3D) runs a receive thread that never decodes records.

## 4. The head pose in host render is the host's (H)

Entering scene mode 1 switches the glasses from their own tracker to perception type 100,
`nr_perception_head_tracking_remote` (`TrackingManagerRemote`), and **releases their own trackers,
6dof_lite included**. On the 1S it runs: `perception_remote_enable` defaults to 1 in pilot
(`FUN_00565cb0`), and no One/1S config turns it off (`tools/linux/nraxr/FINDINGS.md` §2 said Aura
only: wrong). So the glasses' Spatial Anchor can't hold host-drawn windows; what they do is carry
the host's pose forward with their own 1 kHz IMU to each display block, and warp.

- **The record picks the tracker:** its GUID (field 4 any u64, field 5 whose low 32 bits are the
  "definition") goes to `SetPoseGuid` (`0x22ecfc`) → `ResetLocked`. GUID (0, 0), as in our records
  until now, means definition −1: the remote tracker answers **identity**, so the picture stays on
  the head. Definitions: 1 = 3DoF (time in ns), 0 = 6DoF (time probably µs), 10/11 "Ext", others
  "Dual".
- **The host feeds poses** as device message `0x2AF8` on 52999: a 32-byte little-endian header
  (u64 category **0x10** at 0, description length u32 at 16, message length u32 at 28), the
  description `nr_perception_head_tracking_remote`, then a `perception.PerceptionMsg`
  `{1 GUID {1, 2}, 2 type (0 pose, 5 REQUIRE_POSE), 3 definition, 4 DevicePose {1 Transform
  {1 position, 2 rotation x y z w}, 2 timestamp on the glasses' IMU clock, 4 tracking reason,
  5–9 vectors (6 velocity, 8 accel bias, 9 gyro bias)}}`. A pose whose definition isn't the current
  one is dropped. No clock conversion, no time window on this path.
- **Without poses** (definition set, none received) `GetDevicePose` fails: the warp uses position 0
  and quaternion (0, 1, 0, 0), a half turn, counts `pose_error`, and the tracker sends
  REQUIRE_POSE back at most every 2 s.
- **The Android FRAMES test** (yaw offset, drift, wobble) can't have been the glasses warping: with
  GUID (0, 0) their pose is identity. The records most likely never decoded (the FOV bug doesn't stop
  decoding, so more likely the picture didn't reach them intact), and the tablet's own drawing was
  what moved.

## 5. Net log (H)

`0x2828` {1: 1}: pilot, the compositor and the driver each open a TCP log connection to
**169.254.2.10:51989** (start listening first). Lines `[time] [thread] [LEVEL] [name] msg`. The
compositor's status line (`space:… scene:… percep:… dp_in:…`) and its counters (`not_shown`, `skip`,
`addr_mismatch`, `pose_error`, `metadata_size_error`) come every 1000 frames. No head poses.

## 6. The test: `tools/linux/lsr/`

`lsr.py` (Follow, stabilizer off, one 2D picture at 1920x1200@60 or `--3d` 3840x1080@60, net log,
scene mode 1, LSR; everything put back at exit) runs `lsrcard`, which draws two displays A and B 1.6 m
ahead, 22 degrees apart, and:
- tracks the head from the glasses' IMU (gyro, xdesk's offset, from where you look at the start);
- streams each IMU sample's pose to the remote tracker, definition 1, on the IMU's clock;
- draws each frame from the newest pose and writes it, the GUID, signed FOV and a plane at 1.6 m in
  the record (checked byte for byte against the Android encoder, and decoded back).

What to look for: with G on, the displays hold still in the room as the head turns and text stays
readable; an arrow key (drawn pose turned 5 degrees) moves only the picture's edges, not A and B.
With G off the picture stays on the head. The net log says whether scene 1 held (`scene_mode
changed`) and whether `pose_error` stays 0.

### Result, 1S on 2.1.0, 2D 1920x1200@60 (2026-11-30): it works

- **In the glasses** (the user's words, "That's exactly it"): A and B **stayed put in the room** as
  the head turned; an arrow key moved **only the picture's edges**; G off locked the picture to the
  head and G on held it in the room again; small text **much steadier** than xdesk during small head
  movements.
- **The glasses' log** (`<state>/glasses-log-20261130-191433.txt`): the first decoded record set
  `SetPoseGuid …:1` and `scene_mode changed from: 0 to 1`, "Switch perception type from 2 to 100",
  the 0dof tracker released; status `space:1 scene:1 percep:100 dp_in:0 fps:60_60`, held 76 s
  until quit; `pose_error:922` all in the first moment (before our poses reached the new consumer),
  none after; G toggled the GUID `0:0` and back. Input latency (DP) 25.9 ms, frame apply 12.5 ms.
  lsrcard: 60 fps, 1000 poses/s sent, none failed. The 3D input wasn't needed.
- **Side find:** in host render the glasses start their grey 504x378 tracking camera ("Gray
  SendFrame", ~15/s, for the remote tracker's channel). That's the stream 52997 never gave before.

## 7. The desk: `desk.py --lsr` (2026-11-30)

The same, with xdesk's own space: `tools/linux/desk/desk.py --lsr`.
- **xdesk --host-render 1** (`desk/hostrender.c`, its formats byte for byte lsrcard's, checked):
  every IMU sample's pose goes to the remote tracker (definition 1), head -> world in xdesk's own
  frame: the displays' axes from the factory calibration, gravity-levelled, recentered by R. Every
  frame's record carries the rotation it was drawn from (predicted as before; the prediction now only
  moves the edges). The GUID is only named while poses are going out (one in the last 100 ms), the
  head is tracked and the H test is off; otherwise the record says no turn, so the glasses show the
  frame as drawn.
- **The picture spans the displays**: half-angle tangent = 960 / fx of the calibration's display
  intrinsics (0.3855 on this 1S, 42.2 degrees wide). The glasses' picture size and distance are off
  in this mode (the glasses place each pixel where the record says), and a zoom of the view would
  only move the picture's edges: the wheel zooms the space instead (every item's direction and
  angle scaled about straight ahead, by moving it farther or nearer; kept as `zoom` in the layout).
- **desk.py**: 60 Hz, Follow, stabilizer off (Alt+Shift+S not bound), vsync pacing; host render
  (`tools/linux/hostrender.py`: the link, net log, scene mode 1, LSR) 2 s after xdesk starts;
  scene mode 0 first at exit, and `lsr` in `before-1s.json` so a run that dies is undone next time.
- Untested: `--lsr` with `--6dof` (the eyes' position is drawn by xdesk, the warp turns only).

### Result, 1S on 2.1.0 (2026-11-30): steadier than xdesk alone

- **In the glasses** (the user's words): "a lot steadier than what it was before"; "the text is
  pretty stable with no swimming of the displays"; "slight distortion of the screens and the spatial
  view when I shake my head". Also: something like a screen-door pattern on the application windows,
  not seen in the tablet's own viewing mode (open, below).
- **xdesk:** 60.0 fps, 0 late, vsync; 1000 poses/s, none failed.
- **The glasses' log:** `space:1 scene:1 plane:0 percep:100 dp_in:0 fps:60_60`,
  `src/read …:1920x1198`, `quad:3.08x1.93(0.0001,0.0051,-4.00)` (our 42.2 degrees, as a quad at 4 m);
  the counters are totals since the start: `not_shown:137 skip:24 addr_mismatch:3 pose_error:34`,
  all in the first moment, as in lsrcard's run, then still for 10 minutes. So the shake distortion
  isn't missing poses; more likely the 32-line blocks each warped to their own moment (H: that's the
  design) and the IMU's extrapolation in a fast shake (M).
- **Off the head and back** (H, the same log): wearing state 2 at 00:15:54 → the compositor at
  `scene:0 percep:2`, every frame `not_shown` (+3000 a status line); wearing state 1 at 00:20:37 →
  `scene:1 percep:100` again by itself, nothing sent. But the panel then said `fps:60_90` (60 Hz in,
  90 out) where it had said `60_60`; what that does to the warp isn't known yet.
- **The windows' pixels against the glasses'** (1920 over 42.2 degrees, ~43 per degree in the
  middle), from the layout then: SilverBullet on XDESK-1, 3390x1920 at scale 2, 37 degrees wide =
  2.1 window pixels per glasses pixel; Chromium on XDESK-2, 1920x1080 at scale 1.25, 14 degrees =
  3.1; monitor DP-4, 1920x1080, 41 degrees = 1.1. Each is resampled twice in host render: xdesk
  draws it into the frame (trilinear, mipmapped), then the X1 warps the frame again, at a sub-pixel
  offset that changes with every small head movement and differs per eye. The tablet's own mode
  shows its pixels as sent. Which of the two makes the pattern: run once without `--lsr` (M).

### No records read, three starts in a row (2026-11-30 21:09, 21:10 and 21:11, open)

Three `desk.py --lsr` runs in a row never entered host render: 0x2829 answered 0, but the compositor
stayed `scene:0 percep:2 duty:0.90` with no `SetPoseGuid`, so the frames were shown as an ordinary
picture and the desk was "not stable at all". The next run (21:14, same build) was in host render at
once. The glasses restart before every desk run (new pids), the one that works included, so that
isn't it; colour, HDR and display modes were the same. What differed: the compositor's `src` (the
part of the frame it reads) was 1560x952, 1760x1100 and 1760x1100 in the three failures, 1920x1198 in both good
runs, with the glasses' own picture at 2 m and 4 m (`quad` z), `fov:` 0.40/0.80 and 0.90 against
1.00 and 1.25. Suspect (L): a small picture of their own makes the glasses read a scaled-down frame
where the record can't decode. `hostrender.start` now prints the glasses' own size and distance,
and the net log says in plain words when host render is off while it should be on (a status line
not scene 1 / tracker 100, display on), so the next failure is seen within ~17 s and can be compared.

### Each item turned, tilted and rolled; the space zoomed (2026-11-30)

`app.c`: every item can be turned on its own up, tilted on its right and rolled on its facing, about
its centre, from facing the viewer (arranging: arrows turn and tilt the item under the cursor, Q and
E roll it, 5 degrees a press or 1 with Shift, 0 or its menu squares it; turn and tilt to 75 degrees).
Kept in the layout as three more numbers per line (older layouts load as 0 0 0). The surface math is
now one place (`Surface`: `surface_of`, `surface_point`, `surface_hit`; a curved item is a cylinder
about its own up, so a turned one is hit off-centre). Checked offline: unrotated items hit exactly
as before (3.6e-7), flat turned items round-trip exactly, curved ones too up to 45 degrees of turn
and tilt (beyond, a point hidden behind the item's own nearer part hits that part, as seen).

In the glasses (21:14 run, the user's words): "working quite well now. The stability is quite good
now and adjusting monitors and applications is finally quite easy to do." The space zoom was used
(the layout's `zoom` 1.1). The same run went to `fps:60_90` partway through (wearing state 2, then 1, in
the log) and stayed steady.
