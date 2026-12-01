# Nebula 3.8.1 for Android, decompiled (2026-11-26)

Source: `Nebula_3.8.1_APKPure.xapk` (versionCode 5124, package `ai.nreal.nebula.universal`, target SDK 34).
Unpacked into `external/nebula/`:
- `apks/`: base, `config.arm64_v8a`, `unityassets` splits
- `jadx/sources/`: Java decompile (jadx 1.5.7)
- `native/lib/arm64-v8a/`: native libraries
- `unity/`: IL2CPP `global-metadata.dat` and its strings

The app is Flutter (`libflutter.so`, `libapp.so`) for the phone UI, Unity IL2CPP (`libil2cpp.so`) for the AR scene,
and Java services for glasses control and app launching.

## 1. Which glasses it supports

- **Not the XREAL One.** There is no trace of the One anywhere: no codename `gina`, no TCP 52998/52999, no
  169.254.x.x address, no Ethernet transport. Checked in Java, every native library and the Unity metadata.
- Unity device enum: `NrealLight`, `XrealLight`, `NrealAir`, `XrealAir`, `Xreal_HONOR_AIR`, `XrealAIR2`,
  `XrealAIR2_PRO`, `XrealAIR2_ULTRA`.
- `libnr_glasses_api.so` handles `air`, `air p55` and `flora` over USB HID, plus Light's serial MCU. Bundled
  firmware in `assets/nr_ota_default/` covers `air`, `p55` and `flora` only.
- The NR runtime (`libnr_service.so`, `libnr_api.so`, `libnr_loader.so`) is referenced
  (`com/xreal/glasses/servicesdk/NRServiceControl.java:25`, `libNrealXRPlugin.so` imports `libnr_api.so`) but
  **is not in any split of this XAPK**. The base manifest declares no feature splits, so this build has no working
  runtime path for it.

## 2. Glasses commands it uses

- Air family: HID frames `0xFD | CRC32 | len | req_id | timestamp | cmd | payload`, the same framing the One uses on
  its HID interface 0. On the One that channel is documented for firmware info, USB config and updates only
  (xr-tools, see notes-xreal-usb-protocol.md §2c); runtime control moved to TCP 52999 with new command IDs. Sending
  Air runtime commands to the One's HID channel is **untested**.
- Display modes (`ai/nreal/glasses/control/api.java:26-28`): `GLASSES_2D_1080 = 1`, `GLASSES_3D_540 = 2`,
  `GLASSES_3D_1080 = 3`. The native lib's mode table: `3840#1080#60`, `3840#1080#72`, `3840#540#120`.
- Settings exposed through `NRServiceControl`: 2D/3D state, brightness and level count, sleep time, power state,
  RGB camera, supported display modes, serials, firmware versions. All of them have One equivalents on 52999
  (2D/SBS `0x2822`, brightness `0x271C`, versions `0x271D`/`0x272D`, serial `0x2729`).
- **No command for "multiple screens" exists.** Nothing Nebula sends to the glasses creates, splits or arranges
  displays. Every screen is drawn by the phone.

## 3. How its multi-screen worked

All of it is host-rendered. The glasses only ever receive one video frame (2D 1920x1080, or SBS 3840x1080 for 3D).

1. **App windows ("AR Space"):**
   - `LocalLaunchManager` (`ai/nreal/nebula/service/LocalLaunchManager.java:28`) looks for a package starting with
     `ai.nreal.nebula` that has the service `ai.nreal.nebula.service.LaunchService`, and binds it.
   - That service is **not in Nebula**. It was preinstalled, system-signed, by partner phone makers (the code
     special-cases Xperia). Without it, AR Space apps don't launch.
   - Its API, `ILaunchManager`: `request(component, w, h, Surface)`, `requestIntent`, `requestCloseActivity`,
     `injectEvent(InputEvent, displayId)`, `turnOn` / `turnOff`. Callbacks: `onActivityLaunched(displayId, …)`,
     `onImageUpdate(displayId, HardwareBuffer)`, `onSizeChanged`.
   - So the partner service created a virtual display per app, launched the app onto it, injected input into it,
     and streamed its frames back. Unity textured each one onto a panel (`ai/nreal/nebula/display/Graphics.java`,
     `libgraphics.so`: `updateHardwareBufferToTexture`).
   - **This is exactly what XREAL Desk's Shizuku `ShellService` already does.** Shizuku replaces the system-signed
     partner service.
2. **Phone mirror ("small screen"):** `ai/nreal/nebula/smallscreen/CaptureManager.java:149`. A MediaProjection
   virtual display renders the phone screen into a `TextureView` on a `Presentation` shown on the glasses
   (`SpatialPresentation.java`).
3. **The 3D scene (Unity):** names in the metadata show what it offered on top of that: curved screens
   (`SetCurveScreen`, `CreateCurveSurface`), follow vs world-anchored windows (`WorldFollowModeToggle`,
   `SetFollowMode`), mirror mode (`SwithToMirrorMode`), and launching apps into windows (`RequestLaunchApp`,
   `FrameNativeAppProxy`). Head tracking came from the glasses' IMU, with the glasses in SBS 3D mode.

## 4. What carries over to the One

| Nebula feature | On the One | Route for XREAL Desk |
|---|---|---|
| App windows on virtual displays | Works | Already built (Shizuku VDs + tiles) |
| Phone/tablet mirror as a window | Works | Mirror display 0 into a tile from the shell service (scrcpy-style), no MediaProjection prompt |
| Free-floating 3D windows, curved, head-tracked | Works, host-rendered | SBS mode `0x2822 = 1`, scene mode `0x2829 = 1` (host frames), IMU on TCP 52998, GLES scene. Pocket XR (GPL-3.0) does this |
| A "multi-display" mode in the glasses | **Does not exist**, in Nebula or the One | — |
| Air HID runtime commands | Untested; the One's HID channel is documented for firmware/USB config only | Use the 52999 equivalents |
