# XREAL One on Galaxy Z Fold 6 / Tab S10+: summary of findings (2026-11-25)

Summary of three research notes. Every claim there has a source; this file only links to them.

- [notes-dex-resolution.md](notes-dex-resolution.md): why DeX breaks in UltraWide, and the shell commands that might force it
- [notes-xreal-usb-protocol.md](notes-xreal-usb-protocol.md): talking to the glasses directly over USB
- [notes-xreal-apps-sdk.md](notes-xreal-apps-sdk.md): XREAL's apps and SDK, existing third-party apps, and how to build a multi-window app

## 0. Measured on the Fold 6 (2026-11-25)

Galaxy Z Fold 6 (SM-F956N), One UI 8.5, Android 16, security patch 2026-08-05. Glasses plugged in, 16:9 mode, not in
DeX. Probed from the phone over adb (the probe is not in this repository).

- **Display:**
  - The glasses are display 30, "XREAL One". They offer only 1920x1080 at 60, 90 or 120 Hz.
  - Display flags: `FLAG_PRESENTATION | FLAG_TRUSTED`, `canHostTasks false` (mirroring, not DeX).
- **USB network link:**
  - Comes up by itself, **with Tailscale running**: `eth0` 169.254.2.10/24 (glasses at .2.1) and `eth1`
    169.254.1.10/24.
  - Android routes 169.254.2.1 out over **Wi-Fi** by default, so a plain connect times out. A socket bound to the
    glasses' Ethernet `Network` works. From the shell uid, Tailscale doesn't block that.
- **IMU (TCP 52998):** works. About 1 kHz; the accelerometer reads about 9.8 m/s² at rest.
- **Firmware:** `1.5.0.20250606160032`, DSP `15.A.00.069_20241211`. XREAL announced 21:9 UltraWide around
  September 2025, so **this firmware most likely predates the 21:9 option**.
- **Control channel (TCP 52999), on 1.5.0:**
  - `0x2825` (UltraWide get) = 0 and `0x2821` (2D/3D get) = 0. Both answer.
  - `0x2868` / `0x286A` (aspect ratio) and `0x28B5` (spatial mode) are **unsupported**. The firmware replies with
    magic `0xFFDE` echoing the request back.
  - `0x2826` (UltraWide set) exists. It returned OK to a GET-shaped body, probably setting UltraWide off, which it
    already was.

### Firmware updates (checked 2026-11-25)

- **xreal.com/ota** uses WebHID (`navigator.hid.requestDevice`, vendor 13080 = 0x3318) plus Web Serial for boot
  mode. Chrome on Android has no WebHID, so the page refuses. Chromium on Linux should work once a udev rule gives
  hidraw access.
- **GlassesControl 3.1.0 (Play)** can't update the One:
  - Its OTA check is off by default: `OTA_SKIP` is reset to true at startup, and the switch is in a dev-options
    screen opened by long-pressing the title.
  - Its flasher (`libota-lib.so`, `XrealGlasses.NROTAStart`) only flashes files copied from the APK's
    `assets/nr_ota_default/<model>/`, and this build ships none.
  - It also contains Play's `pairip` tamper protection.
  - Its log identifies the One as glasses type 7, "Ethernet series".
- **ControlGlasses 1.1.0 (developer.xreal.com)** bundles One ("gina") firmware but **older** than what's installed:
  - SoC `15.1.02.221` (installed: `.472`), Pilot `1.3.1` (installed: `1.5.0`), DSP `069` (same).
  - It has no pairip, so it could be repacked.
- **Newer One firmware:**
  - Only XREAL's cloud API serves it: `/nebula/v1/isc/device/package`, a signed request with an `x-nr-sn` header,
    returning a zip.
  - No GitHub repo hosts the binaries.
- **Side observation:** GlassesControl switched the glasses' display to 3840x1080 (SBS) while running, and back to
  1920x1080 when it stopped.

### After the update to firmware 2.1.0 (2026-11-25)

- Firmware `2.1.0.20261111160643`, DSP unchanged. 21:9 UltraWide works in DeX: Android sees the glasses as
  display 53, **2560x1080** at 60 Hz only, `canHostTasks true`.
- Control reads that now answer: UltraWide `0x2825` = 1, aspect count `0x2868` = 9, aspect `0x286A` = 3 (21:9),
  spatial mode `0x28B5` = 0 (Anchor), screen size `0x289D` = 0.96, distance `0x28A0` = 4.0 m, stabilizer
  `0x28A6` = 1. Float replies use tag `0x15` (field 2, fixed32).

### Screen shape, size and distance on 2.1.0 (Tab S10+, 2026-11-27)

- Measured from the tablet over adb, with a sweep of `0x286B` (set aspect slot):

  | Slot | Shape | What the tablet gets |
  |---|---|---|
  | 1 | 16:9 | 1920x1080 at 90 Hz |
  | 3 | 21:9 | 2560x1080 at 60 Hz |
  | 2, 7 | 16:18 and 32:9 (menu order; not told apart) | 640x480 only, so DeX fails |
  | 0, 4 | — | refused, status 5002 |
  | 5, 6, 8 | — | rejected, status 10001 |

- Each shape keeps its own size and distance. The size factor (`0x289D`) runs 0.8–1.3 in 16:9 and 0.85–1.2 in
  21:9; values outside are clamped.
- `0x28B8` returns the smallest and largest diagonal in inches at the current distance (fields 2 and 3), and
  `0x28B9` the current diagonal, which is what the glasses' menu shows.
- Diagonal = factor × distance × a constant per shape (about 36.7 for 16:9 and 46.3 for 21:9). Distance (1–10 m)
  moves the screen in depth; the angle it covers stays the same.
- The glasses' own buttons change the same values (`0x289D`, `0x28A0`). They also send `0x272E` button events,
  `0x278A` temperature events (two sensors, float °C) and `0x2766` when the DisplayPort state changes.

### 32:9 works with DeX off (Tab S10+, 2026-11-27)

- Slot 2 is 32:9. With DeX off the tablet's display is 3840x1080 at 60 Hz (`dumpsys display`: MTKDEV, real 3840 x 1080), and the desk's Presentation fills it.
- With DeX on, the same slot reaches the tablet's display driver as 640x480, and DeX reports it can't show the screen. So the 640x480 is caused by running DeX, not by the hardware. Good Lock and `wm size` can't help, because they act inside DeX.
- Without DeX the system pointer can't reach the glasses ("Default mouse displayId: 0"). The desk takes the Book Cover touchpad and keyboard with pointer capture on the tablet (CaptureActivity + TabletPointer) and draws its own cursor.

### XREAL Desk app (`app/`, 2026-11-25)

Works on the Fold 6 with Shizuku 13.6.0 (started over adb):
- A Shizuku user service (shell uid) creates **trusted virtual displays** and `am start --display` puts other
  apps on them. Calculator ran in a tile.
- A `Presentation` on the glasses display tiles those displays and draws a cursor over them. It kept showing
  after the app went to the background, and it coexists with DeX, whose taskbar covers the bottom ~70 px.
- The phone trackpad moves the cursor and the focus border follows it. Injected taps, keys and scrolling
  were **not verified**: the test was interrupted by someone using the phone at the same time.
- The Glasses tab reads and sets the control channel from inside the app.
- Not measured yet: whether the app's own socket gets through Tailscale (it falls back to the shell route and
  logs `using the shell route`).

### Tab S10+ (SM-X820, One UI 8.5, Android 16, 2026-11-26)

- **Glasses display:**
  - Named **"MTKDEV"**, not "XREAL One": the MediaTek HWC doesn't pass the EDID name on. 2560x1080 at 60 Hz.
  - DeX runs on it (`FLAG_EXTERNAL_DEX_HOSTING`).
  - Its logical display id changes when the glasses re-enumerate (20, then 23). The desk's display listener brought
    the desk back by itself.
- **USB network link:** `eth0` 169.254.2.10 comes up with Tailscale running.
  - The app's own `bindSocket` fails with **EPERM**: the VPN blocks it. The shell route works.
- **Input devices:** Book Cover Keyboard (EF-DX825), with its touchpad `sec_touchpad_pogo` (MOUSE | TOUCHPAD).
  The glasses also appear as the input device "XREAL XREAL One".
- **Desk on DeX:**
  - The Presentation sits above DeX's windows. DeX reports its taskbar as a 56 px bottom inset, and the layout now
    leaves that strip free.
  - **The real keyboard works:** with the desk focused, key events reach the focused tile's display
    (`InputDispatcher: Delivering key … d=33`). Typing into a terminal in a tile worked.
  - The DeX pointer reaches the Presentation: the drawn cursor hid itself, which only a real pointer event does.
    Mouse clicks into tiles were not checked separately from that.

### XREAL 1S (USB 3318:043E, 2026-11-29)

- **Firmware:** it came on `1.8.1.20260318103929` (DSP `15.A.01.097_20250430`), on which `0x28B5` (spatial mode),
  `0x28B8` and `0x28B9` (diagonal) were unsupported and `0x2868` counted 7 shapes. Updated at xreal.com/ota (WebHID,
  needs `/etc/udev/rules.d/70-xreal.rules`, a `uaccess` tag for vendor 3318) to **`2.1.0.20261111160643`**, the One's
  version, DSP `15.A.01.103_20260710`. Every getter the One answers now answers, and 9 shapes.
- **Its own shape is 16:10, 1920x1200** (slot 4; Hyprland gets 60, 90 and 120 Hz, and 1920x1080 modes too). At
  size 1.0 and 4 m: 154.0", 45.0 degrees wide (XREAL quotes 52 diagonal). Factor 0.8-1.3, as the One's 16:9.
- **Slots, by a sweep of `0x286B` from Linux:**

  | Slot | Shape | Linux gets | Inches per factor-metre |
  |---|---|---|---|
  | 4 | 16:10 | 1920x1200 at 60/90/120 Hz | 38.5 |
  | 3 | 21:9 | 2560x1080 at 60/90 Hz | 48.5 |
  | 2, 5 | 32:9 | 3840x1080 at 60 Hz | 69.7 |
  | 7 | 16:18 | 1920x2160 at 60 Hz | 50.5 |
  | 0, 1 | — | refused, status 5002 (slot 1 is the One's 16:9) | |
  | 6, 8 | — | rejected, 10001 | |

  UltraWide `0x2825` reads 0 in 16:10 and 1 in every other shape. 21:9 did not restart it (Pocket XR's changelog
  has a 1S restarting when its UltraWide setter `0x2826` is sent; that one is never sent here).
- **Two differences from the One that matter to the code:**
  - A new **distance keeps the inches**: at 1.0 and 4 m, distance 3 m read 1.333 (past the 1.3 menu limit), and
    4 m 1.0 again. The One keeps the factor. So size goes after distance whenever both are set.
  - **Changing the stabilizer while in Anchor drops it to Follow**, even 2 s after Anchor; setting the same value
    doesn't. So the stabilizer goes before the mode.
- At 120 Hz it takes mode changes (the One refuses them with 5001); the code still changes at 90, as for the One.
- A second shape switch within about 3 s of the first is refused with **5001**; 1.5 s later it goes through. Every
  shape change (xreal.set_shape, Glasses.setShape) tries up to 3 times, 1.5 s apart, on 5001. That matters for the
  desk's DeX fallback from 32:9 to 21:9, sent 2.5 s after the first switch.
- Right after a switch the diagonal and range read scaled wrong for a few seconds (16:10 read 194" of 155-252 at
  once, 154" of 123-200 3 s later), as on the One.
- **Its 3D movie mode from the glasses' own menu** (2026-11-29, by accident while the desk ran): the glasses
  re-plugged and their display offered only 1920x1080 at 90/60 Hz (half side by side). `0x2821` still read 0, so it
  doesn't report this mode, but `0x2822` = 0 (2D) brought 1920x1200 back at once. The stabilizer had come back on.
- **The Linux desk runs on it:** 1920x1200 at 120 Hz, 120 fps, the IMU at 1000 Hz, and its own head axes and gyro
  offset files (`head-axes-1s`, `gyro-bias-1s`). Not yet tried on the tablet.
- **Its factory calibration** (`0x271F`, JSON, 215 KB, read 2026-11-29; `xreal.calibration`): displays 1920x1200,
  fx 2490/2480 px, fy 2464/2460 (42.2 degrees wide as a pinhole), each display within 0.7 degrees of the IMU's
  axes (x right, y down, z forward), the eyes 6.4 cm apart. Gyro scale within 0.15% of 1, a gyro bias table over
  21 temperatures. No SLAM or RGB camera.
- **Swim found (2026-11-29):** a whole session's prediction sweep (+45 to -118 ms) found no setting that held still.
  The reason was geometry, not timing: xdesk drew from the head axes ("up" from gravity while looking ahead, "right"
  from a look up), which were 13 degrees off the 1S's displays (10 pitch, 7 yaw, 5 roll). A camera turned from the
  displays by R turns the world by H R H^-1 as the head turns H; modelled, that's 5 degrees of vertical swim over a
  40 degree turn. xdesk now draws from the displays' axes (`desk.py` reads them, `--display-q`) and keeps the old
  height of the layout as a pitch offset (10.1 degrees down). The One's head axes were about 7.5 degrees off theirs.
  **Confirmed in the glasses (2026-11-29):** stabilizer off, predict +8 ms (the default), a slow 40 degree turn
  each way: the grid line holds its height and there is no swim.
- **The Android app does the same (2026-11-29, built, not yet in the glasses):** the desk reads `0x271F` once a
  run per model (`Glasses.displayRotation`) and keeps it (`space.display<model>`); HeadTracker draws from the
  displays' axes and needs no look up when it has them; `Space.home` is the pitch offset. It matters in TABLET
  (the desk turns the picture); in CANVAS the glasses move the picture themselves.
- **The XREAL Eye on the 1S (2026-11-30):** with the Eye clipped on, the factory calibration (`0x271F`, now
  236 KB) gains `RGB_camera` (2016x1512, radial model) and `SLAM_camera` (the same sensor at 504x378, with its
  pose in the IMU's frame); the USB device still has 9 interfaces (the camera's UVC is off until enabled over HID).
  The firmware's 6DoF is a switch on top of Anchor, `translation_enable` (the menu's Spatial Anchor):
  **`0x28A4` reads it, `0x28A5` sets it** (pocket-xr found both on the Aura). The 1S read 0, took 1 in Anchor and
  read 1 back; mode and stabilizer stayed as they were. The firmware refuses it with no camera ("Camera is not
  plugin"). The glasses don't give the host the 6DoF pose (pocket-xr's finding), so it helps only where the
  glasses hold the picture: the Android desk's CANVAS turns it on (`Glasses.setSixDof`) and puts it back after;
  `xreal.py sixdof on|off` on Linux. Not yet judged in the glasses.
- **Getting the Eye's data to the PC (2026-11-30, 1S on 2.1.0):**
  - **No pose leaves the glasses.** The Frames gRPC (50051) lists only sensors (main and minor IMU, ICM-45686 at
    1 kHz, magnetometer, light, temperatures, wear); 52998 carries only IMU and magnetometer reports with 6DoF on;
    none of the 333 RPCs on 52999 serves a pose. XREAL's SDK runs its 6DoF on the phone (`libnr_plugin_6dof.so`,
    `libnr_rgb_camera.so`, `libnr_spatial_anchor.so` in GlassesControl 3.1.0), from the camera and the IMU.
  - **The colour camera works over the network:** open TCP 52995, then send `0x2781` (RgbCameraStart, body
    `1A 00`) on 52999 and keep that connection open; frames come as `0x2785` messages (`27 85 | len u32 BE |
    body`): width at +12, height at +16, a **capture time in ns on the IMU's clock at +24**, a frame counter at
    +44, HEVC (Annex B) from +97. Measured: 1280x720, 59.4 fps by the timestamps, the first frame 0.6 s after
    Start, about 38 ms from capture to the PC. Stop is `0x2782`. `tools/linux/eye_rgb.py`.
  - **UVC enumerates but never streams on 2.1.0**: HID `0xD3` (`tools/linux/eye.py uvc on`) brings up camera 0
    (HEVC 2048x1512/1920x1080, MJPEG) and camera 1 (YUYV 512x378), but neither uvcvideo nor a raw libusb reader
    (`tools/linux/eye_grab.py`, SET_INTERFACE 1, probe/commit) gets a byte. UVC is off again (the default).
  - **The grey tracking camera (52997) stayed silent**: `0x273F` Create and `0x2745` Start (empty, or with the
    host's 52997 port) both answer 0, but no frame came, with 6DoF on or off and UVC on or off
    (`tools/linux/eye_gray.py`). On earlier firmware it streamed by itself (kevindurb, nikryden).
  - **Danger:** `0x277E` Create then `0x2780` InitSetImageResolution 10 (2016x1512 at 30) **restarted the
    glasses** (they came back by themselves). An RGB Start right after 6DoF was turned off answered -3; after
    the restart a plain Start worked. A first gRPC probe session that ended in a cancel hung both 50051 and
    52999 until a replug; one that half-closed and let the glasses end it was fine.

Everything below this section is from the research notes and has not been run on a device.

## 1. Why DeX breaks in UltraWide

- In 32:9 UltraWide the glasses change their EDID, drop off the bus for about 1.8 s and come back offering **only
  3840x1080**. Android can't pick a mode the display doesn't advertise, so no privileged process can make the
  glasses accept a different physical mode in 32:9.
- Classic DeX picks its desktop size from a fixed table of eight 16:9-ish sizes with no 32:9 entry (decompile from
  the One UI 7 era). For a 3840x1080 sink it picks 2560x1080 and pillarboxes.
- One UI 8 (Android 16) rebuilt DeX on Android's connected-display desktop mode. The resolution setting moved to
  Settings > Connected devices > Samsung DeX > Connected display, and DeX only starts when that is set to **Extend**.
  The failure on these two devices is probably One UI 8-specific (inferred).
- XREAL says **21:9** works in DeX "without additional configuration". 32:9 is not confirmed on DeX.

## 2. Can a privileged (shell / Shizuku) process force a DeX resolution?

Partly. It can change the **logical** size of the DeX display, but not the physical mode list.

| Command | What it does | Status |
|---|---|---|
| `wm size 3840x1080 -d <id>` + `wm density 160 -d <id>` | Forces DeX's logical canvas to 32:9 | Worked on Fold 1 (2022). Untested on One UI 8 |
| `cmd display set-user-preferred-display-mode W H Hz <id>` | Chooses among advertised modes only (for example 60 vs 90 Hz) | Shell OK on Android 13+; Samsung reportedly ignores it on some phones |
| `setprop persist.log.tag.DMS D`, reboot, then `cmd desktopmode resolution set 3840 1080 160` | Samsung's hidden DeX debug shell | One UI 7 decompile only. Untested |

There is a fallback that doesn't need DeX to cooperate: a shell-privileged app builds its own 3840x1080 canvas
(§4 below).

## 3. Talking to the glasses directly

- The One exposes a USB network link. The glasses sit at **169.254.2.1**:
  - TCP **52998** is a read-only IMU stream at about 1 kHz.
  - TCP **52999** is a control channel.
- Android's kernel brings the link up itself. A normal app with `INTERNET` permission can connect. The Kotlin library
  [Skarian/one-xr](https://github.com/Skarian/one-xr) (MIT) already does this.
- What an app can control over 52999:
  - Several projects agree on brightness, lens tint, 2D/SBS switching, button events and the stabilizer.
  - One source only (One firmware 1.9.0): Anchor/Follow/Side View/UltraWide mode, aspect ratio (16:9, 21:9, 32:9),
    screen size and distance, and recenter. The notes disagree on whether Anchor can be turned on from the host.
- It can't write EDID or add display modes. The EDID-index command is rejected on current One firmware.
- Samsung catches:
  - One UI can leave the glasses' Ethernet interface disabled. Pocket XR turns it on through Shizuku.
  - **A VPN (Tailscale) can block the socket to 169.254.2.1**, and these phones run Tailscale for adb.

## 4. XREAL's own software, and what already exists

- **XREAL offers nothing beyond plain DisplayPort on these two devices.**
  - Nebula for Android is dead; its Play listing returns 404.
  - XREAL's only Play app is GlassesControl, a launcher for Unity SDK apps.
  - The XREAL SDK 3.x is Unity-only, tested on S24/S25 and the Beam Pro, and can't host other Android apps.
  - Firmware updates go through xreal.com/ota from a PC.
- **The multi-window app already exists:**
  - [Pocket XR](https://github.com/pocket-xr/pocket-xr) (GPL-3.0, Shizuku, built on the XREAL One and Aura, updated
    today).
  - [MiruXR](https://play.google.com/store/apps/details?id=com.miruxr.app) (free on Play, self-ADB pairing). Users
    report it working on a Z Fold 6.
  - Both float any Android app as a head-tracked window.
- How they work:
  1. A shell helper creates **trusted VirtualDisplays** and launches apps onto them (the same route as scrcpy
     `--new-display`).
  2. The app draws each display as a textured panel in a GLES scene on the glasses.
  3. Head pose comes from TCP 52998, with the glasses in Follow mode and Stabilizer off.
- Limits:
  - DRM and FLAG_SECURE windows render black on shell-created displays.
  - A normal app without shell can't launch third-party apps onto its own displays.

## 5. Recommended order

1. **21:9 in DeX** (about 2 min). If it works, there is a usable wide desktop today.
2. **Diagnose 32:9** (about 10 min with wireless debugging on). Run the `dumpsys display` / `cmd display` reads, then
   try `wm size 3840x1080 -d <id>`. Exact commands: notes-dex-resolution.md §5.
3. **Try Pocket XR and MiruXR on the Fold 6** (about 20 min). Check whether Tailscale blocks the glasses link.
4. **Decide what to build** only after step 3, based on what those two apps get wrong. Two routes:
   - Fork Pocket XR. The fork must stay GPL-3.0.
   - Write a new app on one-xr (MIT) plus a Shizuku helper.
